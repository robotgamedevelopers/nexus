#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: run tool call that crashes before ToolResult.";
constexpr char kPreToolText[] = "Launching command before crash ";

constexpr char kTurn2Prompt[] = "Turn 2: recover cleanly after mid-tool-call crash.";
constexpr char kTurn2Partial[] = "Recovered after tool crash ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Answer[] = "Recovered after tool crash cleanly.";

void test_mid_tool_call_crash_and_reopen(const char* repo_root) {
    Scratch state("nexus-tccrash");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcc-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcc-m2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b814";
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

        // 1. Submit Turn 1 -> stream pre-tool text -> emit Claude tool_use (open_turn == 1).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* pre_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1u && host.spawned_specs().size() == 1u && pre_stream &&
                    is_visible_stream_prefix(pre_stream->streaming_text(), kPreToolText),
                "turn 1 displayed pre-tool streaming prefix");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"tcc-tool","content":[{"type":"tool_use","id":"toolu_crash","name":"Bash","input":{"command":"sleep 999"}}]}})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 1 && view && view->streaming_text().empty() &&
                           view->committed_entries().size() >= 2 &&
                           view->committed_entries()[1].text == kPreToolText;
                }),
                "ToolCall sealed pre-tool text while keeping turn 1 open");
        desktop.verify_render_clean();

        // 2. Crash driver with exit 137 BEFORE ToolResult arrives.
        host.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_turn_errored && drv->last_exit_status == 137 &&
                           st && st->driver_down && st->has_terminal_error &&
                           st->last_exit_status == 137;
                }),
                "mid-tool-call exit 137 closed turn 1 and surfaced driver_down + terminal error");
        const auto banner = desktop.shell().active_session_status_banner();
        require(banner.has_value() && banner->active && !banner->summary.empty(),
                "visible error banner surfaced after mid-tool-call exit 137");
        desktop.verify_render_clean();
        desktop.pump();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "mid-tool-call crash did not silently replay Turn 1");

        // 3. Submit recovery Turn 2 (spawns fresh driver #2) -> streams & settles cleanly, clearing error.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 2u && host.spawned_specs().size() == 2u && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "recovery Turn 2 spawned driver #2 and streamed cleanly");
        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_alive && !drv->driver_down &&
                           !drv->last_turn_errored &&
                           st && st->driver_alive && !st->driver_down && !st->has_terminal_error &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() >= 4 &&
                           view->committed_entries()[view->committed_entries().size() - 2].text == kTurn2Prompt &&
                           view->committed_entries().back().text == kTurn2Answer;
                }),
                "recovery Turn 2 settled cleanly and cleared driver_down + terminal error");
        expected_entries = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.verify_render_clean();
        require(sends == 2u && host.spawned_specs().size() == 2u,
                "exact send and spawn counts (2 each) after recovery");
    }

    // 4. Full server + desktop reopen: preserves exact settled history verbatim with zero replay.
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
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kPreToolText &&
                    view->committed_entries()[expected_entries - 2].text == kTurn2Prompt &&
                    view->committed_entries().back().text == kTurn2Answer,
                "reopened desktop window preserved pre-tool Turn 1 and recovered Turn 2 verbatim");
        desktop.verify_render_clean();
        require(sends == 2u && host.spawned_specs().size() == 2u,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_mid_tool_call_crash_and_reopen(argv[1]);
        std::cout << "desktop mid-tool-call crash and recovery: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
