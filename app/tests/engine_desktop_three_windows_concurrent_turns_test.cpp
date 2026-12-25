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

constexpr char kAlphaPrompt[] = "Alpha concurrent turn from window-a.";
constexpr char kAlphaPartial[] = "ALPHA_PARTIAL_STREAM ";
constexpr char kAlphaTail[] = "alpha_tail_settled.";
constexpr char kAlphaFull[] = "ALPHA_PARTIAL_STREAM alpha_tail_settled.";

constexpr char kBetaPrompt[] = "Beta concurrent turn from window-b.";
constexpr char kBetaPartial[] = "BETA_PARTIAL_STREAM ";
constexpr char kBetaTail[] = "beta_tail_settled.";
constexpr char kBetaFull[] = "BETA_PARTIAL_STREAM beta_tail_settled.";

constexpr char kGammaPrompt[] = "Gamma concurrent turn from window-c.";
constexpr char kGammaPartial[] = "GAMMA_PARTIAL_STREAM ";
constexpr char kGammaTail[] = "gamma_tail_settled.";
constexpr char kGammaFull[] = "GAMMA_PARTIAL_STREAM gamma_tail_settled.";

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

    const std::string& draft_text(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid).text;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_settled_turn(WindowPeer& peer,
                          std::uint64_t sid,
                          std::string_view expected_prompt,
                          std::string_view expected_reply,
                          const char* context,
                          bool require_grey_cursor = true) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 2 &&
                      entries[0].kind == window::TranscriptEntryKind::Person &&
                      entries[0].text == expected_prompt &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == expected_reply,
                  context);
    if (require_grey_cursor) {
        test::require(peer.cursor_look(sid) == sync::CursorLook::Grey, context);
    } else {
        test::require(peer.cursor_look(sid) != sync::CursorLook::Pulse, context);
    }
}

