// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// With Independent ClientLock on Window A While Window B Executes Turn 1 ->
// Window A Unlocks, Sees Turn 1 Verbatim, Submits Turn 2 -> Both Settle & Reopen.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      viewing alpha via desktop_test_harness.h. Verify clean baseline state on both
//      windows (verify_render_clean()).
//   2. Engage ClientLock on Window A -> verify Window A renders locked + content_blanked
//      cleanly and rejects/blocks composer input while locked; Window B stays unlocked
//      and renders cleanly (verify_render_clean()).
//   3. While Window A is locked, Window B submits Turn 1 on alpha -> Window B observes
//      live stream (is_visible_stream_prefix) and settles cleanly (2 entries,
//      CursorLook::Grey, verify_render_clean()); Window A stays cleanly locked without
//      crashing, leaking Turn 1 text into DrawCmds, or accepting composer input.
//   4. Unlock Window A cleanly -> Window A immediately reflects Turn 1's 2-entry
//      transcript verbatim, then submits Turn 2 from Window A -> BOTH Window A and
//      Window B observe Turn 2 stream and settle identically (4 entries, sends == 2,
//      spawned_specs == 1, verify_render_clean() on both). Full server + both-window
//      reopen preserves all 4 entries verbatim on BOTH windows with zero spawns/replay.
#include "desktop_test_harness.h"
#include "app/engine/engine_clock.h"

#include <chrono>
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

// The test's times come from the engine's own injected clock (engine_clock.h), the one the window stamps input
// with, never from real time.
const bus::Clock* g_clock = nullptr;

double steady_now_sec() noexcept {
    return std::chrono::duration<double>(engine::engine_steady_now(g_clock).time_since_epoch()).count();
}

bool frame_contains_text(const window::RenderedFrame& frame, std::string_view needle) noexcept {
    if (frame.cmds == nullptr) return false;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        if (!frame.cmds[i].text.empty() && frame.cmds[i].text.find(needle) != std::string_view::npos) {
            return true;
        }
    }
    return false;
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

    window::RenderedFrame render_active_frame() {
        return window_.shell().render_active_frame(++frame_, window_.window_sync());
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
        window_.route_input(enter);
    }

    void route_text_and_enter(std::string_view prompt) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        window_.route_input(enter);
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

    window::WindowShell& shell() { return window_.shell(); }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void verify_turns(const window::SessionTranscript* tx,
                  const std::vector<std::string>& prompts,
                  const std::vector<std::string>& answers) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty after settled turns");
    const auto& entries = tx->committed_entries();
    check(entries.size() == prompts.size() * 2u, "exact 2*N committed entries with zero duplicates");
    for (std::size_t i = 0; i < prompts.size(); ++i) {
        check(entries[i * 2u].kind == window::TranscriptEntryKind::Person &&
                  entries[i * 2u].text == prompts[i],
              "person entry matches prompt verbatim");
        check(entries[i * 2u + 1u].kind == window::TranscriptEntryKind::Ai &&
                  entries[i * 2u + 1u].closed && entries[i * 2u + 1u].text == answers[i],
              "ai entry matches reply verbatim");
    }
}

