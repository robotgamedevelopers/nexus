// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing SignInNeeded (proto::ErrorCode::NoCredential) + Queued Prompt from
// Window B -> Resume After Sign-In -> Both Windows Clear Banner & Settle +
// Both-Window Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      viewing alpha. Submit baseline Turn 1 from window-a -> both windows observe
//      Turn 1 settled cleanly (verify_render_clean() on both).
//   2. Submit Turn 2 from window-a and inject SignInNeeded (proto::ErrorCode::NoCredential)
//      -> BOTH window-a and window-b synchronously reflect sign_in_held, driver_down,
//      has_terminal_error, error_code == "no_credential", visible SessionStatusBanner,
//      settled cursor, 0 pending outbox rows, verify_render_clean() on both.
//   3. Submit queued prompt Turn 3 from window-b while alpha is sign-in held -> stays
//      held/queued (zero premature spawn/send across ticks). Call resume_after_sign_in ->
//      window-b's queued prompt drains automatically & completes cleanly, clearing the
//      sign-in banner on BOTH window-a and window-b with identical transcripts and
//      verify_render_clean() on both.
//   4. Full server + both-window reopen preserves the full transcript and cleared error
//      state verbatim on both windows with zero spawns/replay.
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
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

std::string make_mock_text(std::uint64_t turn, std::string delta) {
    drivers::proto::Text txt;
    txt.turn = turn;
    txt.delta = std::move(delta);
    return drivers::proto::encode_driver_message(txt);
}

std::string make_mock_done(std::uint64_t turn) {
    drivers::proto::Done done;
    done.turn = turn;
    done.outcome = drivers::proto::Outcome::Ok;
    return drivers::proto::encode_driver_message(done);
}

