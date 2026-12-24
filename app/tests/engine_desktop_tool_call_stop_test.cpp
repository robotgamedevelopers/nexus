#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: run tool call until user submits /stop.";
constexpr char kPreToolText[] = "Running tool before /stop ";

constexpr char kTurn2Prompt[] = "Turn 2: continue on same driver after mid-tool /stop.";
constexpr char kTurn2Partial[] = "Turn 2 after tool /stop ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 after tool /stop settled.";

void test_mid_tool_call_stop_and_reopen(const char* repo_root) {
    Scratch state("nexus-tcstop");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    unsigned stop_requests = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcs-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        if (line.find("control_request") != std::string_view::npos &&
            line.find("interrupt") != std::string_view::npos) {
            ++stop_requests;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":""})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcs-m2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b815";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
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

        // 1. Submit Turn 1 -> stream pre-tool text -> emit Claude tool_use (open_turn == 1, Pulse).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* pre_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1u && host.spawned_specs().size() == 1u && pre_stream &&
                    is_visible_stream_prefix(pre_stream->streaming_text(), kPreToolText),
                "turn 1 displayed pre-tool streaming prefix");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"tcs-tool","content":[{"type":"tool_use","id":"toolu_stop","name":"Bash","input":{"command":"sleep 999"}}]}})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 2 &&
                           nexus::app::test::spoken(*view)[1].text == kPreToolText;
                }),
                "ToolCall sealed pre-tool text while keeping turn 1 open and Pulse");
        desktop.verify_render_clean();

        // 2. While tool_use is STILL IN FLIGHT (before ToolResult), submit /stop via composer.
        desktop.type_and_submit(alpha, "/stop");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return stop_requests == 1u && drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           !drv->last_turn_errored && !drv->driver_down &&
                           cs.look == sync::CursorLook::Grey &&
                           (!st || (!st->has_terminal_error && !st->driver_down)) &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 2 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kPreToolText;
                }),
                "mid-tool-call /stop interrupted turn 1 cleanly to Grey/Idle with zero errors");
        require(sends == 1u && stop_requests == 1u && host.spawned_specs().size() == 1u,
                "/stop did not replay Turn 1 or respawn driver");
        desktop.verify_render_clean();

        // 3. Immediately submit Turn 2 on same live driver process -> streams & settles cleanly.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 2u && host.spawned_specs().size() == 1u && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "turn 2 streamed cleanly on same live driver after mid-tool /stop");
        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 4 &&
                           nexus::app::test::spoken(*view)[2].text == kTurn2Prompt &&
                           nexus::app::test::spoken(*view)[3].text == kTurn2Answer;
                }),
                "turn 2 settled cleanly (4 total entries)");
        desktop.verify_render_clean();
    }

    // 4. Full server + desktop reopen: both turns survive verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && nexus::app::test::spoken(*view).size() == 4 &&
                    nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                    nexus::app::test::spoken(*view)[1].text == kPreToolText &&
                    nexus::app::test::spoken(*view)[2].text == kTurn2Prompt &&
                    nexus::app::test::spoken(*view)[3].text == kTurn2Answer,
                "reopened desktop window preserved both turns verbatim");
        desktop.verify_render_clean();
        require(sends == 2u && stop_requests == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1, /stop, or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_mid_tool_call_stop_and_reopen(argv[1]);
        std::cout << "desktop mid-tool-call /stop and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