void run_two_windows_client_lock_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-lock");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "TURN1_WINDOW_B_PROMPT_WHILE_A_LOCKED";
    const std::string r1_part = "TURN1_WINDOW_B_CONFIDENTIAL_REPLY ";
    const std::string r1_tail = "settled cleanly while Window A stayed locked.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "TURN2_WINDOW_A_POST_UNLOCK_PROMPT";
    const std::string r2_part = "TURN2_WINDOW_A_REPLY ";
    const std::string r2_tail = "synced to both windows after unlock.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cl-t1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cl-t2"}}})",
                test::make_text_delta(r2_part),
            };
        }
        if (line.find("BLOCKED_") != std::string_view::npos) {
            ++sends;
            return {};
        }
        return {};
    });

    bus::ManualClock clock;
    g_clock = &clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.repo_root = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b823";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phases 1-4a: Lock Window A -> Window B runs Turn 1 -> Unlock Window A -> Window A runs Turn 2 ---
    {
        engine::UnifiedServerEngine server(server_cfg);
        check(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        check(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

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

        // Phase 1: Clean baseline state on both windows.
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Engage ClientLock on Window A (independent of Window B).
        window::LockAnswer next_auth_answer = window::LockAnswer::Granted;
        unsigned auth_requests = 0;
        win_a.shell().client_lock() = window::ClientLock(60.0, true);
        win_a.shell().set_authenticator(window::make_platform_authenticator(
            window::PlatformAuthKind::LinuxPamPolkit,
            [&](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
                ++auth_requests;
                cb(attempt, next_auth_answer,
                   next_auth_answer == window::LockAnswer::Granted ? "granted" : "cancelled");
            }));

        check(!win_a.shell().client_lock().draws_content(), "Window A starts locked before initial unlock");
        check(win_a.shell().request_unlock(steady_now_sec()) == 1u, "Window A initial unlock issued");
        check(win_a.shell().client_lock().state() == window::LockState::Unlocked,
              "Window A initial unlock succeeded");

        // Trigger idle relock on Window A (> 60s idle).
        const double lock_base = steady_now_sec();
        win_a.shell().record_user_input(lock_base);
        win_a.shell().tick_lock(lock_base + 65.0);
        check(win_a.shell().client_lock().state() == window::LockState::Locked &&
                  win_a.shell().client_lock().reason() == window::LockReason::Idle &&
                  !win_a.shell().client_lock().draws_content(),
              "Window A entered Idle ClientLock and blanked content");

        // Configure authenticator to cancel accidental unlock triggers while locked.
        next_auth_answer = window::LockAnswer::Cancelled;

        {
            const auto locked_a = win_a.render_active_frame();
            check(locked_a.locked && locked_a.content_blanked && !locked_a.arena_overflow &&
                      locked_a.cmd_count > 0u,
                  "Window A renders locked overlay cleanly with content blanked");
        }
        win_b.verify_render_clean();

        // Attempt composer input on locked Window A -> blocked cleanly.
        win_a.route_text_and_enter("BLOCKED_WHILE_LOCKED_PROMPT");
        pump_all(4);
        check(win_a.draft(alpha_sid).text.empty(), "locked Window A rejected composer text");
        check(sends == 0u && host.spawned_specs().empty(),
              "locked Window A dispatched zero prompts and spawned zero drivers");

        // Phase 3: While Window A is locked, Window B submits & settles Turn 1 cleanly.
        win_b.type_and_enter(alpha_b, p1);
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 1u && tb && test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "Window B observed Turn 1 live open stream while Window A remained locked");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once for Window B Turn 1");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 1 submit");

        test::enqueue_completion(host, "alpha", r1_tail, r1_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "Window B settled Turn 1 cleanly (2 entries, CursorLook::Grey)");
        verify_turns(win_b.transcript(alpha_sid), {p1}, {r1_full});
        win_b.verify_render_clean();

        // Window A must remain cleanly locked, leak ZERO Turn 1 text, and block composer input.
        check(win_a.shell().client_lock().state() == window::LockState::Locked,
              "Window A remained Locked throughout Window B Turn 1");
        {
            const auto locked_after_t1 = win_a.render_active_frame();
            check(locked_after_t1.locked && locked_after_t1.content_blanked &&
                      !locked_after_t1.arena_overflow && locked_after_t1.cmd_count > 0u,
                  "Window A stays cleanly locked and blanked after Window B Turn 1");
            check(!frame_contains_text(locked_after_t1, p1) &&
                      !frame_contains_text(locked_after_t1, r1_full) &&
                      !frame_contains_text(locked_after_t1, "TURN1_WINDOW_B_"),
                  "locked Window A leaks zero Turn 1 text into DrawCmds");
        }
        win_a.route_text_and_enter("BLOCKED_AFTER_T1_PROMPT");
        pump_all(4);
        check(win_a.draft(alpha_sid).text.empty() && sends == 1u,
              "locked Window A still blocks composer input after Turn 1");

        // Phase 4: Unlock Window A -> sees Turn 1 verbatim -> submits Turn 2 -> both settle cleanly.
        next_auth_answer = window::LockAnswer::Granted;
        check(win_a.shell().request_unlock(steady_now_sec()) != 0u, "Window A unlock requested");
        check(win_a.shell().client_lock().state() == window::LockState::Unlocked &&
                  win_a.shell().client_lock().draws_content(),
              "Window A unlocked cleanly");
        check(auth_requests >= 2u, "Window A authenticator invoked for initial and post-lock unlocks");
        pump_all(4);

        win_a.verify_render_clean();
        verify_turns(win_a.transcript(alpha_sid), {p1}, {r1_full});

        win_a.type_and_enter(alpha_a, p2);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 2u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Window A Turn 2 open stream after unlock");
        check(host.spawned_specs().size() == 1u, "Turn 2 reused single live alpha driver");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 2 submit");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4u;
        }), "both windows settled Turn 2 identically (4 total entries)");

        verify_turns(win_a.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 after unlock + Turn 2");

        server.stop_sync_channel();
    }

    // --- Phase 4b: Full server + BOTH-window reopen preserves all 4 entries verbatim with zero replay ---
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

        engine::EngineConfig cfg_a = reopened_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = reopened_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        check(reopened_server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(reopened_server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        check(sync_b.start().is_ok(), "reopen Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 10) {
            for (unsigned r = 0; r < rounds; ++r) {
                reopened_server.pump_sync();
                check(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        pump_all();
        check(win_a.ready() && win_b.ready(), "both reopened desktop windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        check(alpha_a.session_id == alpha_sid && alpha_b.session_id == alpha_sid,
              "both reopened windows preserved alpha session_id");
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        verify_turns(win_a.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});

        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                  durable->transcript.size() == 4u,
              "reopened driver store preserved all 4 transcript entries");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not spawn driver or replay prompts");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across full session + reopen");

        reopened_server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_client_lock_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_client_lock_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_client_lock_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
