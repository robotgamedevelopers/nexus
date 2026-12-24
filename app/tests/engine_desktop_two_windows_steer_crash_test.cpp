// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing Mid-Steer Driver Crash (exit 137) + Banner -> Explicit Recovery Turn
// Submitted by Window B -> Both Windows Clear Banner & Settle + Both-Window Reopen.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      viewing alpha (with beta on roster) via desktop_test_harness.h. Verify clean
//      baseline state (verify_render_clean() on both).
//   2. Window A submits Turn 1 on alpha -> BOTH windows observe live open stream
//      (is_visible_stream_prefix, CursorLook::Pulse); beta sends a peer steer to alpha
//      (alpha_peer_steers == 1), then inject driver crash (exit 137) mid-steer ->
//      BOTH Window A and Window B synchronously reflect driver_down && has_terminal_error
//      (last_exit_status == 137), active identical SessionStatusBanner, settled cursor
//      (CursorLook::Red != Pulse), 0 pending outbox rows, spawned_specs == 1, zero silent
//      steer auto-replay, and verify_render_clean() on both.
//   3. Window B submits explicit recovery Turn 2 on alpha -> spawns fresh driver #2
//      (spawned_specs == 2), BOTH Window A and Window B observe Turn 2 live stream, clear
//      the crash banner, and settle identically (CursorLook::Grey, 0 pending outbox rows,
//      verify_render_clean() on both).
//   4. Full server + both-window reopen preserves the recovered transcript and cleared
//      error state verbatim on BOTH window-a and window-b with zero driver spawns/replay
//      (verify_render_clean() on both).
#include "app/tests/spoken_entries.h"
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

std::size_t outbox_row_count(store::Store& store) {
    auto tx = store.begin();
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
    out.reserve(nexus::app::test::spoken(*tx).size());
    for (const auto& e : nexus::app::test::spoken(*tx)) {
        out.push_back(EntrySnapshot{e.kind, e.closed, e.text});
    }
    return out;
}

void verify_entries_match(const window::SessionTranscript* tx,
                          const std::vector<EntrySnapshot>& expected,
                          const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    check(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        check(entries[i].kind == expected[i].kind &&
                  entries[i].closed == expected[i].closed &&
                  entries[i].text == expected[i].text,
              label);
    }
}

