#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 from window-a: execute 2 chained tool calls.";
constexpr char kTurn1Seg1[] = "Turn 1 step 1: inspecting repo ";
constexpr char kTurn1Seg2[] = "Turn 1 step 2: building target ";
constexpr char kTurn1FinalPartial[] = "Turn 1 final: both tools ";
constexpr char kTurn1FinalTail[] = "succeeded cleanly.";
constexpr char kTurn1FinalFull[] = "Turn 1 final: both tools succeeded cleanly.";

constexpr char kTurn2Prompt[] = "Turn 2 from window-b: execute 3rd tool call.";
constexpr char kTurn2Seg1[] = "Turn 2 step 1: verifying suite ";
constexpr char kTurn2FinalPartial[] = "Turn 2 final: suite ";
constexpr char kTurn2FinalTail[] = "100% green.";
constexpr char kTurn2FinalFull[] = "Turn 2 final: suite 100% green.";

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

sync::ServerSync::CommandHandler make_submit_handler() {
    return sync::make_submit_prompt_command_handler(
        [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        });
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                          frame.node_count > 0u && frame.cmd_count > 0u,
                      "render_active_frame clean on window peer");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    template <class PumpFn>
    void type_and_submit(const window::TabState& t, std::string_view prompt, PumpFn&& pump_all) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        test::require(window_.shell().draft_for_session(t.session_id).text == prompt,
                      "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_entries(const WindowPeer& peer,
                     std::uint64_t sid,
                     const std::vector<std::pair<window::TranscriptEntryKind, std::string>>& expected,
                     const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = nexus::app::test::spoken(*view);
    test::require(entries.size() == expected.size(), context);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].first &&
                          entries[i].text == expected[i].second &&
                          (entries[i].kind != window::TranscriptEntryKind::Ai || entries[i].closed),
                      context);
    }
}

