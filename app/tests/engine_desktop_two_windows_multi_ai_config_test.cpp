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

constexpr char kAlphaPrompt[] = "Alpha Turn 1 under sonnet/high from window-a.";
constexpr char kAlphaPartial[] = "Alpha sonnet reply ";
constexpr char kAlphaTail[] = "settled cleanly.";
constexpr char kAlphaFull[] = "Alpha sonnet reply settled cleanly.";

constexpr char kBetaPrompt[] = "Beta Turn 1 under opus/low from window-b.";
constexpr char kBetaPartial[] = "Beta opus reply ";
constexpr char kBetaTail[] = "completed cleanly.";
constexpr char kBetaFull[] = "Beta opus reply completed cleanly.";

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor || kind == sync::kKindSessionAgents ||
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
        window_.route_input(enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    bool has_settings(std::uint64_t sid, std::string_view model, std::string_view effort) const {
        const auto* row = window_.shell().agents_for_session(sid);
        return row && row->parent_model == model && row->parent_effort == effort;
    }

    bool silent(std::uint64_t sid) const {
        const auto* view = transcript(sid);
        return view && view->streaming_text().empty() && view->committed_entries().empty();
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

void require_config_and_transcript(engine::UnifiedServerEngine& server,
                                   const WindowPeer& peer,
                                   std::uint64_t sid,
                                   std::string_view expected_model,
                                   std::string_view expected_effort,
                                   std::string_view expected_prompt,
                                   std::string_view expected_reply,
                                   const char* context) {
    const auto* drv = server.drivers().session(std::to_string(sid));
    test::require(drv != nullptr && drv->config.model == expected_model &&
                      drv->config.effort == expected_effort,
                  context);
    test::require(peer.has_settings(sid, expected_model, expected_effort), context);
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 2u &&
                      entries[0].kind == window::TranscriptEntryKind::Person &&
                      entries[0].text == expected_prompt &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == expected_reply,
                  context);
}

void test_desktop_two_windows_multi_ai_config(const char* repo_root) {
    test::Scratch state("nexus-two-windows-multi-ai-config");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[
            {"name":"alpha","accounts":["fixture"],"admin":true},
            {"name":"beta","accounts":["fixture"],"admin":true}
        ]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmac-a1"}}})",
                test::make_text_delta(kAlphaPartial),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmac-b1"}}})",
                test::make_text_delta(kBetaPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b944";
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
    std::uint64_t beta_id = 0;

    // Phases 1-3: Independent model/effort updates & turns on alpha (window-a) and beta (window-b).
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

        // Phase 1: window-a views alpha, window-b views beta.
        const auto alpha_a = win_a.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_b.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                      "Phase 1: distinct alpha and beta session IDs provisioned");
        test::require(win_b.tab("alpha").session_id == alpha_id &&
                          win_a.tab("beta").session_id == beta_id,
                      "Phase 1: both windows agree on alpha and beta session IDs");
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);

        const std::string init_beta_model = server.drivers().session(beta_sid)->config.model;
        const std::string init_beta_effort = server.drivers().session(beta_sid)->config.effort;

        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(beta_b, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A updates alpha to sonnet/high and runs Turn 1 on alpha; beta stays unchanged.
        win_a.type_and_submit(alpha_a, "/model sonnet high", [&] { pump_all(); });
        {
            const auto* da = server.drivers().session(alpha_sid);
            const auto* db = server.drivers().session(beta_sid);
            test::require(da && da->config.model == "sonnet" && da->config.effort == "high" &&
                              win_a.has_settings(alpha_id, "sonnet", "high") &&
                              win_b.has_settings(alpha_id, "sonnet", "high") &&
                              win_a.silent(alpha_id) && win_b.silent(alpha_id) &&
                              da->transcript.empty() &&
                              db && db->config.model == init_beta_model && db->config.effort == init_beta_effort &&
                              alpha_sends == 0u && beta_sends == 0u && host.spawned_specs().empty(),
                          "Phase 2: /model sonnet high updated ONLY alpha with zero driver spawn");
        }

        win_a.type_and_submit(alpha_a, kAlphaPrompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            if (va && test::is_visible_stream_prefix(va->streaming_text(), kAlphaPartial)) break;
        }
        test::require(alpha_sends == 1u && host.spawned_specs().size() == 1u,
                      "Phase 2: Turn 1 spawned alpha driver once");
        test::enqueue_completion(host, "alpha", kAlphaTail, kAlphaFull);
        pump_all();

        require_config_and_transcript(server, win_a, alpha_id, "sonnet", "high", kAlphaPrompt, kAlphaFull,
                                      "Phase 2: Window A reflects alpha sonnet/high + Turn 1");
        // Switch Window B to alpha to verify replicated settings and Turn 1, then back to beta.
        win_b.select(win_b.tab("alpha"), [&] { pump_all(4); });
        require_config_and_transcript(server, win_b, alpha_id, "sonnet", "high", kAlphaPrompt, kAlphaFull,
                                      "Phase 2: Window B reflects alpha sonnet/high + Turn 1 identically");
        win_b.verify_render_clean();
        win_b.select(beta_b, [&] { pump_all(4); });
        {
            const auto* db = server.drivers().session(beta_sid);
            test::require(db && db->config.model == init_beta_model && db->config.effort == init_beta_effort &&
                              (win_b.transcript(beta_id) == nullptr ||
                               win_b.transcript(beta_id)->committed_entries().empty()),
                          "Phase 2: beta config and transcript remained completely untouched");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B updates beta to opus/low and runs Turn 1 on beta; alpha stays sonnet/high.
        win_b.type_and_submit(beta_b, "/model opus low", [&] { pump_all(); });
        {
            const auto* da = server.drivers().session(alpha_sid);
            const auto* db = server.drivers().session(beta_sid);
            test::require(db && db->config.model == "opus" && db->config.effort == "low" &&
                              win_a.has_settings(beta_id, "opus", "low") &&
                              win_b.has_settings(beta_id, "opus", "low") &&
                              win_a.silent(beta_id) && win_b.silent(beta_id) &&
                              db->transcript.empty() &&
                              da && da->config.model == "sonnet" && da->config.effort == "high" &&
                              beta_sends == 0u && host.spawned_specs().size() == 1u,
                          "Phase 3: /model opus low updated ONLY beta while alpha stayed sonnet/high");
        }

        win_b.type_and_submit(beta_b, kBetaPrompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* vb = win_b.transcript(beta_id);
            if (vb && test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial)) break;
        }
        test::require(beta_sends == 1u && host.spawned_specs().size() == 2u,
                      "Phase 3: Turn 1 spawned beta driver (#2)");
        test::enqueue_completion(host, "beta", kBetaTail, kBetaFull);
        pump_all();

        require_config_and_transcript(server, win_b, beta_id, "opus", "low", kBetaPrompt, kBetaFull,
                                      "Phase 3: Window B reflects beta opus/low + Turn 1");
        win_a.select(win_a.tab("beta"), [&] { pump_all(4); });
        require_config_and_transcript(server, win_a, beta_id, "opus", "low", kBetaPrompt, kBetaFull,
                                      "Phase 3: Window A reflects beta opus/low + Turn 1 identically");
        win_a.select(alpha_a, [&] { pump_all(4); });
        require_config_and_transcript(server, win_a, alpha_id, "sonnet", "high", kAlphaPrompt, kAlphaFull,
                                      "Phase 3: alpha stayed sonnet/high untouched after beta update");
        test::require(count_pending_outbox_rows(server.store()) == 0u,
                      "Phase 3: prompt outbox empty");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves both distinct configs & transcripts verbatim.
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

        WindowPeer* windows[2] = {&win_a, &win_b};
        for (WindowPeer* w : windows) {
            test::require(w->tab("alpha").session_id == alpha_id &&
                              w->tab("beta").session_id == beta_id,
                          "Phase 4: reopened window resolved identical session IDs");

            w->select(w->tab("alpha"), [&] { pump_all(4); });
            require_config_and_transcript(server, *w, alpha_id, "sonnet", "high", kAlphaPrompt, kAlphaFull,
                                          "Phase 4 reopen: alpha sonnet/high + transcript verbatim");
            w->verify_render_clean();

            w->select(w->tab("beta"), [&] { pump_all(4); });
            require_config_and_transcript(server, *w, beta_id, "opus", "low", kBetaPrompt, kBetaFull,
                                          "Phase 4 reopen: beta opus/low + transcript verbatim");
            w->verify_render_clean();
        }

        test::require(alpha_sends == 1u && beta_sends == 1u && host.spawned_specs().size() == 2u,
                      "Phase 4 reopen: zero duplicate driver spawns or prompt replay");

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
        test_desktop_two_windows_multi_ai_config(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_multi_ai_config_test\n";
    return 0;
}
