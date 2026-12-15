// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Rapidly Cycling 3 Concurrent Streaming Tabs (alpha, beta, gamma) in Opposite
// Directions + Draft Isolation + Full Both-Window Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      with 3 roster AIs (alpha, beta, gamma) via desktop_test_harness.h. Verify clean
//      baseline renders (verify_render_clean() on both).
//   2. Submit concurrent Turn 1 on alpha, beta, and gamma -> all 3 drivers spawn
//      (spawned_specs == 3) and stream concurrently (is_visible_stream_prefix).
//   3. While all 3 turns are actively streaming, rapidly cycle Window A forward
//      (alpha -> beta -> gamma -> alpha, multiple rounds) and Window B in reverse
//      (gamma -> beta -> alpha -> gamma, multiple rounds), rendering on each switch ->
//      zero crash, zero arena overflow, zero cross-tab transcript/draft bleed, and
//      independent tab focus preserved on both windows (verify_render_clean() on both).
//   4. Settle all 3 turns (CursorLook::Grey, 0 pending outbox rows) -> verify both
//      Window A and Window B see exact identical transcripts verbatim for alpha, beta,
//      and gamma (verify_render_clean() on both); full server + both-window reopen
//      preserves all 3 transcripts verbatim on BOTH windows with zero driver spawns/replay.
#include "desktop_test_harness.h"

