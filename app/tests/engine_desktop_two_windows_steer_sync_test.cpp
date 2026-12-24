// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing Mid-Turn Peer Steer (beta -> alpha While Window A's Turn 1 Is Open ->
// Both Windows Settle Identically -> Window B Submits Turn 2 & Reopen) Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      with 2 roster AIs (alpha, beta), both windows viewing alpha via desktop_test_harness.h.
//   2. Window A submits Turn 1 on alpha -> both windows observe live open stream
//      (is_visible_stream_prefix, open_turn == 1, CursorLook::Pulse).
//   3. While Turn 1 is open, send peer steer beta -> alpha (alpha_peer_steers == 1,
//      Claude command_uuid), then complete Turn 1 (pre-steer boundary result ->
//      command_lifecycle started/completed -> steered reply -> final result) ->
//      BOTH Window A and Window B settle identically (open_turn == 0, CursorLook::Grey,
//      3 entries verbatim, zero duplicates, verify_render_clean()).
//   4. Window B submits Turn 2 -> both windows settle (5 entries verbatim, sends == 2,
//      spawned_specs == 1), and full server + desktop reopen preserves all 5 entries
//      verbatim with zero replay.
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

std::string extract_uuid(std::string_view line) {
    const auto pos = line.find(R"("uuid":")");
    if (pos == std::string_view::npos) return {};
    const auto start = pos + 8;
    const auto end = line.find('"', start);
    if (end == std::string_view::npos) return {};
    return std::string(line.substr(start, end - start));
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

void verify_steered_turn1(const window::SessionTranscript* tx,
                          const std::string& p1,
                          const std::string& r1,
                          const std::string& steer_reply,
                          const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    check(entries.size() == 3u, label);
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1, label);
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == r1, label);
    check(entries[2].kind == window::TranscriptEntryKind::Ai && entries[2].closed && entries[2].text == steer_reply, label);
}

void verify_all_five_entries(const window::SessionTranscript* tx,
                             const std::string& p1,
                             const std::string& r1,
                             const std::string& steer_reply,
                             const std::string& p2,
                             const std::string& r2,
                             const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    check(entries.size() == 5u, label);
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1, label);
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == r1, label);
    check(entries[2].kind == window::TranscriptEntryKind::Ai && entries[2].closed && entries[2].text == steer_reply, label);
    check(entries[3].kind == window::TranscriptEntryKind::Person && entries[3].text == p2, label);
    check(entries[4].kind == window::TranscriptEntryKind::Ai && entries[4].closed && entries[4].text == r2, label);
}

