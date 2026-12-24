#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: live window handover while ToolCall is in flight.";
constexpr char kPreToolText[] = "Running tool before window handover ";
constexpr char kPostToolPartial[] = "Tool completed after handover ";
constexpr char kPostToolSuffix[] = "cleanly.";
constexpr char kPostToolFull[] = "Tool completed after handover cleanly.";

constexpr char kTurn2Prompt[] = "Continue from the replacement window.";
constexpr char kTurn2Partial[] = "Replacement window ";
constexpr char kTurn2Answer[] = "Replacement window ready.";

bool both_turns_settled(const window::SessionTranscript* view) {
    if (!view || !view->streaming_text().empty()) return false;
    const auto& entries = nexus::app::test::spoken(*view);
    return entries.size() == 5 && entries[0].text == kTurn1Prompt &&
           entries[1].text == kPreToolText && entries[2].text == kPostToolFull &&
           entries[3].text == kTurn2Prompt && entries[4].text == kTurn2Answer;
}

void test_live_window_handover_mid_tool_call(const char* repo_root) {
    Scratch state("nexus-tcho");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcho-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        if (seat == "alpha" && line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcho-m3"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b818";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        std::vector<std::uint8_t> window_handover_blob;
        // 1 & 2. Boot Window 1, submit Turn 1, emit ToolCall, save handover while ToolCall is in flight.
        {
            Desktop desktop1(server, config);
            const auto alpha = desktop1.tab("alpha");
            alpha_id = alpha.session_id;
            const std::string alpha_sid = std::to_string(alpha_id);
            require(alpha_id != 0, "alpha has a valid primary session");
            desktop1.select(alpha);
            desktop1.verify_render_clean();

            desktop1.type_and_submit(alpha, kTurn1Prompt);
            const auto* pre = wait_for_stream(desktop1, alpha_id);
            require(sends == 1u && pre && is_visible_stream_prefix(pre->streaming_text(), kPreToolText),
                    "turn 1 displayed pre-tool streaming prefix");

            host.enqueue_stdout(
                "alpha",
                R"({"type":"assistant","message":{"id":"tcho-tool","content":[{"type":"tool_use","id":"toolu_ho","name":"Bash","input":{"command":"ctest"}}]}})");
            require(desktop1.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto cs = desktop1.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop1.transcript(alpha_id);
                        return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                               view && view->streaming_text().empty() &&
                               nexus::app::test::spoken(*view).size() == 2 &&
                               nexus::app::test::spoken(*view)[1].text == kPreToolText;
                    }),
                    "ToolCall sealed pre-tool text while keeping turn 1 open and Pulse");
            desktop1.verify_render_clean();

            store::Bytes sync_blob;
            require(desktop1.window_sync()->save_handover(sync_blob, true).is_ok() && !sync_blob.empty(),
                    "WindowSync::save_handover serialized live replica mid-ToolCall");
            require(desktop1.window().save_handover(window_handover_blob).ok() &&
                        !window_handover_blob.empty(),
                    "UnifiedWindowEngine::save_handover serialized live window mid-ToolCall");
        }
        // Window 1 torn down; restore into Window 2 on the same live server while ToolCall is still in flight.
        const std::string alpha_sid = std::to_string(alpha_id);
        {
            Desktop desktop2(server, config, &window_handover_blob);
            const auto alpha2 = desktop2.tab("alpha");
            require(alpha2.session_id == alpha_id, "handed-over Window 2 retained alpha session identity");
            require(desktop2.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto cs = desktop2.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop2.transcript(alpha_id);
                        return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                               view && view->streaming_text().empty() &&
                               nexus::app::test::spoken(*view).size() == 2 &&
                               nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                               nexus::app::test::spoken(*view)[1].text == kPreToolText;
                    }),
                    "handed-over Window 2 preserved open_turn == 1, Pulse, and pre-tool text");
            desktop2.verify_render_clean();
            require(sends == 1u && host.spawned_specs().size() == 1u,
                    "live handover mid-ToolCall did not replay Turn 1");

            // 3. Emit ToolResult + post-tool text + Done -> Window 2 settles Turn 1 cleanly.
            host.enqueue_stdout(
                "alpha",
                R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_ho","is_error":false,"content":"ok"}]}})");
            host.enqueue_stdout(
                "alpha",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcho-m2"}}})");
            host.enqueue_stdout("alpha", make_text_delta(kPostToolPartial));
            const auto* post = wait_for_stream(desktop2, alpha_id);
            require(post && is_visible_stream_prefix(post->streaming_text(), kPostToolPartial),
                    "Window 2 received post-tool streaming prefix");
            desktop2.verify_render_clean();

            enqueue_completion(host, "alpha", kPostToolSuffix, kPostToolFull);
            require(desktop2.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto cs = desktop2.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop2.transcript(alpha_id);
                        return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                               cs.look == sync::CursorLook::Grey &&
                               view && view->streaming_text().empty() &&
                               nexus::app::test::spoken(*view).size() == 3 &&
                               nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                               nexus::app::test::spoken(*view)[1].text == kPreToolText &&
                               nexus::app::test::spoken(*view)[2].text == kPostToolFull;
                    }),
                    "Window 2 settled Turn 1 cleanly (3 entries, Grey) with zero duplicates");
            desktop2.verify_render_clean();

            // The replacement must also be able to send the next command exactly once.
            desktop2.type_and_submit(alpha2, kTurn2Prompt);
            const auto* followup = wait_for_stream(desktop2, alpha_id);
            require(sends == 2u && followup &&
                        is_visible_stream_prefix(followup->streaming_text(), kTurn2Partial),
                    "replacement window submitted Turn 2 and received its stream");
            enqueue_completion(host, "alpha", "ready.", kTurn2Answer);
            require(desktop2.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                               both_turns_settled(desktop2.transcript(alpha_id));
                    }),
                    "both turns settled in the replacement window");
            desktop2.verify_render_clean();
        }
    }

    // 4. Reopen both turns without replaying either command.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        require(both_turns_settled(desktop.transcript(alpha_id)),
                "reopened desktop window preserved all five entries verbatim");
        desktop.verify_render_clean();
        require(sends == 2u && host.spawned_specs().size() == 1u,
                "reopen did not replay either turn");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_live_window_handover_mid_tool_call(argv[1]);
        std::cout << "desktop live window handover mid-tool-call: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