void test_desktop_two_windows_multi_tool_calls(const char* repo_root) {
    test::Scratch state("nexus-two-windows-multi-tool-calls");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtc-t1m1"}}})",
                test::make_text_delta(kTurn1Seg1),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtc-t2m1"}}})",
                test::make_text_delta(kTurn2Seg1),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8ee";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    std::uint64_t alpha_id = 0;

    const std::vector<std::pair<window::TranscriptEntryKind, std::string>> expected_all = {
        {window::TranscriptEntryKind::Person, kTurn1Prompt},
        {window::TranscriptEntryKind::Ai, kTurn1Seg1},
        {window::TranscriptEntryKind::Ai, kTurn1Seg2},
        {window::TranscriptEntryKind::Ai, kTurn1FinalFull},
        {window::TranscriptEntryKind::Person, kTurn2Prompt},
        {window::TranscriptEntryKind::Ai, kTurn2Seg1},
        {window::TranscriptEntryKind::Ai, kTurn2FinalFull},
    };

    // Phases 1-3: Boot 2 windows, Turn 1 with 2 sequential tool calls from Window A, Turn 2 with 3rd tool call from Window B.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 1: both desktop windows synchronized");

        // Phase 1: Both windows view alpha in clean baseline state.
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        auto wait_both_stream = [&](std::string_view expected_prefix, const char* label) {
            for (unsigned i = 0; i < 64; ++i) {
                pump_all(1);
                const auto* va = win_a.transcript(alpha_id);
                const auto* vb = win_b.transcript(alpha_id);
                if (va && vb &&
                    test::is_visible_stream_prefix(va->streaming_text(), expected_prefix) &&
                    test::is_visible_stream_prefix(vb->streaming_text(), expected_prefix) &&
                    win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                    win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                    return;
                }
            }
            throw std::runtime_error(label);
        };

        auto run_tool_cycle = [&](const std::string& tool_id, const std::string& cmd,
                                  const std::string& result_text, std::size_t expected_entries,
                                  std::string_view sealed_text, std::uint64_t expected_open_turn,
                                  const char* label) {
            host.enqueue_stdout(
                "alpha",
                R"({"type":"assistant","message":{"id":"2wmtc-a-)" + tool_id +
                    R"(","content":[{"type":"tool_use","id":")" + tool_id +
                    R"(","name":"Bash","input":{"command":")" + cmd + R"("}}]}})");
            for (unsigned i = 0; i < 64; ++i) {
                pump_all(1);
                const auto* drv = server.drivers().session(alpha_sid);
                const auto* va = win_a.transcript(alpha_id);
                const auto* vb = win_b.transcript(alpha_id);
                if (drv && drv->open_turn == expected_open_turn &&
                    va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                    nexus::app::test::spoken(*va).size() == expected_entries &&
                    nexus::app::test::spoken(*vb).size() == expected_entries &&
                    nexus::app::test::spoken(*va).back().text == sealed_text &&
                    nexus::app::test::spoken(*vb).back().text == sealed_text) {
                    break;
                }
            }
            {
                const auto* drv = server.drivers().session(alpha_sid);
                const auto* va = win_a.transcript(alpha_id);
                const auto* vb = win_b.transcript(alpha_id);
                test::require(drv && drv->open_turn == expected_open_turn &&
                                  va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                                  nexus::app::test::spoken(*va).size() == expected_entries &&
                                  nexus::app::test::spoken(*vb).size() == expected_entries &&
                                  nexus::app::test::spoken(*va).back().text == sealed_text &&
                                  nexus::app::test::spoken(*vb).back().text == sealed_text &&
                                  win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                  win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse,
                              label);
            }
            win_a.verify_render_clean();
            win_b.verify_render_clean();

            host.enqueue_stdout(
                "alpha",
                R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":")" +
                    tool_id + R"(","is_error":false,"content":")" + result_text + R"("}]}})");
            pump_all(4);
            test::require(server.drivers().session(alpha_sid)->open_turn == expected_open_turn, label);
            win_a.verify_render_clean();
            win_b.verify_render_clean();
        };

        // Phase 2: Window A submits Turn 1 -> 2 sequential tool calls + intermediate text + final reply.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        wait_both_stream(kTurn1Seg1, "Phase 2: Turn 1 Seg 1 streamed on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        run_tool_cycle("toolu_1", "git status", "clean", 2u, kTurn1Seg1, 1u,
                       "Phase 2: tool cycle #1 sealed Seg 1 identically on both windows");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtc-t1m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kTurn1Seg2));
        wait_both_stream(kTurn1Seg2, "Phase 2: Turn 1 Seg 2 streamed on both windows");

        run_tool_cycle("toolu_2", "cmake --build", "build ok", 3u, kTurn1Seg2, 1u,
                       "Phase 2: tool cycle #2 sealed Seg 2 identically on both windows");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtc-t1m3"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kTurn1FinalPartial));
        wait_both_stream(kTurn1FinalPartial, "Phase 2: Turn 1 final partial streamed on both windows");

        test::enqueue_completion(host, "alpha", kTurn1FinalTail, kTurn1FinalFull);
        pump_all();

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> after_t1 = {
            {window::TranscriptEntryKind::Person, kTurn1Prompt},
            {window::TranscriptEntryKind::Ai, kTurn1Seg1},
            {window::TranscriptEntryKind::Ai, kTurn1Seg2},
            {window::TranscriptEntryKind::Ai, kTurn1FinalFull},
        };
        require_entries(win_a, alpha_id, after_t1, "Phase 2: Window A settled Turn 1 verbatim");
        require_entries(win_b, alpha_id, after_t1, "Phase 2: Window B settled Turn 1 verbatim");
        test::require(server.drivers().session(alpha_sid)->open_turn == 0 &&
                          win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          count_pending_outbox_rows(server.store()) == 0,
                      "Phase 2: Turn 1 settled cleanly (Grey, 0 outbox rows) on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits Turn 2 -> 3rd tool call + final reply on same warm driver.
        win_b.type_and_submit(alpha_b, kTurn2Prompt, [&] { pump_all(4); });
        wait_both_stream(kTurn2Seg1, "Phase 3: Turn 2 Seg 1 streamed on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        run_tool_cycle("toolu_3", "ctest", "100% passed", 6u, kTurn2Seg1, 2u,
                       "Phase 3: tool cycle #3 sealed Turn 2 Seg 1 identically on both windows");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtc-t2m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kTurn2FinalPartial));
        wait_both_stream(kTurn2FinalPartial, "Phase 3: Turn 2 final partial streamed on both windows");

        test::enqueue_completion(host, "alpha", kTurn2FinalTail, kTurn2FinalFull);
        pump_all();

        require_entries(win_a, alpha_id, expected_all, "Phase 3: Window A settled all 7 entries verbatim");
        require_entries(win_b, alpha_id, expected_all, "Phase 3: Window B settled all 7 entries verbatim");
        test::require(sends == 2u && host.spawned_specs().size() == 1u &&
                          server.drivers().session(alpha_sid)->open_turn == 0 &&
                          win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          count_pending_outbox_rows(server.store()) == 0,
                      "Phase 3: Turn 2 settled cleanly on single warm driver across both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves all 7 entries verbatim with zero spawns/replay.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4: reopen UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4: both reopened windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 4: both reopened windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        require_entries(win_a, alpha_id, expected_all,
                        "Phase 4: Window A preserved all 7 multi-tool entries verbatim on reopen");
        require_entries(win_b, alpha_id, expected_all,
                        "Phase 4: Window B preserved all 7 multi-tool entries verbatim on reopen");
        test::require(sends == 2u && host.spawned_specs().size() == 1u,
                      "Phase 4: zero duplicate driver spawns or prompt replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <repo-root>\n";
        return 2;
    }
    try {
        test_desktop_two_windows_multi_tool_calls(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_multi_tool_calls_test\n";
    return 0;
}