void run_two_windows_steer_sync_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-steer");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A before mid-turn beta -> alpha peer steer.";
    const std::string r1_part = "Turn 1 pre-steer stream ";
    const std::string r1_tail = "boundary reached.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string peer_subject = "two-window-steer-sync";
    const std::string peer_body = "mid-turn-peer-steer-from-beta-to-alpha";
    const std::string steer_part = "Steered reply to beta: ";
    const std::string steer_tail = "acknowledged across both windows.";
    const std::string steer_full = steer_part + steer_tail;

    const std::string p2 = "Turn 2 from Window B after steered Turn 1 settled.";
    const std::string r2_part = "Turn 2 follow-up ";
    const std::string r2_tail = "synced cleanly to Window A and Window B.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    unsigned alpha_peer_steers = 0;
    unsigned beta_sends = 0;
    std::string peer_steer_uuid;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sw-t1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(peer_body) != std::string_view::npos) {
            ++alpha_peer_steers;
            peer_steer_uuid = extract_uuid(line);
            return {};
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sw-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b820";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;

    // --- Phase 1: Turn 1 (Window A) + mid-turn peer steer (beta -> alpha) + Turn 2 (Window B) ---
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
        const auto beta_a = win_a.tab("beta");
        alpha_sid = alpha_a.session_id;
        beta_sid = beta_a.session_id;
        const std::string alpha_sid_str = std::to_string(alpha_sid);
        check(alpha_sid != 0u && beta_sid != 0u && alpha_sid != beta_sid &&
                  alpha_b.session_id == alpha_sid,
              "both windows share alpha session_id distinct from beta");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 1. Window A submits Turn 1 on alpha -> both windows observe live open stream (open_turn == 1, Pulse).
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 1u && drv && drv->open_turn == 1 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 open stream with open_turn == 1 and CursorLook::Pulse");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 2. While Turn 1 is open, send peer steer beta -> alpha (alpha_peer_steers == 1, Claude command_uuid).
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
        check(!peer_steer_uuid.empty(), "peer steer carried Claude command_uuid");
        check(beta_sends == 0u && host.spawned_specs().size() == 1u,
              "peer steer did not spawn beta driver");

        const auto* pending = server.drivers().session(alpha_sid_str);
        check(pending && pending->in_flight_steers.size() == 1u && pending->delivered_steers.empty(),
              "one peer steer awaits acknowledgment with both windows attached");
        const auto steer_id = pending->in_flight_steers.front();

        // 3. Complete Turn 1: pre-steer boundary -> command_lifecycle started -> steered reply -> completed + result.
        test::enqueue_completion(host, "alpha", r1_tail, r1_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 1 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Pulse &&
                   ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 2u &&
                   nexus::app::test::spoken(*ta)[1].text == r1_full &&
                   tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 2u &&
                   nexus::app::test::spoken(*tb)[1].text == r1_full;
        }), "pre-steer boundary kept Turn 1 open (Pulse) on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sw-steer"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(steer_part));
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), steer_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), steer_part);
        }), "both windows observed steered reply streaming prefix");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer_steer_uuid + R"("})");
        test::enqueue_completion(host, "alpha", steer_tail, steer_full);
        check(pump_until([&]() {
            (void)server.tick_bus();
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 3u &&
                   tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 3u;
        }), "both windows settled steered Turn 1 identically (3 entries, open_turn == 0, Grey)");

        const auto* settled = server.drivers().session(alpha_sid_str);
        check(settled && settled->in_flight_steers.empty() &&
                  settled->delivered_steers == std::vector<std::uint64_t>{steer_id},
              "both lifecycle events confirmed the original steer exactly once");
        verify_steered_turn1(win_a.transcript(alpha_sid), p1, r1_full, steer_full,
                             "Window A steered Turn 1 matches 3 entries verbatim");
        verify_steered_turn1(win_b.transcript(alpha_sid), p1, r1_full, steer_full,
                             "Window B steered Turn 1 matches 3 entries verbatim");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 4. Window B submits Turn 2 -> both windows observe stream & settle (5 entries, sends == 2).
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

        verify_all_five_entries(win_a.transcript(alpha_sid), p1, r1_full, steer_full, p2, r2_full,
                                "Window A final transcript matches all 5 entries verbatim");
        verify_all_five_entries(win_b.transcript(alpha_sid), p1, r1_full, steer_full, p2, r2_full,
                                "Window B final transcript matches all 5 entries verbatim");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && alpha_peer_steers == 1u && beta_sends == 0u &&
                  host.spawned_specs().size() == 1u,
              "exact sends == 2, alpha_peer_steers == 1, spawned_specs == 1");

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

        verify_all_five_entries(reopened.transcript(alpha_sid), p1, r1_full, steer_full, p2, r2_full,
                                "reopened desktop transcript preserves all 5 entries verbatim");
        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                  nexus::app::test::spoken(durable->transcript).size() == 5u,
              "reopened driver store preserved all 5 transcript items");
        reopened.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts, steer, or respawn driver");
        check(sends == 2u && alpha_peer_steers == 1u && host.spawned_specs().size() == 1u,
              "exact sends == 2, alpha_peer_steers == 1, spawned_specs == 1 across steer + Turn 2 + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_steer_sync_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_steer_sync_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_steer_sync_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
