#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: run a tool call and report back.";
constexpr char kPreToolText[] = "Checking workspace ";
constexpr char kPostToolPartial[] = "Tool finished: ";
constexpr char kPostToolSuffix[] = "all clean.";
constexpr char kPostToolFull[] = "Tool finished: all clean.";

constexpr char kTurn2Prompt[] = "Turn 2: follow-up after tool call.";
constexpr char kTurn2Partial[] = "Turn 2 ";
constexpr char kTurn2Suffix[] = "done.";
constexpr char kTurn2Full[] = "Turn 2 done.";

void require_clean_render(Desktop& desktop, std::uint64_t& anim_step, const char* label) {
    const auto frame = desktop.shell().render_active_frame(anim_step++);
    require(!frame.arena_overflow && frame.cmd_count > 0 && frame.node_count > 0, label);
}

void test_tool_call_lifecycle(const char* repo_root) {
    Scratch state("nexus-toolcall");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-m3"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b805";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t anim_step = 1;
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
        require_clean_render(desktop, anim_step, "initial idle render succeeded");

        // 1. Submit Turn 1 -> pre-tool streaming text.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* pre_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1 && pre_stream &&
                    is_visible_stream_prefix(pre_stream->streaming_text(), kPreToolText),
                "turn 1 displayed pre-tool streaming prefix");
        require(server.drivers().session(alpha_sid)->open_turn == 1,
                "turn 1 is open during pre-tool streaming");
        require_clean_render(desktop, anim_step, "pre-tool streaming render succeeded");

        // 2. Emit ToolCall (seals pre-tool text block) -> verify open_turn stays 1.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"tc-tool","content":[{"type":"tool_use","id":"toolu_1","name":"Bash","input":{"command":"git status"}}]}})");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() >= 2 &&
                           nexus::app::test::spoken(*view)[1].text == kPreToolText;
                }),
                "ToolCall sealed pre-tool text while keeping turn 1 open");
        require_clean_render(desktop, anim_step, "in-flight ToolCall render succeeded");

        // 3. Emit ToolResult -> verify open_turn STILL 1.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_1","is_error":false,"content":"On branch main"}]}})");
        desktop.pump();
        require(server.drivers().session(alpha_sid)->open_turn == 1,
                "turn 1 remained open after ToolResult");
        require_clean_render(desktop, anim_step, "post-ToolResult render succeeded");

        // 4. Emit post-tool streaming text -> Done -> verify Turn 1 settles cleanly.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-m2"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kPostToolPartial));
        const auto* post_stream = wait_for_stream(desktop, alpha_id);
        require(post_stream && is_visible_stream_prefix(post_stream->streaming_text(), kPostToolPartial),
                "post-tool streaming prefix visible");
        require_clean_render(desktop, anim_step, "post-tool streaming render succeeded");

        enqueue_completion(host, "alpha", kPostToolSuffix, kPostToolFull);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 3 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kPreToolText &&
                           nexus::app::test::spoken(*view)[2].text == kPostToolFull;
                }),
                "turn 1 settled cleanly with pre-tool and post-tool entries in order");
        require_clean_render(desktop, anim_step, "post-turn-1 settled render succeeded");

        // 5. Submit & complete Turn 2 cleanly afterward.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 2 && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "turn 2 streamed cleanly after tool-call turn");
        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 5 &&
                           nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                           nexus::app::test::spoken(*view)[4].text == kTurn2Full;
                }),
                "turn 2 settled cleanly with 5 total entries");
        expected_entries = nexus::app::test::spoken(*desktop.transcript(alpha_id)).size();
        require(sends == 2 && host.spawned_specs().size() == 1,
                "single live driver handled both turns with exact send count");
    }

    // 6. Reopen server + desktop window: both turns persist verbatim with zero duplicates and zero replay.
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
                    nexus::app::test::spoken(*view).size() == expected_entries &&
                    nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                    nexus::app::test::spoken(*view)[1].text == kPreToolText &&
                    nexus::app::test::spoken(*view)[2].text == kPostToolFull &&
                    nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                    nexus::app::test::spoken(*view)[4].text == kTurn2Full,
                "reopened desktop window preserved both turns verbatim");
        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                    nexus::app::test::spoken(durable->transcript).size() == expected_entries,
                "reopened driver store preserved both completed turns");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_tool_call_lifecycle(argv[1]);
        std::cout << "desktop tool-call lifecycle: 6/6 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
