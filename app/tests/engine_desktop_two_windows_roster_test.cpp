// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing Live Roster Add (gamma) & Removal (beta) + Turn on gamma & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      with 2 roster AIs (alpha, beta); Window A selects alpha, Window B selects beta.
//   2. Live-add gamma to the roster -> BOTH Window A and Window B dynamically gain gamma's
//      tab without disturbing either window's active selection.
//   3. Window B switches to gamma and completes Turn 1 on gamma -> Window A switches to
//      gamma and sees the exact settled transcript verbatim.
//   4. Live-remove beta from the roster -> BOTH windows drop beta's tab cleanly, and full
//      server + desktop reopen preserves alpha + gamma (beta absent) verbatim with zero
//      replay (gamma_sends == 1, spawned_specs == 1).
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;
namespace test = nexus::app::test;

int g_checks = 0;

void check(bool ok, const char* message) {
    ++g_checks;
    test::require(ok, message);
}

store::Bytes to_bytes(std::string_view sv) {
    return store::Bytes(sv.begin(), sv.end());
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

    bool has_tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return true;
        }
        return false;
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

void verify_gamma_settled(const window::SessionTranscript* tx,
                          std::string_view expected_prompt,
                          std::string_view expected_reply) {
    check(tx != nullptr, "gamma transcript exists");
    check(tx->streaming_text().empty(), "gamma streaming text empty after settle");
    const auto& entries = tx->committed_entries();
    check(entries.size() == 2u, "gamma has exact 2 committed entries (Person + Ai)");
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == expected_prompt,
          "gamma entry 0 matches prompt verbatim");
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
              entries[1].text == expected_reply,
          "gamma entry 1 matches reply verbatim");
}

