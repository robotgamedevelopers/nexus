// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Viewing Different AI Tabs (Window A on alpha, Window B on beta) + Simultaneous
// Turns, Tab Cross-Check & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a via
//      start_sync_channel, window-b via concurrent ServerSync on server.store(), distinct
//      sync_client_id & roster_selection_path); Window A selects alpha, Window B selects beta.
//   2. Window A submits Turn 1 on alpha AND Window B submits Turn 1 on beta simultaneously ->
//      both stream (is_visible_stream_prefix) & settle in parallel with clean render on both
//      windows and zero focus steal or cross-tab bleed.
//   3. Window A switches to beta and Window B switches to alpha -> both windows display exact
//      settled transcripts verbatim (zero duplicates), and full server + desktop reopen preserves
//      both AIs verbatim with zero replay (alpha_sends == 1, beta_sends == 1, spawned_specs == 2).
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

    std::uint64_t focused_session() const {
        return window_.shell().focused_composer_session();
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

void verify_settled_transcript(const window::SessionTranscript* tx,
                               std::string_view expected_prompt,
                               std::string_view expected_reply) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty after settle");
    const auto& entries = tx->committed_entries();
    check(entries.size() == 2u, "exact 2 committed entries (Person + Ai)");
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == expected_prompt,
          "entry 0 matches prompt verbatim");
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
              entries[1].text == expected_reply,
          "entry 1 matches reply verbatim");
}

void run_two_windows_diff_tabs_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-diff");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    const std::string alpha_prompt = "Alpha Turn 1 from Window A.";
    const std::string alpha_partial = "Alpha response ";
    const std::string alpha_tail = "from mock driver A.";
    const std::string alpha_answer = alpha_partial + alpha_tail;

    const std::string beta_prompt = "Beta Turn 1 from Window B.";
    const std::string beta_partial = "Beta response ";
    const std::string beta_tail = "from mock driver B.";
    const std::string beta_answer = beta_partial + beta_tail;

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    std::vector<std::string> alpha_lines;
    std::vector<std::string> beta_lines;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(alpha_prompt) != std::string_view::npos)) {
            alpha_lines.emplace_back(line);
            const unsigned idx = alpha_sends++;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wa-)" +
                std::to_string(idx) + R"("}}})",
                test::make_text_delta(alpha_partial),
            };
        }
        if (seat == "beta" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(beta_prompt) != std::string_view::npos)) {
            beta_lines.emplace_back(line);
            const unsigned idx = beta_sends++;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wb-)" +
                std::to_string(idx) + R"("}}})",
                test::make_text_delta(beta_partial),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f6";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;

    // --- Phase 1: Two simultaneous windows on different AI tabs + simultaneous turns + cross-check ---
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

        // Window B via concurrent ServerSync bound to server.store()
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
        const auto beta_a = win_a.tab("beta");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_sid = alpha_a.session_id;
        beta_sid = beta_a.session_id;
        check(alpha_sid != 0u && beta_sid != 0u && alpha_sid != beta_sid,
              "alpha and beta have distinct non-zero session ids");
        check(alpha_b.session_id == alpha_sid && beta_b.session_id == beta_sid,
              "both windows see identical alpha and beta session ids");

        // Window A selects alpha; Window B selects beta
        win_a.select(alpha_a, pump_all);
        win_b.select(beta_b, pump_all);
        check(win_a.focused_session() == alpha_sid, "Window A focused on alpha");
        check(win_b.focused_session() == beta_sid, "Window B focused on beta");

        // Submit Turn 1 simultaneously from Window A (alpha) and Window B (beta)
        win_a.type_and_enter(alpha_a, alpha_prompt);
        win_b.type_and_enter(beta_b, beta_prompt);
        check(pump_until([&]() { return alpha_sends == 1u && beta_sends == 1u; }),
              "both alpha and beta received their simultaneous Turn 1 prompts");
        check(host.spawned_specs().size() == 2u, "both alpha and beta drivers spawned");
        check(win_a.draft(alpha_sid).text.empty(), "Window A alpha draft cleared");
        check(win_b.draft(beta_sid).text.empty(), "Window B beta draft cleared");
        check(alpha_lines.size() == 1u &&
                  alpha_lines[0].find(alpha_prompt) != std::string::npos &&
                  alpha_lines[0].find(beta_prompt) == std::string::npos,
              "alpha stdin received exact Window A prompt with zero beta bleed");
        check(beta_lines.size() == 1u &&
                  beta_lines[0].find(beta_prompt) != std::string::npos &&
                  beta_lines[0].find(alpha_prompt) == std::string::npos,
              "beta stdin received exact Window B prompt with zero alpha bleed");

        // Both windows stream live in parallel on their own tabs with zero focus steal
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(beta_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), alpha_partial) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), beta_partial);
        }), "both windows streamed live partial replies simultaneously");
        check(win_a.focused_session() == alpha_sid, "Window A kept focus on alpha during streaming");
        check(win_b.focused_session() == beta_sid, "Window B kept focus on beta during streaming");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Settle beta first, then alpha
        test::enqueue_completion(host, "beta", beta_tail, beta_answer);
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(beta_sid);
            return tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "beta settled first on Window B");
        check(win_a.focused_session() == alpha_sid, "beta settle did not steal focus on Window A");

        test::enqueue_completion(host, "alpha", alpha_tail, alpha_answer);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            return ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u;
        }), "alpha settled second on Window A");
        check(win_b.focused_session() == beta_sid, "alpha settle did not steal focus on Window B");

        verify_settled_transcript(win_a.transcript(alpha_sid), alpha_prompt, alpha_answer);
        verify_settled_transcript(win_b.transcript(beta_sid), beta_prompt, beta_answer);

        // Tab cross-check: Window A switches to beta; Window B switches to alpha
        win_a.select(beta_a, pump_all);
        win_b.select(alpha_b, pump_all);
        verify_settled_transcript(win_a.transcript(beta_sid), beta_prompt, beta_answer);
        verify_settled_transcript(win_b.transcript(alpha_sid), alpha_prompt, alpha_answer);
        win_a.verify_render_clean();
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
        const auto beta = reopened.tab("beta");
        check(alpha.session_id == alpha_sid && beta.session_id == beta_sid,
              "reopened roster retained both alpha and beta session identities");

        reopened.select(alpha);
        verify_settled_transcript(reopened.transcript(alpha_sid), alpha_prompt, alpha_answer);
        const auto frame_a = reopened.shell().render_active_frame(1u, reopened.window().window_sync());
        check(!frame_a.arena_overflow && frame_a.cmd_count > 0u, "reopened alpha renders cleanly");

        reopened.select(beta);
        verify_settled_transcript(reopened.transcript(beta_sid), beta_prompt, beta_answer);
        const auto frame_b = reopened.shell().render_active_frame(2u, reopened.window().window_sync());
        check(!frame_b.arena_overflow && frame_b.cmd_count > 0u, "reopened beta renders cleanly");

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn drivers");
        check(alpha_sends == 1u && beta_sends == 1u && host.spawned_specs().size() == 2u,
              "exact 1 send per AI and 2 spawns across two-window session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_diff_tabs_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_diff_tabs_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_diff_tabs_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
