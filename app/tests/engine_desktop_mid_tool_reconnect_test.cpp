#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: disconnect while ToolCall is in flight.";
constexpr char kPreToolText[] = "Running tool before disconnect ";
constexpr char kPostToolText[] = "Tool completed while window was disconnected.";

constexpr char kTurn2Prompt[] = "Turn 2: follow-up after mid-tool reconnect.";
constexpr char kTurn2Partial[] = "Turn 2 after reconnect ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 after reconnect settled.";

void test_mid_tool_disconnect_reconnect_and_reopen(const char* repo_root) {
    Scratch state("nexus-mtrecon");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mtr-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mtr-m3"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b817";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        // 1. Submit Turn 1, stream pre-tool text, emit ToolCall (open_turn == 1, Pulse), then disconnect window.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            alpha_id = alpha.session_id;
            const std::string alpha_sid = std::to_string(alpha_id);
            require(alpha_id != 0, "alpha has a valid primary session");
            desktop.select(alpha);
            desktop.verify_render_clean();

            desktop.type_and_submit(alpha, kTurn1Prompt);
            const auto* pre = wait_for_stream(desktop, alpha_id);
            require(sends == 1u && pre && is_visible_stream_prefix(pre->streaming_text(), kPreToolText),
                    "turn 1 displayed pre-tool streaming prefix");

            host.enqueue_stdout(
                "alpha",
                R"({"type":"assistant","message":{"id":"mtr-tool","content":[{"type":"tool_use","id":"toolu_disc","name":"Bash","input":{"command":"make test"}}]}})");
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
        }
        // Desktop destroyed -> server.stop_sync_channel() called while ToolCall is in flight.

        // 2. While disconnected, emit ToolResult + post-tool text + Done and pump server (zero UAF!).
        const std::string alpha_sid = std::to_string(alpha_id);
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_disc","is_error":false,"content":"all tests passed"}]}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mtr-m2"}}})");
        enqueue_completion(host, "alpha", kPostToolText, kPostToolText);

        for (unsigned i = 0; i < 12; ++i) {
            server.pump_sync();
            (void)server.tick_bus();
            const auto* snap = server.drivers().session(alpha_sid);
            if (snap && snap->open_turn == 0 && nexus::app::test::spoken(snap->transcript).size() == 3) break;
        }
        const auto* settled_disconnected = server.drivers().session(alpha_sid);
        require(settled_disconnected && settled_disconnected->open_turn == 0 &&
                    settled_disconnected->next_turn == 2 &&
                    nexus::app::test::spoken(settled_disconnected->transcript).size() == 3 &&
                    nexus::app::test::spoken(settled_disconnected->transcript)[0].text == kTurn1Prompt &&
                    nexus::app::test::spoken(settled_disconnected->transcript)[1].text == kPreToolText &&
                    nexus::app::test::spoken(settled_disconnected->transcript)[2].text == kPostToolText,
                "server completed ToolResult + post-tool text + Done while window was disconnected");
        require(sends == 1u, "disconnected server polling did not replay Turn 1");

        // 3. Reconnect desktop window -> snapshot catches up all 3 settled entries cleanly.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            require(alpha.session_id == alpha_id, "reconnected window sees same alpha session");
            desktop.select(alpha);

            require(desktop.pump_until([&] {
                        const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop.transcript(alpha_id);
                        return cs.look == sync::CursorLook::Grey &&
                               view && view->streaming_text().empty() &&
                               nexus::app::test::spoken(*view).size() == 3 &&
                               nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                               nexus::app::test::spoken(*view)[1].text == kPreToolText &&
                               nexus::app::test::spoken(*view)[2].text == kPostToolText;
                    }),
                    "reconnected window caught up all 3 settled entries (Grey) with zero duplicates");
            desktop.verify_render_clean();
            require(sends == 1u, "reconnect did not replay Turn 1");

            // 4. Submit & settle Turn 2 (5 entries total, sends == 2).
            desktop.type_and_submit(alpha, kTurn2Prompt);
            const auto* t2 = wait_for_stream(desktop, alpha_id);
            require(sends == 2u && t2 && is_visible_stream_prefix(t2->streaming_text(), kTurn2Partial),
                    "turn 2 streamed cleanly after mid-tool reconnect");
            enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
            require(desktop.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* view = desktop.transcript(alpha_id);
                        return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                               view && view->streaming_text().empty() &&
                               nexus::app::test::spoken(*view).size() == 5 &&
                               nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                               nexus::app::test::spoken(*view)[4].text == kTurn2Answer;
                    }),
                    "turn 2 settled cleanly (5 entries total)");
            desktop.verify_render_clean();
        }
    }

    // 5. Full server + desktop reopen: preserves all 5 entries verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && nexus::app::test::spoken(*view).size() == 5 &&
                    nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                    nexus::app::test::spoken(*view)[1].text == kPreToolText &&
                    nexus::app::test::spoken(*view)[2].text == kPostToolText &&
                    nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                    nexus::app::test::spoken(*view)[4].text == kTurn2Answer,
                "reopened desktop window preserved all 5 entries verbatim");
        desktop.verify_render_clean();
        require(sends == 2u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_mid_tool_disconnect_reconnect_and_reopen(argv[1]);
        std::cout << "desktop mid-tool-call disconnect/reconnect and reopen: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
