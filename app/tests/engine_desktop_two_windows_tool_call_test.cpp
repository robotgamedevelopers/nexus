// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing Live ToolCall -> ToolResult Streaming + Turn 2 Submitted by Window B
// & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      both viewing alpha via desktop_test_harness.h.
//   2. Window A submits Turn 1 -> both windows observe pre-tool stream
//      (is_visible_stream_prefix, open_turn == 1, CursorLook::Pulse), then
//      proto::ToolCall + proto::ToolResult (both stay open_turn == 1,
//      verify_render_clean()), then post-tool stream + Done -> BOTH windows settle
//      identically (3 entries: [prompt1, pre-tool, post-tool], open_turn == 0,
//      CursorLook::Grey, zero duplicates).
//   3. Window B submits Turn 2 -> both windows observe stream & settle (5 entries,
//      sends == 2, spawned_specs == 1), and full server + desktop reopen preserves
//      all 5 entries verbatim with zero replay (sends == 2, spawned_specs == 1).
#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

int g_checks = 0;

void check(bool ok, const char* message) {
    ++g_checks;
    test::require(ok, message);
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        check(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        check(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                          "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
              "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        check(!frame.arena_overflow, "render_active_frame must not overflow arena");
        check(!frame.locked, "render_active_frame must not be locked");
        check(!frame.content_blanked, "render_active_frame must not blank content");
        check(frame.node_count > 0u, "render_active_frame produced layout nodes");
        check(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        check(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        check(window_.shell().focused_composer_session() == t.session_id,
              "selected AI tab composer owns focus on window peer");
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        check(window_.shell().draft_for_session(t.session_id).text == prompt,
              "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void verify_turn1_entries(const window::SessionTranscript* tx,
                          const std::string& p1,
                          const std::string& pre_tool,
                          const std::string& post_tool,
                          const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    check(entries.size() == 3u, label);
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1, label);
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == pre_tool, label);
    check(entries[2].kind == window::TranscriptEntryKind::Ai && entries[2].closed && entries[2].text == post_tool, label);
}

void verify_all_five_entries(const window::SessionTranscript* tx,
                             const std::string& p1,
                             const std::string& pre_tool,
                             const std::string& post_tool,
                             const std::string& p2,
                             const std::string& r2,
                             const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    check(entries.size() == 5u, label);
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1, label);
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == pre_tool, label);
    check(entries[2].kind == window::TranscriptEntryKind::Ai && entries[2].closed && entries[2].text == post_tool, label);
    check(entries[3].kind == window::TranscriptEntryKind::Person && entries[3].text == p2, label);
    check(entries[4].kind == window::TranscriptEntryKind::Ai && entries[4].closed && entries[4].text == r2, label);
}

void run_two_windows_tool_call_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-tool");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A: inspect repo status via tool call.";
    const std::string pre_tool = "Checking repository status now.";
    const std::string post_part = "Tool finished: ";
    const std::string post_tail = "working tree is clean.";
    const std::string post_full = post_part + post_tail;

    const std::string p2 = "Turn 2 from Window B: confirm follow-up after tool call.";
    const std::string r2_part = "Follow-up confirmed ";
    const std::string r2_tail = "and synced across both windows.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-m1"}}})",
                test::make_text_delta(pre_tool),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-m3"}}})",
                test::make_text_delta(r2_part),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.repo_root = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b819";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phase 1: Turn 1 (Window A) with ToolCall -> ToolResult + Turn 2 (Window B) ---
    {
        engine::UnifiedServerEngine server(server_cfg);
        check(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        // Window A via UnifiedServerEngine::start_sync_channel
        sync::MemoryChannelPair link_a;
        check(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        // Window B via concurrent ServerSync on server.store()
        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        check(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 10) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                check(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        pump_all();
        check(win_a.ready() && win_b.ready(), "both desktop windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        alpha_sid = alpha_a.session_id;
        const std::string alpha_sid_str = std::to_string(alpha_sid);
        check(alpha_sid != 0u && alpha_b.session_id == alpha_sid,
              "both windows share the same alpha session_id");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 1. Window A submits Turn 1 -> both windows observe pre-tool open stream (open_turn == 1, Pulse).
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 1u && drv && drv->open_turn == 1 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), pre_tool) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), pre_tool);
        }), "both windows observed pre-tool stream with open_turn == 1 and CursorLook::Pulse");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 2. Emit ToolCall -> seals pre-tool text while keeping open_turn == 1 & Pulse on both windows.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"tc-tool","content":[{"type":"tool_use","id":"toolu_1","name":"Bash","input":{"command":"git status"}}]}})");
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 1 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 2u &&
                   nexus::app::test::spoken(*ta)[1].text == pre_tool &&
                   tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 2u &&
                   nexus::app::test::spoken(*tb)[1].text == pre_tool;
        }), "ToolCall sealed pre-tool text on both windows while keeping open_turn == 1");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 3. Emit ToolResult -> both windows stay open_turn == 1 & Pulse.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_1","is_error":false,"content":"On branch main"}]}})");
        pump_all(8);
        {
            const auto* drv = server.drivers().session(alpha_sid_str);
            check(drv && drv->open_turn == 1, "turn 1 remained open after ToolResult");
            check(win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                      win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse,
                  "both windows kept CursorLook::Pulse after ToolResult");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 4. Emit post-tool stream + Done -> both windows settle identically (3 entries, Grey).
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(post_part));
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), post_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), post_part);
        }), "both windows observed post-tool streaming prefix");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", post_tail, post_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 3u &&
                   tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 3u;
        }), "both windows settled Turn 1 cleanly (3 entries, open_turn == 0, CursorLook::Grey)");

        verify_turn1_entries(win_a.transcript(alpha_sid), p1, pre_tool, post_full,
                             "Window A Turn 1 matches [prompt1, pre-tool, post-tool] verbatim");
        verify_turn1_entries(win_b.transcript(alpha_sid), p1, pre_tool, post_full,
                             "Window B Turn 1 matches [prompt1, pre-tool, post-tool] verbatim");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 5. Window B submits Turn 2 -> both windows observe stream & settle (5 entries, sends == 2).
        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 2u && drv && drv->open_turn == 2 &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Window B Turn 2 open stream");
        check(host.spawned_specs().size() == 1u, "Turn 2 reused single live alpha driver");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 2 submit");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 5u &&
                   tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 5u;
        }), "both windows settled Turn 2 cleanly (5 total entries)");

        verify_all_five_entries(win_a.transcript(alpha_sid), p1, pre_tool, post_full, p2, r2_full,
                                "Window A final transcript matches all 5 entries verbatim");
        verify_all_five_entries(win_b.transcript(alpha_sid), p1, pre_tool, post_full, p2, r2_full,
                                "Window B final transcript matches all 5 entries verbatim");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 after Turn 2 settle");

        server.stop_sync_channel();
    }

    // --- Phase 2: Full server + desktop reopen preserves all 5 entries verbatim with zero replay ---
    {
        unsigned reopened_sends = 0;
        test::PerSessionMockHost reopened_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++reopened_sends;
            return {};
        });
        engine::EngineConfig reopened_cfg = server_cfg;
        reopened_cfg.driver_process_host_override = &reopened_host;

        engine::UnifiedServerEngine reopened_server(reopened_cfg);
        check(reopened_server.open().ok(), "reopen UnifiedServerEngine");

        test::Desktop reopened(reopened_server, reopened_cfg);
        const auto alpha = reopened.tab("alpha");
        check(alpha.session_id == alpha_sid, "reopened alpha preserved session_id");
        reopened.select(alpha);

        verify_all_five_entries(reopened.transcript(alpha_sid), p1, pre_tool, post_full, p2, r2_full,
                                "reopened desktop transcript preserves all 5 entries verbatim");
        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                  nexus::app::test::spoken(durable->transcript).size() == 5u,
              "reopened driver store preserved all 5 transcript items");
        reopened.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across tool-call + Turn 2 + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_tool_call_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_tool_call_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_tool_call_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
