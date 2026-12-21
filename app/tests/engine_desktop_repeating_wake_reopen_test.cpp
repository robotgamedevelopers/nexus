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

constexpr char kWakeKey[] = "hb";
constexpr char kWakeSubject[] = "heartbeat-5m";
constexpr char kWakeBody[] = "repeating-heartbeat-payload";

constexpr char kWake1Partial[] = "Heartbeat one ";
constexpr char kWake1Tail[] = "before reopen.";
constexpr char kWake1Answer[] = "Heartbeat one before reopen.";

constexpr char kWake2Partial[] = "Heartbeat two ";
constexpr char kWake2Tail[] = "after reopen.";
constexpr char kWake2Answer[] = "Heartbeat two after reopen.";

void require_four_entries(const Desktop& desktop, std::uint64_t alpha_id, const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 4 &&
                entries[0].text.find(kWakeBody) != std::string::npos &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kWake1Answer &&
                entries[2].text.find(kWakeBody) != std::string::npos &&
                entries[3].kind == window::TranscriptEntryKind::Ai &&
                entries[3].closed && entries[3].text == kWake2Answer,
            context);
}

void test_desktop_repeating_wake_reopen(const char* repo_root) {
    Scratch state("nexus-rep-wake-reopen");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    bus::ManualClock clock;

    engine::EngineConfig base_config;
    base_config.state_dir = state.path.string();
    base_config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    base_config.game_dir = repo_root;
    base_config.day1_bridge_nova_clis = false;
    base_config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80a";
    base_config.clock_override = &clock;
    base_config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    constexpr std::uint64_t sched_interval_ms = 300'000ULL;
    const auto start_ms = clock.now_ms();
    std::string wake_id;
    unsigned wake1_sends = 0;
    unsigned wake2_sends = 0;

    // 1. Server #1: schedule repeating wake (every = "5m", key = "hb"), fire once at +5m 5s.
    {
        PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat == "alpha" && line.find(kWakeBody) != std::string_view::npos) {
                ++wake1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rwr-1"}}})",
                    make_text_delta(kWake1Partial),
                };
            }
            return {};
        });
        engine::EngineConfig cfg = base_config;
        cfg.driver_process_host_override = &host1;

        engine::UnifiedServerEngine server(cfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server #1: " + opening.what);
        Desktop desktop(server, cfg);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha primary session provisioned");
        require(server.drivers().start_driver(std::to_string(alpha_id)).is_ok(),
                "start alpha driver on server #1");

        bus::ScheduleRequest req;
        req.from_session = alpha_id;
        req.author_ai = "alpha";
        req.to = "alpha";
        req.subject = kWakeSubject;
        req.body = kWakeBody;
        req.every = "5m";
        req.key = kWakeKey;
        const auto sched = server.bus().schedule(req);
        require(sched.status.ok && !sched.id.empty() && sched.every_ms == sched_interval_ms,
                "scheduled repeating 5m wake hb on server #1");
        wake_id = sched.id;

        // Before 5m: zero firing.
        (void)server.tick_bus();
        desktop.pump();
        require(wake1_sends == 0u && host1.spawned_specs().size() == 1u,
                "repeating wake did not fire before 5m");

        // Advance +5m 5s -> fires once, streams & settles cleanly.
        clock.advance(305'000ULL);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return wake1_sends == 1u;
                }),
                "repeating wake fired once at +5m 5s on server #1");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kWake1Partial),
                "wake 1 streamed partial text");
        enqueue_completion(host1, "alpha", kWake1Tail, kWake1Answer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 2 &&
                           v->committed_entries()[1].text == kWake1Answer;
                }),
                "wake 1 settled cleanly on server #1");
        require(wake1_sends == 1u && host1.spawned_specs().size() == 1u,
                "server #1 fired wake 1 exactly once");
        desktop.verify_render_clean();
    }

    // 2. Server #2 (reopened at T0 + 7m = +115s more, BEFORE next 5m due time):
    //    zero premature fire on reopen; then advance past next 5m boundary -> fires cleanly once;
    //    cancel hb and advance +20m -> zero further fires.
    clock.advance(115'000ULL);  // T0 + 420s (7m)
    {
        PerSessionMockHost host2([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat == "alpha" && line.find(kWakeBody) != std::string_view::npos) {
                ++wake2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rwr-2"}}})",
                    make_text_delta(kWake2Partial),
                };
            }
            return {};
        });
        engine::EngineConfig cfg = base_config;
        cfg.driver_process_host_override = &host2;

        engine::UnifiedServerEngine server(cfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server #2: " + opening.what);
        Desktop desktop(server, cfg);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        require(desktop.tab("alpha").session_id == alpha_id,
                "server #2 preserved alpha session identity");
        (void)server.tick_bus();
        desktop.pump();
        require(wake2_sends == 0u && host2.spawned_specs().empty(),
                "reopened server at T0 + 7m did not prematurely fire repeating wake");
        desktop.verify_render_clean();

        // Bring alpha driver online on server #2 after verifying zero premature fire at T0 + 7m,
        // then confirm still zero firing before the next 5m boundary.
        require(server.drivers().start_driver(std::to_string(alpha_id)).is_ok(),
                "start alpha driver on server #2");
        (void)server.tick_bus();
        desktop.pump();
        require(wake2_sends == 0u, "starting alpha at T0 + 7m did not prematurely fire wake");

        // The first poll was five seconds late. The next deadline must still
        // be anchored to the original schedule across the restart.
        clock.set(start_ms + 2 * sched_interval_ms - 1);
        (void)server.tick_bus();
        desktop.pump();
        require(wake2_sends == 0u && server.bus().scheduled("alpha").find(wake_id) != std::string::npos,
                "original repeating wake remained pending one millisecond before its deadline");
        clock.advance(1);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return wake2_sends == 1u;
                }),
                "persisted repeating wake fired cleanly once on server #2");
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && is_visible_stream_prefix(v->streaming_text(), kWake2Partial);
                }),
                "wake 2 streamed partial text on server #2");
        enqueue_completion(host2, "alpha", kWake2Tail, kWake2Answer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 4;
                }),
                "wake 2 settled cleanly on server #2");
        require_four_entries(desktop, alpha_id,
                             "server #2 transcript contains both pre-reopen and post-reopen wakes");
        require(wake2_sends == 1u && host2.spawned_specs().size() == 1u,
                "server #2 fired wake 2 exactly once");
        desktop.verify_render_clean();

        // Cancel hb and advance +20m -> zero further fires.
        require(server.bus().cancel_wake("alpha", wake_id).ok,
                "cancel repeating wake hb succeeded on server #2");
        clock.advance(1'200'000ULL);
        (void)server.tick_bus();
        desktop.pump();
        require(wake2_sends == 1u, "cancelled wake hb did not fire after +20m on server #2");
    }

    // 3. Final Server #3 reopen + advance +20m -> zero fires, all 4 entries preserved verbatim.
    clock.advance(1'200'000ULL);
    {
        PerSessionMockHost host3([&](const std::string&, std::string_view) -> std::vector<std::string> {
            return {};
        });
        engine::EngineConfig cfg = base_config;
        cfg.driver_process_host_override = &host3;

        engine::UnifiedServerEngine server(cfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server #3: " + opening.what);
        require(server.bus().scheduled("alpha") == "No timed messages pending.",
                "cancelled timer stayed absent from the reopened schedule");
        Desktop desktop(server, cfg);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();
        (void)server.tick_bus();
        desktop.pump();
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "server #3 preserved alpha session identity");
        require_four_entries(desktop, alpha_id,
                             "final reopen preserved all 4 entries verbatim");
        require(host3.spawned_specs().empty() && wake1_sends == 1u && wake2_sends == 1u,
                "final reopen caused zero driver launches or duplicate wake fires");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_repeating_wake_reopen_test <repo-root>");
        }
        test_desktop_repeating_wake_reopen(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_repeating_wake_reopen_test: PASS\n";
    return 0;
}