void run_two_windows_steer_crash_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-scrash");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A before mid-steer exit 137 crash.";
    const std::string r1_part = "Turn 1 partial stream before mid-steer crash ";

    const std::string peer_subject = "two-window-mid-steer-crash";
    const std::string peer_body = "peer-steer-in-flight-when-alpha-crashes-137";

    const std::string p2 = "Turn 2 recovery submitted by Window B after steer crash.";
    const std::string r2_part = "Recovered on fresh driver #2 ";
    const std::string r2_tail = "and cleared crash banner on both windows.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned turn1_sends = 0;
    unsigned alpha_peer_steers = 0;
    unsigned turn2_sends = 0;
    unsigned beta_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-t1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(peer_body) != std::string_view::npos) {
            ++alpha_peer_steers;
            return {};
        }
        if (line.find(p2) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b827";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::vector<EntrySnapshot> settled_transcript;

    // --- Phases 1-3: Turn 1 + mid-steer exit 137 on both windows -> Window B recovery Turn 2 ---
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
        const auto beta_a = win_a.tab("beta");
        alpha_sid = alpha_a.session_id;
        beta_sid = beta_a.session_id;
        const std::string alpha_sid_str = std::to_string(alpha_sid);
        check(alpha_sid != 0u && beta_sid != 0u && alpha_sid != beta_sid &&
                  alpha_b.session_id == alpha_sid,
              "both windows share alpha session_id distinct from beta");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        // Phase 1: Clean baseline state on both windows.
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> beta steers -> crash (exit 137) mid-steer.
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return turn1_sends == 1u && drv && drv->open_turn == 1 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 live open stream (CursorLook::Pulse)");
        check(host.spawned_specs().size() == 1u, "alpha driver #1 spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");

        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = peer_subject;
        sreq.body = peer_body;
        check(server.bus().send(sreq).status.ok, "peer steer beta -> alpha sent");
        check(pump_until([&]() {
            (void)server.tick_bus();
            return alpha_peer_steers == 1u;
        }), "peer steer reached alpha's live driver");
        {
            const auto* pending = server.drivers().session(alpha_sid_str);
            check(pending && pending->in_flight_steers.size() == 1u && pending->delivered_steers.empty(),
                  "peer steer is in-flight awaiting acknowledgment before crash");
        }

        // Inject mid-steer crash (exit 137).
        host.inject_exit("alpha", 137);
        check(pump_until([&]() {
            (void)server.tick_bus();
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            const auto ban_a = win_a.banner_for(alpha_sid);
            const auto ban_b = win_b.banner_for(alpha_sid);
            return drv && drv->open_turn == 0 && !drv->driver_alive &&
                   drv->driver_down && drv->last_turn_errored && drv->last_exit_status == 137 &&
                   st_a && st_a->driver_down && st_a->has_terminal_error && st_a->last_exit_status == 137 &&
                   st_b && st_b->driver_down && st_b->has_terminal_error && st_b->last_exit_status == 137 &&
                   ban_a.has_value() && ban_a->active && !ban_a->summary.empty() &&
                   ban_b.has_value() && ban_b->active && !ban_b->summary.empty() &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Red &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Red;
        }), "BOTH windows synchronously reflected exit 137 driver_down + banner + Red cursor");

        {
            const auto* crashed = server.drivers().session(alpha_sid_str);
            check(crashed && crashed->delivered_steers.empty(),
                  "mid-steer crash without ack did not confirm peer steer");
            const auto ban_a = win_a.active_banner();
            const auto ban_b = win_b.active_banner();
            check(ban_a.has_value() && ban_b.has_value() &&
                      ban_a->active && ban_b->active &&
                      ban_a->summary == ban_b->summary && ban_a->code == ban_b->code,
                  "Window A and Window B display identical crash SessionStatusBanner");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Repeated ticks must NOT silently replay Turn 1, steer, or respawn driver.
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            pump_all(2);
        }
        check(turn1_sends == 1u && alpha_peer_steers == 1u && turn2_sends == 0u &&
                  beta_sends == 0u && host.spawned_specs().size() == 1u &&
                  outbox_row_count(server.store()) == 0u,
              "zero silent replay, respawn, or stuck outbox rows after mid-steer crash");

        // Phase 3: Window B submits explicit recovery Turn 2 -> spawns driver #2, clears banner, settles.
        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return turn2_sends == 1u && host.spawned_specs().size() == 2u &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "Window B recovery Turn 2 spawned driver #2 and streamed to BOTH windows");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after recovery Turn 2 submit");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            (void)server.tick_bus();
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->driver_alive &&
                   !drv->driver_down && !drv->last_turn_errored &&
                   st_a && st_a->driver_alive && !st_a->driver_down && !st_a->has_terminal_error &&
                   st_b && st_b->driver_alive && !st_b->driver_down && !st_b->has_terminal_error &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() &&
                   tb && tb->streaming_text().empty() &&
                   nexus::app::test::spoken(*ta).size() >= 3u &&
                   nexus::app::test::spoken(*ta).size() == nexus::app::test::spoken(*tb).size() &&
                   nexus::app::test::spoken(*ta).back().text == r2_full &&
                   nexus::app::test::spoken(*tb).back().text == r2_full;
        }), "recovery Turn 2 settled cleanly on BOTH windows and cleared crash state");

        const auto cleared_a = win_a.active_banner();
        const auto cleared_b = win_b.active_banner();
        check(!cleared_a.has_value() || !cleared_a->active,
              "Window A cleared SessionStatusBanner after recovery Turn 2");
        check(!cleared_b.has_value() || !cleared_b->active,
              "Window B cleared SessionStatusBanner after recovery Turn 2");

        settled_transcript = snapshot_entries(win_a.transcript(alpha_sid));
        check(settled_transcript.size() >= 3u &&
                  settled_transcript.front().text == p1 &&
                  settled_transcript[settled_transcript.size() - 2u].text == p2 &&
                  settled_transcript.back().closed &&
                  settled_transcript.back().text == r2_full,
              "settled transcript preserves Turn 1 prompt and recovery Turn 2 verbatim");
        verify_entries_match(win_b.transcript(alpha_sid), settled_transcript,
                             "Window B settled transcript matches Window A verbatim");
        check(outbox_row_count(server.store()) == 0u &&
                  turn1_sends == 1u && alpha_peer_steers == 1u && turn2_sends == 1u &&
                  host.spawned_specs().size() == 2u,
              "exact send/spawn counts and 0 outbox rows after recovery");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        server.stop_sync_channel();
    }

    // --- Phase 4: Full server + BOTH-window reopen preserves recovered transcript & cleared error state ---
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
                             "reopened Window A preserved recovered transcript verbatim");
        verify_entries_match(win_b.transcript(alpha_sid), settled_transcript,
                             "reopened Window B preserved recovered transcript verbatim");

        const auto* st_a = win_a.session_status(alpha_sid);
        const auto* st_b = win_b.session_status(alpha_sid);
        check(!st_a || (!st_a->has_terminal_error && st_a->last_exit_status != 137),
              "reopened Window A has cleared terminal error and exit 137");
        check(!st_b || (!st_b->has_terminal_error && st_b->last_exit_status != 137),
              "reopened Window B has cleared terminal error and exit 137");
        check(win_a.cursor_look(alpha_sid) != sync::CursorLook::Pulse &&
                  win_b.cursor_look(alpha_sid) != sync::CursorLook::Pulse,
              "both reopened windows have non-pulsing cursor");

        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && !durable->last_turn_errored &&
                  nexus::app::test::spoken(durable->transcript).size() == settled_transcript.size(),
              "reopened driver store preserved non-errored recovered transcript");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty() &&
                  outbox_row_count(reopened_server.store()) == 0u,
              "full reopen must not spawn drivers, replay prompts/steers, or leave outbox rows");

        reopened_server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_steer_crash_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_steer_crash_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_steer_crash_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
