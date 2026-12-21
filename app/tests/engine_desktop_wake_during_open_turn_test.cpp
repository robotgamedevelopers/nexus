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

constexpr char kTurn1Prompt[] = "Alpha, begin a long answer while a wake is scheduled.";
constexpr char kTurn1Partial[] = "Turn one is still ";
constexpr char kTurn1Tail[] = "streaming cleanly.";
constexpr char kTurn1Answer[] = "Turn one is still streaming cleanly.";

constexpr char kWakeSubject[] = "midturn-wake";
constexpr char kWakeBody[] = "scheduled-wake-during-open-turn";
constexpr char kWakePartial[] = "Queued wake drained ";
constexpr char kWakeTail[] = "as turn two.";
constexpr char kWakeAnswer[] = "Queued wake drained as turn two.";

void require_both_turns_settled(const Desktop& desktop, std::uint64_t alpha_id,
                                const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 4 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kTurn1Prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kTurn1Answer &&
                entries[2].text.find(kWakeBody) != std::string::npos &&
                entries[3].kind == window::TranscriptEntryKind::Ai &&
                entries[3].closed && entries[3].text == kWakeAnswer,
            context);
}

void test_desktop_wake_during_open_turn(const char* repo_root) {
    Scratch state("nexus-wake-open-turn");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wake-open-1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (seat == "alpha" && line.find(kWakeBody) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wake-open-2"}}})",
                make_text_delta(kWakePartial),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b802";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Schedule a one-shot wake targeting alpha (+60s).
        bus::ScheduleRequest req;
        req.from_session = alpha_id;
        req.author_ai = "alpha";
        req.to = "alpha";
        req.subject = kWakeSubject;
        req.body = kWakeBody;
        req.in = "60s";
        require(server.bus().schedule(req).status.ok,
                "server.bus().schedule(+60s -> alpha) succeeded");

        // 2. Submit human Turn 1 and verify open streaming state.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(sends == 1 && host.spawned_specs().size() == 1,
                "human turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streaming partial text while open");
        const auto snap1 = server.drivers().session(std::to_string(alpha_id));
        require(snap1 != nullptr && snap1->open_turn == 1,
                "driver session reports open_turn == 1");
        desktop.verify_render_clean();

        // 3. Fire the scheduled wake (+65s) while Turn 1 is STILL OPEN.
        clock.advance(65'000ULL);
        (void)server.tick_bus();
        desktop.pump();

        // Turn 1 must remain open and uncorrupted; wake must not preempt or abort it.
        const auto snap_mid = server.drivers().session(std::to_string(alpha_id));
        require(snap_mid != nullptr && snap_mid->open_turn == 1,
                "scheduled wake did not abort or corrupt open turn 1");
        const auto* st_mid = desktop.transcript(alpha_id);
        require(st_mid && is_visible_stream_prefix(st_mid->streaming_text(), kTurn1Partial),
                "turn 1 streaming text stayed intact after mid-turn wake fired");
        require(sends == 1, "wake did not preempt open turn 1 before completion");
        desktop.verify_render_clean();

        // 4. Complete Turn 1 -> queued wake drains cleanly as Turn 2.
        enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Answer);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return sends == 2;
                }),
                "queued wake drained cleanly as turn 2 once turn 1 settled");
        require(desktop.pump_until([&] {
                    const auto* st2 = desktop.transcript(alpha_id);
                    return st2 && is_visible_stream_prefix(st2->streaming_text(), kWakePartial);
                }),
                "turn 2 wake reply streamed cleanly");
        desktop.verify_render_clean();

        // 5. Complete Turn 2 and verify all 4 entries settled cleanly.
        enqueue_completion(host, "alpha", kWakeTail, kWakeAnswer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 4;
                }),
                "turn 2 wake reply settled cleanly");
        require_both_turns_settled(desktop, alpha_id,
                                   "alpha transcript contains turn 1 and drained wake turn 2");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "exactly 2 sends on 1 live driver process");
        desktop.verify_render_clean();

        // Advancing clock further must not re-fire the one-shot wake.
        clock.advance(120'000ULL);
        (void)server.tick_bus();
        desktop.pump();
        require(sends == 2, "advancing clock further did not re-fire one-shot wake");
    }

    // 6. Full server + desktop reopen -> both turns persist verbatim, zero replay or duplicate wake.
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
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "reopened roster retained alpha session identity");
        require_both_turns_settled(desktop, alpha_id,
                                   "reopened alpha transcript preserved both turns verbatim");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "reopen caused zero duplicate wake firing or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_wake_during_open_turn_test <repo-root>");
        }
        test_desktop_wake_during_open_turn(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_wake_during_open_turn_test: PASS\n";
    return 0;
}