std::string make_mock_error(std::uint64_t turn, drivers::proto::ErrorCode code, std::string cause) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = code;
    er.cause = std::move(cause);
    return drivers::proto::encode_driver_message(er);
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    check(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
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

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> banner_for(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

    std::optional<window::SessionStatusBanner> active_banner() const {
        return window_.shell().active_session_status_banner();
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

struct EntrySnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<EntrySnapshot> snapshot_entries(const window::SessionTranscript* tx) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty when snapshotting");
    std::vector<EntrySnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& e : tx->committed_entries()) {
        out.push_back(EntrySnapshot{e.kind, e.closed, e.text});
    }
    return out;
}

void verify_entries_match(const window::SessionTranscript* tx,
                          const std::vector<EntrySnapshot>& expected,
                          const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    check(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        check(entries[i].kind == expected[i].kind &&
                  entries[i].closed == expected[i].closed &&
                  entries[i].text == expected[i].text,
              label);
    }
}

void run_two_windows_sign_in_sync_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-signin");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 baseline submitted by Window A.";
    const std::string r1_part = "Turn 1 baseline ";
    const std::string r1_tail = "completed cleanly.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Turn 2 from Window A that hits NoCredential sign-in hold.";
    const std::string r2_part = "Turn 2 partial before auth error ";
    const std::string no_cred_cause = "Account token expired; sign in required.";

    const std::string p3 = "Turn 3 queued from Window B while alpha is sign-in held.";
    const std::string r3_part = "Queued Turn 3 resumed after sign-in ";
    const std::string r3_tail = "and settled across both windows.";
    const std::string r3_full = r3_part + r3_tail;

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned turn3_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++turn1_sends;
            return {make_mock_text(1, r1_part)};
        }
        if (line.find(p2) != std::string_view::npos) {
            ++turn2_sends;
            return {make_mock_text(2, r2_part)};
        }
        if (line.find(p3) != std::string_view::npos) {
            ++turn3_sends;
            return {make_mock_text(3, r3_part)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.repo_root = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b821";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::vector<EntrySnapshot> settled_transcript;

    // --- Phases 1-3: Baseline -> SignInNeeded on both windows -> Queued prompt (Window B) -> Resume ---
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

        // Switch alpha to Harness::Mock so we can inject proto::Error{NoCredential} directly.
        {
            const auto* snap = server.drivers().session(alpha_sid_str);
            check(snap != nullptr, "alpha driver session exists");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Mock;
            check(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                  "switch alpha session harness to Mock");
        }

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 1: Baseline Turn 1 from window-a -> both windows settle cleanly.
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return turn1_sends == 1u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed baseline Turn 1 open stream");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");

        host.enqueue_stdout("alpha", make_mock_text(1, r1_tail));
        host.enqueue_stdout("alpha", make_mock_done(1));
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   ta->committed_entries()[0].text == p1 && ta->committed_entries()[1].text == r1_full &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u &&
                   tb->committed_entries()[0].text == p1 && tb->committed_entries()[1].text == r1_full;
        }), "both windows settled baseline Turn 1 cleanly");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Submit Turn 2 from window-a, queue Turn 3 from window-b while Turn 2 is open,
        // then inject SignInNeeded (NoCredential) on Turn 2.
        win_a.type_and_enter(alpha_a, p2);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return turn2_sends == 1u && drv && drv->open_turn == 2 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Turn 2 open stream before NoCredential");

        win_b.type_and_enter(alpha_b, p3);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            return drv && drv->open_turn == 2 && drv->queue.size() == 1u && drv->queue[0].text == p3;
        }), "Window B prompt queued behind open Turn 2");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after queueing Turn 3");
        check(turn3_sends == 0u, "queued Turn 3 did not dispatch while Turn 2 open");

        host.enqueue_stdout("alpha", make_mock_error(2, drivers::proto::ErrorCode::NoCredential, no_cred_cause));
        check(pump_until([&]() {
            (void)server.tick_bus();
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            const auto ban_a = win_a.banner_for(alpha_sid);
            const auto ban_b = win_b.banner_for(alpha_sid);
            return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                   drv->queue.size() == 1u && drv->queue[0].text == p3 &&
                   st_a && st_a->sign_in_held && st_a->driver_down &&
                   st_a->has_terminal_error && st_a->error_code == "no_credential" &&
                   st_b && st_b->sign_in_held && st_b->driver_down &&
                   st_b->has_terminal_error && st_b->error_code == "no_credential" &&
                   ban_a.has_value() && ban_a->active && !ban_a->summary.empty() &&
                   ban_b.has_value() && ban_b->active && !ban_b->summary.empty() &&
                   win_a.cursor_look(alpha_sid) != sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) != sync::CursorLook::Pulse;
        }), "BOTH windows synchronously reflected NoCredential sign_in_held banner and settled cursor");

        const auto ban_a = win_a.active_banner();
        const auto ban_b = win_b.active_banner();
        check(ban_a.has_value() && ban_b.has_value() &&
                  ban_a->active && ban_b->active &&
                  ban_a->summary == ban_b->summary && ban_a->code == ban_b->code,
              "Window A and Window B display identical sign-in-needed SessionStatusBanner");
        check(count_pending_outbox_rows(server.store()) == 0u,
              "zero pending outbox rows after NoCredential");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Verify queued Turn 3 from window-b stays held across ticks; then resume_after_sign_in.
        const std::size_t spawns_while_held = host.spawned_specs().size();

        // Repeated ticks while held MUST NOT prematurely spawn or dispatch Turn 3.
        for (unsigned i = 0; i < 8; ++i) {
            (void)server.tick_bus();
            pump_all(2);
        }
        {
            const auto* drv = server.drivers().session(alpha_sid_str);
            check(drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                      drv->queue.size() == 1u && drv->queue[0].text == p3 &&
                      turn1_sends == 1u && turn2_sends == 1u && turn3_sends == 0u &&
                      host.spawned_specs().size() == spawns_while_held &&
                      count_pending_outbox_rows(server.store()) == 0u,
                  "queued Turn 3 stayed held with zero premature spawn or send");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Clear the sign-in hold via resume_after_sign_in -> Turn 3 drains automatically & completes.
        check(server.drivers().resume_after_sign_in(alpha_sid_str).is_ok(),
              "resume_after_sign_in succeeded");
        check(pump_until([&]() {
            (void)server.tick_bus();
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return turn3_sends == 1u && drv && drv->open_turn == 3 && drv->queue.empty() &&
                   !drv->sign_in_held && !drv->driver_down &&
                   st_a && !st_a->sign_in_held && !st_a->driver_down && !st_a->has_terminal_error &&
                   st_b && !st_b->sign_in_held && !st_b->driver_down && !st_b->has_terminal_error &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r3_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r3_part);
        }, 64), "resume_after_sign_in drained Window B queued Turn 3 and cleared sign-in hold on both windows");

        host.enqueue_stdout("alpha", make_mock_text(3, r3_tail));
        host.enqueue_stdout("alpha", make_mock_done(3));
        check(pump_until([&]() {
            (void)server.tick_bus();
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                   !drv->sign_in_held && !drv->driver_down &&
                   st_a && !st_a->sign_in_held && !st_a->driver_down && !st_a->has_terminal_error &&
                   st_b && !st_b->sign_in_held && !st_b->driver_down && !st_b->has_terminal_error &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() &&
                   tb && tb->streaming_text().empty() &&
                   ta->committed_entries().size() >= 5u &&
                   ta->committed_entries().size() == tb->committed_entries().size() &&
                   ta->committed_entries().back().text == r3_full &&
                   tb->committed_entries().back().text == r3_full;
        }), "Turn 3 settled cleanly on BOTH windows with sign-in hold cleared");

        const auto cleared_a = win_a.active_banner();
        const auto cleared_b = win_b.active_banner();
        check(!cleared_a.has_value() || !cleared_a->active,
              "Window A cleared SessionStatusBanner after sign-in resume");
        check(!cleared_b.has_value() || !cleared_b->active,
              "Window B cleared SessionStatusBanner after sign-in resume");

        settled_transcript = snapshot_entries(win_a.transcript(alpha_sid));
        auto has_text = [&](std::string_view needle) {
            for (const auto& e : settled_transcript) {
                if (e.text == needle) return true;
            }
            return false;
        };
        check(has_text(p1) && has_text(r1_full) && has_text(p2) && has_text(p3) && has_text(r3_full),
              "settled transcript contains baseline Turn 1, held Turn 2 prompt, and resumed Turn 3 verbatim");
        verify_entries_match(win_b.transcript(alpha_sid), settled_transcript,
                             "Window B settled transcript matches Window A verbatim");
        check(turn1_sends == 1u && turn2_sends == 1u && turn3_sends == 1u &&
                  count_pending_outbox_rows(server.store()) == 0u,
              "exact send counts (1 each) and zero pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Restore Claude harness before server reopen so roster validation matches accounts.json.
        {
            const auto* snap = server.drivers().session(alpha_sid_str);
            check(snap != nullptr, "alpha driver session exists before reopen");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            check(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                  "restore Claude harness before reopen");
        }

        server.stop_sync_channel();
    }

    // --- Phase 4: Full server + BOTH-window reopen preserves full transcript & cleared error state ---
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

        for (unsigned i = 0; i < 4; ++i) {
            (void)reopened_server.tick_bus();
            pump_all(2);
        }

        verify_entries_match(win_a.transcript(alpha_sid), settled_transcript,
                             "reopened Window A preserved full transcript verbatim");
        verify_entries_match(win_b.transcript(alpha_sid), settled_transcript,
                             "reopened Window B preserved full transcript verbatim");

        const auto* st_a = win_a.session_status(alpha_sid);
        const auto* st_b = win_b.session_status(alpha_sid);
        check(!st_a || (!st_a->sign_in_held && !st_a->has_terminal_error),
              "reopened Window A has cleared sign_in_held and terminal error");
        check(!st_b || (!st_b->sign_in_held && !st_b->has_terminal_error),
              "reopened Window B has cleared sign_in_held and terminal error");
        check(win_a.cursor_look(alpha_sid) != sync::CursorLook::Pulse &&
                  win_b.cursor_look(alpha_sid) != sync::CursorLook::Pulse,
              "both reopened windows have non-pulsing settled cursor");

        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 4 &&
                  durable->queue.empty() && !durable->sign_in_held && !durable->last_turn_errored &&
                  durable->transcript.size() == settled_transcript.size(),
              "reopened driver store preserved cleared state and full transcript");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty() &&
                  count_pending_outbox_rows(reopened_server.store()) == 0u,
              "full reopen must not spawn, replay, or leave pending outbox rows");

        reopened_server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_sign_in_sync_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_sign_in_sync_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_sign_in_sync_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