#include <array>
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
        check(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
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

    void select_quick(const window::TabState& t) {
        check(window_.shell().select_tab(t.tab_id, 0).is_ok(), "rapid select AI tab on window peer");
        render_frame();
        check(window_.shell().focused_composer_session() == t.session_id,
              "rapid selected AI tab composer owns focus on window peer");
    }

    void type_only(const window::TabState& t, std::string_view text_str) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(text_str);
        window_.route_input(text);
        check(window_.shell().draft_for_session(t.session_id).text == text_str,
              "typed unsent draft reached window peer draft");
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

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

    std::uint64_t focused_session() const {
        return window_.shell().focused_composer_session();
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void verify_single_turn(const window::SessionTranscript* tx,
                        std::string_view prompt,
                        std::string_view answer,
                        const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    check(entries.size() == 2u &&
              entries[0].kind == window::TranscriptEntryKind::Person &&
              entries[0].text == prompt &&
              entries[1].kind == window::TranscriptEntryKind::Ai &&
              entries[1].closed && entries[1].text == answer,
          label);
}

void run_two_windows_rapid_tab_cycle_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-rtab");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[)"
        R"({"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"],"admin":true},)"
        R"({"name":"gamma","accounts":["fixture"],"admin":true}]})");

    const std::string p_alpha = "Alpha Turn 1 concurrent stream prompt.";
    const std::string r_alpha_part = "ALPHA_STREAM_TOKEN partial ";
    const std::string r_alpha_tail = "alpha settled.";
    const std::string r_alpha_full = r_alpha_part + r_alpha_tail;

    const std::string p_beta = "Beta Turn 1 concurrent stream prompt.";
    const std::string r_beta_part = "BETA_STREAM_TOKEN partial ";
    const std::string r_beta_tail = "beta settled.";
    const std::string r_beta_full = r_beta_part + r_beta_tail;

    const std::string p_gamma = "Gamma Turn 1 concurrent stream prompt.";
    const std::string r_gamma_part = "GAMMA_STREAM_TOKEN partial ";
    const std::string r_gamma_tail = "gamma settled.";
    const std::string r_gamma_full = r_gamma_part + r_gamma_tail;

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    unsigned gamma_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(p_alpha) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-a1"}}})",
                test::make_text_delta(r_alpha_part),
            };
        }
        if (seat == "beta" && line.find(p_beta) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-b1"}}})",
                test::make_text_delta(r_beta_part),
            };
        }
        if (seat == "gamma" && line.find(p_gamma) != std::string_view::npos) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-g1"}}})",
                test::make_text_delta(r_gamma_part),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b826";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::uint64_t gamma_sid = 0;

    // --- Phases 1-4a: 3 concurrent streams -> opposite-direction rapid tab cycling -> settle ---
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
        const auto beta_a = win_a.tab("beta");
        const auto gamma_a = win_a.tab("gamma");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        const auto gamma_b = win_b.tab("gamma");

        alpha_sid = alpha_a.session_id;
        beta_sid = beta_a.session_id;
        gamma_sid = gamma_a.session_id;
        check(alpha_sid != 0u && beta_sid != 0u && gamma_sid != 0u &&
                  alpha_sid != beta_sid && beta_sid != gamma_sid && alpha_sid != gamma_sid &&
                  alpha_b.session_id == alpha_sid && beta_b.session_id == beta_sid &&
                  gamma_b.session_id == gamma_sid,
              "both windows share 3 distinct AI session_ids (alpha, beta, gamma)");

        // Phase 1: Clean baseline renders on both windows.
        win_a.select(alpha_a, pump_all);
        win_b.select(gamma_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Submit concurrent Turn 1 on alpha, beta, and gamma -> all 3 spawn & stream concurrently.
        win_a.select(alpha_a, pump_all);
        win_a.type_and_enter(alpha_a, p_alpha);

        win_b.select(beta_b, pump_all);
        win_b.type_and_enter(beta_b, p_beta);

        win_a.select(gamma_a, pump_all);
        win_a.type_and_enter(gamma_a, p_gamma);

        check(pump_until([&]() {
            const auto* a_a = win_a.transcript(alpha_sid);
            const auto* a_b = win_b.transcript(alpha_sid);
            const auto* b_a = win_a.transcript(beta_sid);
            const auto* b_b = win_b.transcript(beta_sid);
            const auto* g_a = win_a.transcript(gamma_sid);
            const auto* g_b = win_b.transcript(gamma_sid);
            return alpha_sends == 1u && beta_sends == 1u && gamma_sends == 1u &&
                   host.spawned_specs().size() == 3u &&
                   a_a && a_b &&
                   test::is_visible_stream_prefix(a_a->streaming_text(), r_alpha_part) &&
                   test::is_visible_stream_prefix(a_b->streaming_text(), r_alpha_part) &&
                   b_a && b_b &&
                   test::is_visible_stream_prefix(b_a->streaming_text(), r_beta_part) &&
                   test::is_visible_stream_prefix(b_b->streaming_text(), r_beta_part) &&
                   g_a && g_b &&
                   test::is_visible_stream_prefix(g_a->streaming_text(), r_gamma_part) &&
                   test::is_visible_stream_prefix(g_b->streaming_text(), r_gamma_part);
        }), "all 3 drivers spawned and streamed concurrently to both windows");

        // Place distinct unsent drafts on each tab of each window to verify zero cross-tab/cross-window bleed.
        const std::string da_alpha = "win-a-unsent-alpha";
        const std::string da_beta = "win-a-unsent-beta";
        const std::string da_gamma = "win-a-unsent-gamma";
        const std::string db_alpha = "win-b-unsent-alpha";
        const std::string db_beta = "win-b-unsent-beta";
        const std::string db_gamma = "win-b-unsent-gamma";

        win_a.select_quick(alpha_a);
        win_a.type_only(alpha_a, da_alpha);
        win_a.select_quick(beta_a);
        win_a.type_only(beta_a, da_beta);
        win_a.select_quick(gamma_a);
        win_a.type_only(gamma_a, da_gamma);

        win_b.select_quick(alpha_b);
        win_b.type_only(alpha_b, db_alpha);
        win_b.select_quick(beta_b);
        win_b.type_only(beta_b, db_beta);
        win_b.select_quick(gamma_b);
        win_b.type_only(gamma_b, db_gamma);

        // Phase 3: Rapidly cycle Window A forward (alpha -> beta -> gamma -> alpha) and Window B
        // in reverse (gamma -> beta -> alpha -> gamma) for 4 rounds while all 3 streams are live!
        const std::array<window::TabState, 4> seq_a = {alpha_a, beta_a, gamma_a, alpha_a};
        const std::array<window::TabState, 4> seq_b = {gamma_b, beta_b, alpha_b, gamma_b};

        for (unsigned round = 0; round < 4; ++round) {
            for (std::size_t step = 0; step < 4; ++step) {
                win_a.select_quick(seq_a[step]);
                win_b.select_quick(seq_b[step]);
                pump_all(1);
                check(win_a.focused_session() == seq_a[step].session_id &&
                          win_b.focused_session() == seq_b[step].session_id,
                      "independent tab focus preserved on both windows during rapid cycle");
                win_a.verify_render_clean();
                win_b.verify_render_clean();
            }
        }

        // Verify zero cross-tab transcript or draft bleed after rapid cycling.
        check(win_a.draft(alpha_sid).text == da_alpha &&
                  win_a.draft(beta_sid).text == da_beta &&
                  win_a.draft(gamma_sid).text == da_gamma &&
                  win_b.draft(alpha_sid).text == db_alpha &&
                  win_b.draft(beta_sid).text == db_beta &&
                  win_b.draft(gamma_sid).text == db_gamma,
              "zero cross-tab or cross-window draft bleed after rapid tab cycling");
        check(win_a.transcript(alpha_sid)->streaming_text().find("BETA_") == std::string::npos &&
                  win_a.transcript(alpha_sid)->streaming_text().find("GAMMA_") == std::string::npos &&
                  win_b.transcript(beta_sid)->streaming_text().find("ALPHA_") == std::string::npos &&
                  win_b.transcript(gamma_sid)->streaming_text().find("ALPHA_") == std::string::npos,
              "zero cross-tab transcript bleed during concurrent streaming");

        // Phase 4: Settle all 3 turns -> both windows see identical transcripts verbatim for alpha, beta, gamma.
        test::enqueue_completion(host, "alpha", r_alpha_tail, r_alpha_full);
        test::enqueue_completion(host, "beta", r_beta_tail, r_beta_full);
        test::enqueue_completion(host, "gamma", r_gamma_tail, r_gamma_full);

        check(pump_until([&]() {
            const auto* da = server.drivers().session(std::to_string(alpha_sid));
            const auto* db = server.drivers().session(std::to_string(beta_sid));
            const auto* dg = server.drivers().session(std::to_string(gamma_sid));
            return da && db && dg &&
                   da->open_turn == 0 && db->open_turn == 0 && dg->open_turn == 0 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_a.cursor_look(beta_sid) == sync::CursorLook::Grey &&
                   win_a.cursor_look(gamma_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(beta_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(gamma_sid) == sync::CursorLook::Grey &&
                   win_a.transcript(alpha_sid)->streaming_text().empty() &&
                   win_a.transcript(beta_sid)->streaming_text().empty() &&
                   win_a.transcript(gamma_sid)->streaming_text().empty() &&
                   win_b.transcript(alpha_sid)->streaming_text().empty() &&
                   win_b.transcript(beta_sid)->streaming_text().empty() &&
                   win_b.transcript(gamma_sid)->streaming_text().empty() &&
                   win_a.transcript(alpha_sid)->committed_entries().size() == 2u &&
                   win_a.transcript(beta_sid)->committed_entries().size() == 2u &&
                   win_a.transcript(gamma_sid)->committed_entries().size() == 2u &&
                   win_b.transcript(alpha_sid)->committed_entries().size() == 2u &&
                   win_b.transcript(beta_sid)->committed_entries().size() == 2u &&
                   win_b.transcript(gamma_sid)->committed_entries().size() == 2u;
        }), "all 3 concurrent turns settled cleanly to CursorLook::Grey on both windows");

        verify_single_turn(win_a.transcript(alpha_sid), p_alpha, r_alpha_full, "Window A alpha verbatim");
        verify_single_turn(win_a.transcript(beta_sid), p_beta, r_beta_full, "Window A beta verbatim");
        verify_single_turn(win_a.transcript(gamma_sid), p_gamma, r_gamma_full, "Window A gamma verbatim");
        verify_single_turn(win_b.transcript(alpha_sid), p_alpha, r_alpha_full, "Window B alpha verbatim");
        verify_single_turn(win_b.transcript(beta_sid), p_beta, r_beta_full, "Window B beta verbatim");
        verify_single_turn(win_b.transcript(gamma_sid), p_gamma, r_gamma_full, "Window B gamma verbatim");
        check(outbox_row_count(server.store()) == 0u, "zero pending outbox rows after all 3 turns settled");
        check(alpha_sends == 1u && beta_sends == 1u && gamma_sends == 1u &&
                  host.spawned_specs().size() == 3u,
              "exact 1 send per AI and 3 total driver spawns");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        server.stop_sync_channel();
    }

    // --- Phase 4b: Full server + BOTH-window reopen preserves all 3 transcripts verbatim with zero replay ---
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
        const auto beta_a = win_a.tab("beta");
        const auto gamma_a = win_a.tab("gamma");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        const auto gamma_b = win_b.tab("gamma");
        check(alpha_a.session_id == alpha_sid && beta_a.session_id == beta_sid &&
                  gamma_a.session_id == gamma_sid && alpha_b.session_id == alpha_sid &&
                  beta_b.session_id == beta_sid && gamma_b.session_id == gamma_sid,
              "both reopened windows preserved all 3 AI session_ids");

        win_a.select(alpha_a, pump_all);
        win_b.select(gamma_b, pump_all);

        verify_single_turn(win_a.transcript(alpha_sid), p_alpha, r_alpha_full, "reopened Window A alpha verbatim");
        verify_single_turn(win_a.transcript(beta_sid), p_beta, r_beta_full, "reopened Window A beta verbatim");
        verify_single_turn(win_a.transcript(gamma_sid), p_gamma, r_gamma_full, "reopened Window A gamma verbatim");
        verify_single_turn(win_b.transcript(alpha_sid), p_alpha, r_alpha_full, "reopened Window B alpha verbatim");
        verify_single_turn(win_b.transcript(beta_sid), p_beta, r_beta_full, "reopened Window B beta verbatim");
        verify_single_turn(win_b.transcript(gamma_sid), p_gamma, r_gamma_full, "reopened Window B gamma verbatim");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty() &&
                  outbox_row_count(reopened_server.store()) == 0u,
              "full reopen must not spawn drivers, replay prompts, or leave outbox rows");

        reopened_server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_rapid_tab_cycle_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_rapid_tab_cycle_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_rapid_tab_cycle_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
