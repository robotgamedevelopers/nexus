#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: crash mid-stream with exit 137.";
constexpr char kTurn1Partial[] = "Turn 1 partial before 137 ";

constexpr char kTurn2Prompt[] = "Turn 2: crash immediately with exit 1.";

constexpr char kTurn3Prompt[] = "Turn 3: recover cleanly after crash loop.";
constexpr char kTurn3Partial[] = "Turn 3 recovered ";
constexpr char kTurn3Suffix[] = "cleanly.";
constexpr char kTurn3Answer[] = "Turn 3 recovered cleanly.";

void test_crash_loop_recovery_and_reopen(const char* repo_root) {
    Scratch state("nexus-crashloop");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost* host_ptr = nullptr;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"system","subtype":"init","claude_code_version":"2.1.322","session_id":"cl-1"})",    // what is resumed after each crash
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cl-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            // Crash immediately on Turn 2 with exit 1 (zero output emitted).
            host_ptr->inject_exit("alpha", 1);
            return {};
        }
        if (line.find(kTurn3Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cl-t3"}}})",
                make_text_delta(kTurn3Partial),
            };
        }
        return {};
    });
    host_ptr = &host;

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80d";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::size_t expected_entries = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // 1. Turn 1 crashes mid-stream with exit 137 -> driver_down, last_exit_status == 137, visible banner.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1u && host.spawned_specs().size() == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 spawned driver #1 and streamed partial text before exit 137");

        host.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_turn_errored && drv->last_exit_status == 137 &&
                           st && st->driver_down && st->has_terminal_error &&
                           st->last_exit_status == 137;
                }),
                "turn 1 exit 137 surfaced driver_down + last_exit_status == 137");
        const auto banner1 = desktop.shell().active_session_status_banner();
        require(banner1.has_value() && banner1->active && !banner1->summary.empty(),
                "visible error banner surfaced after exit 137");
        desktop.verify_render_clean();
        desktop.pump();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "repeated ticks did not replay crashed turn 1");

        // 2. Turn 2 spawns fresh driver #2 -> crashes immediately with exit 1 -> updated error banner.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return sends == 2u && host.spawned_specs().size() == 2u &&
                           drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_turn_errored && drv->last_exit_status == 1 &&
                           st && st->driver_down && st->has_terminal_error &&
                           st->last_exit_status == 1;
                }),
                "turn 2 spawned driver #2 and exit 1 updated last_exit_status to 1");
        const auto banner2 = desktop.shell().active_session_status_banner();
        require(banner2.has_value() && banner2->active && !banner2->summary.empty(),
                "updated error banner surfaced after exit 1");
        desktop.verify_render_clean();
        desktop.pump();
        require(sends == 2u && host.spawned_specs().size() == 2u,
                "repeated ticks did not replay crashed turn 2");

        // 3. Turn 3 spawns fresh driver #3 -> streams & settles cleanly -> clears driver_down & error.
        desktop.type_and_submit(alpha, kTurn3Prompt);
        const auto* t3_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 3u && host.spawned_specs().size() == 3u && t3_stream &&
                    is_visible_stream_prefix(t3_stream->streaming_text(), kTurn3Partial),
                "turn 3 spawned driver #3 and displayed streaming prefix");
        enqueue_completion(host, "alpha", kTurn3Suffix, kTurn3Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_alive && !drv->driver_down &&
                           !drv->last_turn_errored &&
                           st && st->driver_alive && !st->driver_down && !st->has_terminal_error &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() >= 2 &&
                           view->committed_entries()[view->committed_entries().size() - 2].text == kTurn3Prompt &&
                           view->committed_entries().back().text == kTurn3Answer;
                }),
                "turn 3 settled cleanly and cleared driver_down + terminal error");
        expected_entries = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.verify_render_clean();
        require(sends == 3u && host.spawned_specs().size() == 3u,
                "exact send and spawn counts (3 each) after recovery");
    }

    // 4. Full server + desktop reopen: exact history preserved with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == expected_entries &&
                    view->committed_entries()[expected_entries - 2].text == kTurn3Prompt &&
                    view->committed_entries().back().text == kTurn3Answer,
                "reopened desktop window preserved exact history ending with recovered Turn 3");
        const auto* drv = server.drivers().session(std::to_string(alpha_id));
        require(drv && drv->open_turn == 0 && !drv->last_turn_errored &&
                    drv->transcript.size() == expected_entries,
                "reopened driver store preserved non-errored history");
        desktop.verify_render_clean();
        require(sends == 3u && host.spawned_specs().size() == 3u,
                "reopen did not replay any turn");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_crash_loop_recovery_and_reopen(argv[1]);
        std::cout << "desktop crash-loop recovery (137 -> 1 -> clean): 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
