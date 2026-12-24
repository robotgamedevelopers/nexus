// Standalone behavioral acceptance test: Mock Desktop Two-Window Failover
// (Window A disconnects mid-stream while Window B completes Turn 1 + Turn 2
// -> Window A reconnects & submits Turn 3 + Reopen).
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a and window-b)
//      both viewing alpha via desktop_test_harness.h.
//   2. Window A submits Turn 1 on alpha (sends == 1), then disconnects mid-stream
//      (stop_sync_channel() + teardown) while server.pump_sync() continues running (zero UAF).
//   3. While Window A is offline, Window B observes Turn 1 settle (2 entries) AND submits &
//      settles Turn 2 on alpha (4 entries, sends == 2).
//   4. Window A reconnects -> catches up cleanly to all 4 entries with zero duplicates and
//      zero replay, submits & settles Turn 3 (6 entries, sends == 3) seen by both windows,
//      and full server + desktop reopen preserves all 6 entries verbatim (sends == 3, spawned_specs == 1).
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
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

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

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

void run_two_windows_failover_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-failover");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 submitted by Window A before disconnect.";
    const std::string r1_part = "Turn 1 streaming ";
    const std::string r1_tail = "completed after Window A disconnected.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Turn 2 submitted by Window B while Window A is offline.";
    const std::string r2_part = "Turn 2 response ";
    const std::string r2_tail = "handled via Window B failover.";
    const std::string r2_full = r2_part + r2_tail;

    const std::string p3 = "Turn 3 submitted by Window A after reconnect.";
    const std::string r3_part = "Turn 3 response ";
    const std::string r3_tail = "replicated to both windows.";
    const std::string r3_full = r3_part + r3_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-2"}}})",
                test::make_text_delta(r2_part),
            };
        }
        if (line.find(p3) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-3"}}})",
                test::make_text_delta(r3_part),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f7";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phase 1: Two windows on alpha -> Window A disconnects mid-stream -> Window B failover -> Window A reconnects ---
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
        auto link_a = std::make_unique<sync::MemoryChannelPair>();
        check(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        auto win_a = std::make_unique<WindowPeer>(cfg_a);
        win_a->open(link_a->window_side());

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
                if (win_a) win_a->render_frame();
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
        check(win_a->ready() && win_b.ready(), "both windows became ready");

        const auto alpha_a = win_a->tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        alpha_sid = alpha_a.session_id;
        check(alpha_sid != 0u && alpha_b.session_id == alpha_sid,
              "both windows see the same alpha session_id");

        win_a->select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        // 1. Window A submits Turn 1 and observes open stream on both windows
        win_a->type_and_enter(alpha_a, p1);
        check(pump_until([&]() { return sends == 1u; }), "Turn 1 prompt reached mock driver");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once");
        check(pump_until([&]() {
            const auto* ta = win_a->transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 open stream");

        // 2. Window A disconnects mid-stream (zero UAF while server.pump_sync() continues!)
        server.stop_sync_channel();
        win_a.reset();
        link_a.reset();
        pump_all(4);

        // 3. While Window A is offline, Window B observes Turn 1 settle AND submits/settles Turn 2
        test::enqueue_completion(host, "alpha", r1_tail, r1_full);
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(alpha_sid);
            return tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "Window B observed Turn 1 settle while Window A was offline");
        verify_turns(win_b.transcript(alpha_sid), {p1}, {r1_full});

        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() { return sends == 2u; }), "Window B Turn 2 reached mock driver");
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(alpha_sid);
            return tb && test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "Window B observed Turn 2 open stream");
        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(alpha_sid);
            return tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4u;
        }), "Window B settled Turn 2 (4 total entries)");
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        win_b.verify_render_clean();

        // 4. Window A reconnects -> catches up cleanly to all 4 entries with 0 duplicates & 0 replay
        link_a = std::make_unique<sync::MemoryChannelPair>();
        check(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
              "restart Window A sync channel on reconnect");
        win_a = std::make_unique<WindowPeer>(cfg_a);
        win_a->open(link_a->window_side());
        pump_all();
        check(win_a->ready(), "reconnected Window A became ready");

        const auto alpha_a_re = win_a->tab("alpha");
        check(alpha_a_re.session_id == alpha_sid, "reconnected Window A keeps alpha session_id");
        win_a->select(alpha_a_re, pump_all);
        verify_turns(win_a->transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        win_a->verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "Window A reconnect caused zero prompt replay and zero respawn");

        // Window A submits Turn 3 -> both windows observe stream & settle (6 entries)
        win_a->type_and_enter(alpha_a_re, p3);
        check(pump_until([&]() { return sends == 3u; }), "Turn 3 from reconnected Window A reached mock driver");
        check(pump_until([&]() {
            const auto* ta = win_a->transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r3_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r3_part);
        }), "both windows observed Turn 3 open stream");

        test::enqueue_completion(host, "alpha", r3_tail, r3_full);
        check(pump_until([&]() {
            const auto* ta = win_a->transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   ta->streaming_text().empty() && tb->streaming_text().empty() &&
                   ta->committed_entries().size() == 6u && tb->committed_entries().size() == 6u;
        }), "both windows settled Turn 3 (6 total entries)");

        verify_turns(win_a->transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        server.stop_sync_channel();
    }

    // --- Phase 2: Full server + desktop reopen on same state_dir ---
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
        check(alpha.session_id == alpha_sid, "reopened alpha preserves session_id");
        reopened.select(alpha);

        verify_turns(reopened.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        const auto frame = reopened.shell().render_active_frame(1u, reopened.window().window_sync());
        check(!frame.arena_overflow && frame.cmd_count > 0u, "reopened alpha renders cleanly");

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 3u && host.spawned_specs().size() == 1u,
              "exact 3 sends and 1 driver spawn across full failover session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_failover_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_failover_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_failover_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