void run_two_windows_roster_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-roster");
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    test::write_fixture(config_dir / "accounts.json",
                        R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    test::write_fixture(config_dir / "ais.json",
                        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const auto bin_dir = state.path / "bin";
    fs::create_directories(bin_dir);
    const auto wall_exec_path = bin_dir / "nexus-wall-exec";
    test::write_fixture(wall_exec_path, "#!/bin/sh\nexit 0\n");
    fs::permissions(wall_exec_path, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace);
    const std::string binary = fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true";
    test::write_fixture(config_dir / "driver-launch.json",
                        R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    nexus::app::test::store_claude_fixture_tokens(config_dir);

    const std::string gamma_prompt = "Gamma live-added Turn 1 from Window B.";
    const std::string gamma_partial = "Gamma response ";
    const std::string gamma_tail = "replicated to both windows.";
    const std::string gamma_answer = gamma_partial + gamma_tail;

    unsigned gamma_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "gamma" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(gamma_prompt) != std::string_view::npos)) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"g-1"}}})",
                test::make_text_delta(gamma_partial),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f8";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.wall_exec_bin = wall_exec_path.generic_string();
    server_cfg.local_roster_window = false;
    server_cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::uint64_t gamma_sid = 0;

    // --- Phase 1: Two windows on alpha & beta -> live-add gamma -> Turn 1 -> live-remove beta ---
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
        check(win_a.ready() && win_b.ready(), "both windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_sid = alpha_a.session_id;
        beta_sid = beta_b.session_id;
        check(alpha_sid != 0u && beta_sid != 0u && alpha_sid != beta_sid,
              "alpha and beta have distinct non-zero session ids");
        check(!win_a.has_tab("gamma") && !win_b.has_tab("gamma"),
              "gamma tab absent before live roster add");

        // Window A selects alpha; Window B selects beta
        win_a.select(alpha_a, pump_all);
        win_b.select(beta_b, pump_all);
        check(win_a.focused_session() == alpha_sid, "Window A focused on alpha");
        check(win_b.focused_session() == beta_sid, "Window B focused on beta");

        // 2. Live-add gamma to the running server & roster
        check(server.bus().add_ai("gamma").ok, "add gamma AI to bus");
        check(server.bus().open_session("gamma", gamma_sid).ok, "open bus session for gamma");
        check(gamma_sid != 0u && gamma_sid != alpha_sid && gamma_sid != beta_sid,
              "gamma allocated distinct non-zero session_id");

        const auto* alpha_snap = server.drivers().session(std::to_string(alpha_sid));
        check(alpha_snap != nullptr, "alpha driver session snapshot exists as template");
        drivers::SessionConfig gamma_cfg = alpha_snap->config;
        gamma_cfg.session_id = std::to_string(gamma_sid);
        gamma_cfg.ai_name = "gamma";
        const fs::path gamma_work = state.path / "ais" / "gamma";
        fs::create_directories(gamma_work);
        gamma_cfg.project_dir = gamma_work.string();
        gamma_cfg.account_home = (state.path / "harness" / "claude" / "gamma").string();
        check(server.drivers().create_or_update_session(gamma_cfg).is_ok(),
              "register gamma driver session");
        check(server.cursor_engine().register_session("gamma", gamma_sid, true).is_ok(),
              "register gamma in SessionCursorEngine");

        test::write_fixture(
            state.path / "nexus-config" / "ais.json",
            R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");
        check(server.reload_configured_roster().ok(), "reload configured roster with live-added gamma");

        const std::string gamma_sid_str = std::to_string(gamma_sid);
        check(server.store().transact([&](store::Transaction& tx) {
            auto s2 = tx.put("roster", "primary:gamma", to_bytes(gamma_sid_str));
            if (!s2.is_ok()) return s2;
            return tx.put("roster", "session:" + gamma_sid_str, to_bytes("gamma"));
        }).is_ok(), "publish gamma session bindings into live roster store");

        // BOTH windows dynamically gain gamma WITHOUT disturbing either window's active selection
        check(pump_until([&]() { return win_a.has_tab("gamma") && win_b.has_tab("gamma"); }),
              "both Window A and Window B dynamically gained gamma tab");
        check(win_a.focused_session() == alpha_sid,
              "live-adding gamma preserved Window A focus on alpha");
        check(win_b.focused_session() == beta_sid,
              "live-adding gamma preserved Window B focus on beta");

        const auto gamma_a = win_a.tab("gamma");
        const auto gamma_b = win_b.tab("gamma");
        check(gamma_a.session_id == gamma_sid && gamma_b.session_id == gamma_sid,
              "both windows bound gamma tab to exact gamma session_id");

        // 3. Window B switches to gamma and completes Turn 1 -> Window A switches to gamma and sees it
        win_b.select(gamma_b, pump_all);
        win_b.type_and_enter(gamma_b, gamma_prompt);
        check(pump_until([&]() { return gamma_sends == 1u; }), "gamma Turn 1 reached mock driver");
        check(host.spawned_specs().size() == 1u, "only gamma driver spawned");
        check(win_b.draft(gamma_sid).text.empty(), "Window B gamma draft cleared");
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(gamma_sid);
            return tb && test::is_visible_stream_prefix(tb->streaming_text(), gamma_partial);
        }), "Window B observed gamma open stream");

        test::enqueue_completion(host, "gamma", gamma_tail, gamma_answer);
        check(pump_until([&]() {
            const auto* tb = win_b.transcript(gamma_sid);
            return tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "gamma Turn 1 settled on Window B");
        verify_gamma_settled(win_b.transcript(gamma_sid), gamma_prompt, gamma_answer);
        win_b.verify_render_clean();

        // Window A switches to gamma and verifies exact settled transcript
        win_a.select(gamma_a, pump_all);
        verify_gamma_settled(win_a.transcript(gamma_sid), gamma_prompt, gamma_answer);
        win_a.verify_render_clean();

        // 4. Live-remove beta from the roster -> BOTH windows drop beta cleanly
        check(server.bus().archive_session(beta_sid).ok, "archive beta bus session");
        check(server.bus().remove_ai("beta").ok, "remove beta AI from bus");
        const std::string beta_sid_str = std::to_string(beta_sid);
        check(server.store().transact([&](store::Transaction& tx) {
            auto s1 = tx.erase("roster", "ai:beta");
            if (!s1.is_ok()) return s1;
            auto s2 = tx.erase("roster", "primary:beta");
            if (!s2.is_ok()) return s2;
            return tx.erase("roster", "session:" + beta_sid_str);
        }).is_ok(), "erase beta from live roster store");

        // Update ais.json on disk to match the live roster (alpha + gamma, beta removed) for reopen
        test::write_fixture(
            state.path / "nexus-config" / "ais.json",
            R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");
        check(server.reload_configured_roster().ok(), "reload configured roster after removing beta");

        check(pump_until([&]() { return !win_a.has_tab("beta") && !win_b.has_tab("beta"); }),
              "both Window A and Window B dropped beta tab cleanly");
        check(win_a.has_tab("alpha") && win_a.has_tab("gamma"),
              "Window A retained alpha and gamma tabs");
        check(win_b.has_tab("alpha") && win_b.has_tab("gamma"),
              "Window B retained alpha and gamma tabs");
        verify_gamma_settled(win_a.transcript(gamma_sid), gamma_prompt, gamma_answer);
        verify_gamma_settled(win_b.transcript(gamma_sid), gamma_prompt, gamma_answer);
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
        bool saw_beta = false;
        for (const auto& t : reopened.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == "beta") saw_beta = true;
        }
        check(!saw_beta, "reopened desktop does not show removed beta tab");

        const auto alpha = reopened.tab("alpha");
        const auto gamma = reopened.tab("gamma");
        check(alpha.session_id == alpha_sid && gamma.session_id == gamma_sid,
              "reopened roster retained alpha and gamma session ids");

        reopened.select(gamma);
        verify_gamma_settled(reopened.transcript(gamma_sid), gamma_prompt, gamma_answer);
        const auto frame = reopened.shell().render_active_frame(1u, reopened.window().window_sync());
        check(!frame.arena_overflow && frame.cmd_count > 0u, "reopened gamma renders cleanly");

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(gamma_sends == 1u && host.spawned_specs().size() == 1u,
              "exact 1 send on gamma and 1 spawn across session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_roster_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_roster_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_roster_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
