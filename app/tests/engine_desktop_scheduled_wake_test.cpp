#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kAlphaPrompt1[] = "Alpha, stand by while timer ticks.";
constexpr char kAlphaPartial1[] = "Alpha standing ";
constexpr char kAlphaTail1[] = "by.";
constexpr char kAlphaAnswer1[] = "Alpha standing by.";

constexpr char kWakeSubject[] = "scheduled-check";
constexpr char kWakeBody[] = "scheduled-wake-payload-for-beta";
constexpr char kBetaWakePartial[] = "Beta woke ";
constexpr char kBetaWakeTail[] = "on schedule.";
constexpr char kBetaWakeAnswer[] = "Beta woke on schedule.";

void require_alpha_settled(const Desktop& desktop, std::uint64_t alpha_id, const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kAlphaPrompt1 &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kAlphaAnswer1,
            context);
}

void require_beta_woke_settled(const Desktop& desktop, std::uint64_t beta_id, const char* context) {
    const auto* view = desktop.transcript(beta_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].text.find(kWakeBody) != std::string::npos &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kBetaWakeAnswer,
            context);
}

void test_desktop_scheduled_wake(const char* repo_root) {
    Scratch state("nexus-sched-wake");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt1) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-msg-1"}}})",
                make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "beta" && line.find(kWakeBody) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-wake-1"}}})",
                make_text_delta(kBetaWakePartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7cc";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        desktop.type_and_submit(alpha, kAlphaPrompt1);
        require(alpha_sends == 1 && host.spawned_specs().size() == 1,
                "alpha human turn 1 launched alpha once");
        const auto* alpha_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_stream && is_visible_stream_prefix(alpha_stream->streaming_text(), kAlphaPartial1),
                "alpha streamed partial turn 1 answer");
        enqueue_completion(host, "alpha", kAlphaTail1, kAlphaAnswer1);
        desktop.pump();
        require_alpha_settled(desktop, alpha_id, "alpha settled human turn 1 cleanly");

        require(server.drivers().start_driver(std::to_string(beta_id)).is_ok(),
                "start beta driver for scheduled wake delivery");
        desktop.pump();
        require(desktop.selected_session() == alpha_id, "user remains focused on alpha tab");

        bus::ScheduleRequest req;
        req.from_session = alpha_id;
        req.author_ai = "alpha";
        req.to = "beta";
        req.subject = kWakeSubject;
        req.body = kWakeBody;
        req.in = "60s";
        require(server.bus().schedule(req).status.ok, "server.bus().schedule(+60s -> beta) succeeded");

        clock.advance(30'000ULL);
        (void)server.tick_bus();
        desktop.pump();
        require(beta_sends == 0, "scheduled wake did not fire before +60s deadline");
        const auto* beta_before = desktop.transcript(beta_id);
        require(!beta_before || (beta_before->committed_entries().empty() && beta_before->streaming_text().empty()),
                "beta transcript stayed empty before wake deadline");

        clock.advance(35'000ULL);
        (void)server.tick_bus();
        require(desktop.pump_until([&] { return beta_sends == 1; }),
                "scheduled wake fired to beta once clock passed deadline");
        const auto* beta_stream = wait_for_stream(desktop, beta_id);
        require(beta_stream && is_visible_stream_prefix(beta_stream->streaming_text(), kBetaWakePartial),
                "beta streamed scheduled wake reply in background");
        require(desktop.selected_session() == alpha_id,
                "scheduled wake to beta did not steal focus from alpha");
        require_alpha_settled(desktop, alpha_id,
                              "scheduled wake to beta did not disturb alpha transcript");

        enqueue_completion(host, "beta", kBetaWakeTail, kBetaWakeAnswer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(beta_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 2;
                }),
                "beta settled scheduled wake reply in background");
        require_beta_woke_settled(desktop, beta_id, "beta settled scheduled wake reply cleanly");
        require(desktop.selected_session() == alpha_id,
                "beta wake completion kept focus on alpha");

        desktop.select(beta);
        require(desktop.selected_session() == beta_id, "switching to beta focused beta composer");
        require_beta_woke_settled(desktop, beta_id, "beta tab displays wake prompt and reply cleanly");

        clock.advance(120'000ULL);
        (void)server.tick_bus();
        desktop.pump();
        require(beta_sends == 1, "advancing clock further did not re-fire one-shot wake");
    }

    clock.advance(120'000ULL);
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();
        (void)server.tick_bus();
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");
        require_alpha_settled(desktop, alpha_id, "reopened alpha transcript persisted verbatim");
        require_beta_woke_settled(desktop, beta_id, "reopened beta transcript persisted verbatim");
        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen caused zero duplicate wake firing or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_scheduled_wake(argv[1]);
        std::cout << "desktop scheduled bus wake, background settlement, tab switch, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
