#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: execute 3 chained tool calls with interleaved text.";
constexpr char kSeg1[] = "Step 1: inspecting repo ";
constexpr char kSeg2[] = "Step 2: running build ";
constexpr char kSeg3[] = "Step 3: verifying tests ";
constexpr char kSeg4Partial[] = "Step 4: all 3 tools ";
constexpr char kSeg4Suffix[] = "passed cleanly.";
constexpr char kSeg4Full[] = "Step 4: all 3 tools passed cleanly.";

void test_chained_multi_tool_calls_and_reopen(const char* repo_root) {
    Scratch state("nexus-multitool");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mt-m1"}}})",
                make_text_delta(kSeg1),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b816";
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

        // 1. Submit Turn 1 -> observe Seg 1 streaming (open_turn == 1, Pulse).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* s1 = wait_for_stream(desktop, alpha_id);
        require(sends == 1u && s1 && is_visible_stream_prefix(s1->streaming_text(), kSeg1),
                "segment 1 streaming visible");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse;
                }),
                "turn 1 open and Pulse during segment 1");
        desktop.verify_render_clean();

        // Helper for each chained tool_use -> tool_result cycle.
        auto run_tool_cycle = [&](const std::string& tool_id, const std::string& tool_name,
                                  const std::string& cmd, const std::string& result_text,
                                  std::size_t expected_sealed_entries, std::string_view sealed_text,
                                  const char* label) {
            host.enqueue_stdout(
                "alpha",
                R"({"type":"assistant","message":{"id":"mt-a-)" + tool_id +
                    R"(","content":[{"type":"tool_use","id":")" + tool_id + R"(","name":")" +
                    tool_name + R"(","input":{"command":")" + cmd + R"("}}]}})");
            require(desktop.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* view = desktop.transcript(alpha_id);
                        return drv && drv->open_turn == 1 && view && view->streaming_text().empty() &&
                               view->committed_entries().size() == expected_sealed_entries &&
                               view->committed_entries().back().text == sealed_text;
                    }),
                    label);
            desktop.verify_render_clean();

            host.enqueue_stdout(
                "alpha",
                R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":")" +
                    tool_id + R"(","is_error":false,"content":")" + result_text + R"("}]}})");
            desktop.pump();
            require(server.drivers().session(alpha_sid)->open_turn == 1, label);
            desktop.verify_render_clean();
        };

        // 2a. Tool cycle #1 (seals Seg 1 -> 2 entries total: [prompt, Seg1]).
        run_tool_cycle("toolu_1", "Bash", "git status", "clean", 2u, kSeg1,
                       "tool cycle 1 sealed Seg 1 while keeping turn 1 open");

        // Stream Seg 2 -> Tool cycle #2 (seals Seg 2 -> 3 entries total: [prompt, Seg1, Seg2]).
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mt-m2"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kSeg2));
        const auto* s2 = wait_for_stream(desktop, alpha_id);
        require(s2 && is_visible_stream_prefix(s2->streaming_text(), kSeg2),
                "segment 2 streaming visible");
        run_tool_cycle("toolu_2", "Bash", "cmake --build", "build ok", 3u, kSeg2,
                       "tool cycle 2 sealed Seg 2 while keeping turn 1 open");

        // Stream Seg 3 -> Tool cycle #3 (seals Seg 3 -> 4 entries total: [prompt, Seg1, Seg2, Seg3]).
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mt-m3"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kSeg3));
        const auto* s3 = wait_for_stream(desktop, alpha_id);
        require(s3 && is_visible_stream_prefix(s3->streaming_text(), kSeg3),
                "segment 3 streaming visible");
        run_tool_cycle("toolu_3", "Bash", "ctest", "100% passed", 4u, kSeg3,
                       "tool cycle 3 sealed Seg 3 while keeping turn 1 open");

        // 2b. Final closing text (Seg 4) + Done -> settles cleanly with all 4 text segments in order!
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"mt-m4"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kSeg4Partial));
        const auto* s4 = wait_for_stream(desktop, alpha_id);
        require(s4 && is_visible_stream_prefix(s4->streaming_text(), kSeg4Partial),
                "segment 4 closing streaming visible");
        enqueue_completion(host, "alpha", kSeg4Suffix, kSeg4Full);

        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 5 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kSeg1 &&
                           view->committed_entries()[2].text == kSeg2 &&
                           view->committed_entries()[3].text == kSeg3 &&
                           view->committed_entries()[4].text == kSeg4Full;
                }),
                "turn 1 settled cleanly (Grey) with all 4 text segments in exact chronological order");
        desktop.verify_render_clean();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "single prompt and single driver handled all 3 chained tool calls");
    }

    // 3. Full server + desktop reopen: all 5 entries survive verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 5 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kSeg1 &&
                    view->committed_entries()[2].text == kSeg2 &&
                    view->committed_entries()[3].text == kSeg3 &&
                    view->committed_entries()[4].text == kSeg4Full,
                "reopened desktop window preserved all 4 text segments in exact order");
        const auto has_tool = [&](const std::string& text) {
            const auto raw = desktop.window_sync()->get(sync::kKindSessionTranscript, std::to_string(alpha_id));
            return raw && std::string(raw->value.begin(), raw->value.end()).find(text) != std::string::npos;
        };
        require(!has_tool("Bash:"), "hidden window received a tool line after reopen");
        desktop.shell().set_hide_mode(false);
        require(desktop.pump_until([&] {
                    const auto* expanded = desktop.transcript(alpha_id);
                    if (!expanded || expanded->committed_entries().size() != 8) return false;
                    const auto& entries = expanded->committed_entries();
                    return entries[2].kind == window::TranscriptEntryKind::Tool &&
                           entries[2].text == "Bash: git status" && entries[4].text == "Bash: cmake --build" &&
                           entries[6].text == "Bash: ctest" && entries[7].text == kSeg4Full;
                }),
                "show restored three persisted tools between the four replies");
        require(has_tool("Bash: git status"), "full view is missing tool summaries");
        desktop.shell().set_hide_mode(true);
        require(desktop.pump_until([&] {
                    const auto* visible = desktop.transcript(alpha_id);
                    return visible && visible->committed_entries().size() == 5 && !has_tool("Bash:");
                }),
                "hide must remove tools from the replica while retaining the prose");
        desktop.verify_render_clean();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_chained_multi_tool_calls_and_reopen(argv[1]);
        std::cout << "desktop chained multi-tool-call turn and reopen: 3/3 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