void test_desktop_three_windows_concurrent_turns(const char* repo_root) {
    test::Scratch state("nexus-three-windows-concurrent-turns");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[
            {"name":"alpha","accounts":["fixture"],"admin":true},
            {"name":"beta","accounts":["fixture"],"admin":true},
            {"name":"gamma","accounts":["fixture"],"admin":true}
        ]})");

    unsigned sends_alpha = 0;
    unsigned sends_beta = 0;
    unsigned sends_gamma = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt) != std::string_view::npos) {
            ++sends_alpha;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"3w-a1"}}})",
                test::make_text_delta(kAlphaPartial),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++sends_beta;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"3w-b1"}}})",
                test::make_text_delta(kBetaPartial),
            };
        }
        if (seat == "gamma" && line.find(kGammaPrompt) != std::string_view::npos) {
            ++sends_gamma;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"3w-g1"}}})",
                test::make_text_delta(kGammaPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8aa";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    engine::EngineConfig cfg_c = server_cfg;
    cfg_c.sync_client_id = "window-c";
    cfg_c.roster_selection_path = (state.path / "selection-c.bin").string();

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;

    // Phases 1-3: 3 simultaneous windows + 3 concurrent streaming turns + out-of-order completion + full rotation.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        sync::MemoryChannelPair link_c;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        sync::ServerSync sync_c(server.store(), link_c.server_side(), make_server_options());
        sync_c.set_active_connection(3);
        sync_c.set_command_handler(make_submit_handler());
        test::require(sync_c.start().is_ok(), "start ServerSync for window-c");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        WindowPeer win_c(cfg_c);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());
        win_c.open(link_c.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick ServerSync window-b");
                test::require(sync_c.tick().is_ok(), "tick ServerSync window-c");
                win_a.render_frame();
                win_b.render_frame();
                win_c.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready() || !win_c.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready() && win_c.ready(),
                      "Phase 1: all 3 desktop windows synchronized");

        // Phase 1: window-a -> alpha, window-b -> beta, window-c -> gamma.
        const auto tab_a_alpha = win_a.tab("alpha");
        const auto tab_b_beta = win_b.tab("beta");
        const auto tab_c_gamma = win_c.tab("gamma");
        alpha_id = tab_a_alpha.session_id;
        beta_id = tab_b_beta.session_id;
        gamma_id = tab_c_gamma.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
                          alpha_id != beta_id && beta_id != gamma_id && alpha_id != gamma_id,
                      "Phase 1: 3 distinct non-zero AI session IDs provisioned");
        test::require(win_b.tab("alpha").session_id == alpha_id &&
                          win_c.tab("alpha").session_id == alpha_id &&
                          win_a.tab("beta").session_id == beta_id &&
                          win_c.tab("beta").session_id == beta_id &&
                          win_a.tab("gamma").session_id == gamma_id &&
                          win_b.tab("gamma").session_id == gamma_id,
                      "Phase 1: all 3 windows agree on all 3 AI session IDs");

        win_a.select(tab_a_alpha, [&] { pump_all(); });
        win_b.select(tab_b_beta, [&] { pump_all(); });
        win_c.select(tab_c_gamma, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        win_c.verify_render_clean();

        // Phase 2: Submit Turn 1 concurrently from all 3 windows.
        win_a.type_and_submit(tab_a_alpha, kAlphaPrompt, [&] { pump_all(4); });
        win_b.type_and_submit(tab_b_beta, kBetaPrompt, [&] { pump_all(4); });
        win_c.type_and_submit(tab_c_gamma, kGammaPrompt, [&] { pump_all(4); });

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(beta_id);
            const auto* vc = win_c.transcript(gamma_id);
            if (va && vb && vc &&
                test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial) &&
                test::is_visible_stream_prefix(vc->streaming_text(), kGammaPartial)) {
                break;
            }
        }
        test::require(sends_alpha == 1 && sends_beta == 1 && sends_gamma == 1 &&
                          host.spawned_specs().size() == 3,
                      "Phase 2: all 3 drivers spawned and received their prompts");
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(beta_id);
            const auto* vc = win_c.transcript(gamma_id);
            test::require(va && vb && vc &&
                              test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial) &&
                              test::is_visible_stream_prefix(vc->streaming_text(), kGammaPartial),
                          "Phase 2: all 3 turns streaming concurrently");
            test::require(va->streaming_text().find("BETA_") == std::string::npos &&
                              va->streaming_text().find("GAMMA_") == std::string::npos &&
                              vb->streaming_text().find("ALPHA_") == std::string::npos &&
                              vb->streaming_text().find("GAMMA_") == std::string::npos &&
                              vc->streaming_text().find("ALPHA_") == std::string::npos &&
                              vc->streaming_text().find("BETA_") == std::string::npos,
                          "Phase 2: zero cross-session streaming bleed");
        }
        test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                          win_b.cursor_look(beta_id) == sync::CursorLook::Pulse &&
                          win_c.cursor_look(gamma_id) == sync::CursorLook::Pulse,
                      "Phase 2: all 3 active sessions show CursorLook::Pulse");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        win_c.verify_render_clean();

        // Phase 3: Complete out-of-order: beta -> gamma -> alpha.
        test::enqueue_completion(host, "beta", kBetaTail, kBetaFull);
        pump_all();
        require_settled_turn(win_b, beta_id, kBetaPrompt, kBetaFull,
                             "Phase 3a: beta settled first on window-b");
        test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                          win_c.cursor_look(gamma_id) == sync::CursorLook::Pulse,
                      "Phase 3a: alpha and gamma remain streaming after beta completes");

        test::enqueue_completion(host, "gamma", kGammaTail, kGammaFull);
        pump_all();
        require_settled_turn(win_c, gamma_id, kGammaPrompt, kGammaFull,
                             "Phase 3b: gamma settled second on window-c");
        test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse,
                      "Phase 3b: alpha remains streaming after gamma completes");

        test::enqueue_completion(host, "alpha", kAlphaTail, kAlphaFull);
        pump_all();
        require_settled_turn(win_a, alpha_id, kAlphaPrompt, kAlphaFull,
                             "Phase 3c: alpha settled third on window-a");
        test::require(count_pending_outbox_rows(server.store()) == 0,
                      "Phase 3c: prompt outbox fully drained");

        // Rotate all 3 windows across all 3 AI tabs and verify identical transcripts on all 9 (window, ai) pairs.
        WindowPeer* windows[3] = {&win_a, &win_b, &win_c};
        for (WindowPeer* w : windows) {
            w->select(w->tab("alpha"), [&] { pump_all(4); });
            require_settled_turn(*w, alpha_id, kAlphaPrompt, kAlphaFull,
                                 "Phase 3 rotation: alpha verbatim");
            w->verify_render_clean();

            w->select(w->tab("beta"), [&] { pump_all(4); });
            require_settled_turn(*w, beta_id, kBetaPrompt, kBetaFull,
                                 "Phase 3 rotation: beta verbatim");
            w->verify_render_clean();

            w->select(w->tab("gamma"), [&] { pump_all(4); });
            require_settled_turn(*w, gamma_id, kGammaPrompt, kGammaFull,
                                 "Phase 3 rotation: gamma verbatim");
            w->verify_render_clean();
        }

        sync_c.stop();
        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + 3-window reopen preserves all 3 AIs' transcripts verbatim across all 3 windows.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4: reopen UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        sync::MemoryChannelPair link_c;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(4);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4: restart ServerSync for window-b");

        sync::ServerSync sync_c(server.store(), link_c.server_side(), make_server_options());
        sync_c.set_active_connection(5);
        sync_c.set_command_handler(make_submit_handler());
        test::require(sync_c.start().is_ok(), "Phase 4: restart ServerSync for window-c");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        WindowPeer win_c(cfg_c);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());
        win_c.open(link_c.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4: tick ServerSync window-b");
                test::require(sync_c.tick().is_ok(), "Phase 4: tick ServerSync window-c");
                win_a.render_frame();
                win_b.render_frame();
                win_c.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready() || !win_c.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready() && win_c.ready(),
                      "Phase 4: all 3 reopened windows synchronized");

        WindowPeer* windows[3] = {&win_a, &win_b, &win_c};
        for (WindowPeer* w : windows) {
            test::require(w->tab("alpha").session_id == alpha_id &&
                              w->tab("beta").session_id == beta_id &&
                              w->tab("gamma").session_id == gamma_id,
                          "Phase 4: reopened window resolved identical session IDs");

            w->select(w->tab("alpha"), [&] { pump_all(4); });
            require_settled_turn(*w, alpha_id, kAlphaPrompt, kAlphaFull,
                                 "Phase 4 reopen: alpha verbatim", false);
            w->verify_render_clean();

            w->select(w->tab("beta"), [&] { pump_all(4); });
            require_settled_turn(*w, beta_id, kBetaPrompt, kBetaFull,
                                 "Phase 4 reopen: beta verbatim", false);
            w->verify_render_clean();

            w->select(w->tab("gamma"), [&] { pump_all(4); });
            require_settled_turn(*w, gamma_id, kGammaPrompt, kGammaFull,
                                 "Phase 4 reopen: gamma verbatim", false);
            w->verify_render_clean();
        }

        test::require(sends_alpha == 1 && sends_beta == 1 && sends_gamma == 1 &&
                          host.spawned_specs().size() == 3,
                      "Phase 4 reopen: zero duplicate driver spawns or prompt replay");

        sync_c.stop();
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
        test_desktop_three_windows_concurrent_turns(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_three_windows_concurrent_turns_test\n";
    return 0;
}
