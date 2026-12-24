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
        window_.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star",
                                                  "build_sprint_dashboard", "", ++frame_, 640,
                                                  360, rgba_, 1.0f, nullptr, true)
                          .ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow, "render_active_frame must not overflow arena");
        test::require(!frame.locked, "render_active_frame must not be locked");
        test::require(!frame.content_blanked, "render_active_frame must not blank content");
        test::require(frame.node_count > 0u, "render_active_frame produced layout nodes");
        test::require(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(),
                      "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    std::uint64_t focused_session() const {
        return window_.shell().focused_composer_session();
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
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
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) {
        return &window_.shell().transcript_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_alpha_entries(WindowPeer& peer, std::uint64_t alpha_id,
                           std::string_view p1, std::string_view a1,
                           std::string_view beta_reply_body, std::string_view a2,
                           std::string_view gamma_reply_body, std::string_view a3,
                           const char* context) {
    const auto* view = peer.transcript(alpha_id);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 6 &&
                      entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1 &&
                      entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == a1 &&
                      entries[2].text.find(beta_reply_body) != std::string::npos &&
                      entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed && entries[3].text == a2 &&
                      entries[4].text.find(gamma_reply_body) != std::string::npos &&
                      entries[5].kind == window::TranscriptEntryKind::Ai && entries[5].closed && entries[5].text == a3,
                  context);
}

void require_peer_entries(WindowPeer& peer, std::uint64_t sid,
                          std::string_view fanout_body, std::string_view answer,
                          const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 2 &&
                      entries[0].text.find(fanout_body) != std::string::npos &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == answer,
                  context);
}

void test_two_windows_bus_fanout(const char* repo_root) {
    test::Scratch state("nexus-two-win-fanout");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Alpha, fan out checks concurrently to Beta and Gamma.";
    constexpr char kTurn1Partial[] = "Alpha dispatching ";
    constexpr char kTurn1Tail[] = "fanout tasks.";
    constexpr char kTurn1Answer[] = "Alpha dispatching fanout tasks.";

    constexpr char kBetaReqBody[] = "fanout-task-for-beta";
    constexpr char kBetaPartial[] = "Beta processing ";
    constexpr char kBetaTail[] = "fanout task.";
    constexpr char kBetaAnswer[] = "Beta processing fanout task.";

    constexpr char kGammaReqBody[] = "fanout-task-for-gamma";
    constexpr char kGammaPartial[] = "Gamma processing ";
    constexpr char kGammaTail[] = "fanout task.";
    constexpr char kGammaAnswer[] = "Gamma processing fanout task.";

    constexpr char kBetaReplyBody[] = "beta-fanout-report-green";
    constexpr char kAlphaAfterBetaPartial[] = "Alpha logged ";
    constexpr char kAlphaAfterBetaTail[] = "Beta report.";
    constexpr char kAlphaAfterBetaAnswer[] = "Alpha logged Beta report.";

    constexpr char kGammaReplyBody[] = "gamma-fanout-report-green";
    constexpr char kAlphaAfterGammaPartial[] = "Alpha logged ";
    constexpr char kAlphaAfterGammaTail[] = "Gamma report.";
    constexpr char kAlphaAfterGammaAnswer[] = "Alpha logged Gamma report.";

    unsigned alpha_human_sends = 0;
    unsigned beta_fanout_sends = 0;
    unsigned gamma_fanout_sends = 0;
    unsigned alpha_beta_reply_sends = 0;
    unsigned alpha_gamma_reply_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") {
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++alpha_human_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twf-a1"}}})",
                    test::make_text_delta(kTurn1Partial),
                };
            }
            if (line.find(kBetaReplyBody) != std::string_view::npos) {
                ++alpha_beta_reply_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twf-a2"}}})",
                    test::make_text_delta(kAlphaAfterBetaPartial),
                };
            }
            if (line.find(kGammaReplyBody) != std::string_view::npos) {
                ++alpha_gamma_reply_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twf-a3"}}})",
                    test::make_text_delta(kAlphaAfterGammaPartial),
                };
            }
        }
        if (seat == "beta" && line.find(kBetaReqBody) != std::string_view::npos) {
            ++beta_fanout_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twf-b1"}}})",
                test::make_text_delta(kBetaPartial),
            };
        }
        if (seat == "gamma" && line.find(kGammaReqBody) != std::string_view::npos) {
            ++gamma_fanout_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twf-g1"}}})",
                test::make_text_delta(kGammaPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig base_cfg;
    base_cfg.state_dir = state.path.string();
    base_cfg.roster_selection_path = (state.path / "selection-server.bin").string();
    base_cfg.game_dir = repo_root;
    base_cfg.day1_bridge_nova_clis = false;
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b812";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;

    // Phases 1-3: Live server + 2 simultaneous windows (window-a on alpha, window-b on gamma).
    {
        engine::UnifiedServerEngine server(base_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = base_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = base_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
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
        test::require(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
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

        // Phase 1: Baseline ready, window-a on alpha, window-b on gamma.
        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready sync state");
        const auto alpha_a = win_a.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto gamma_a = win_a.tab("gamma");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        const auto gamma_b = win_b.tab("gamma");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        gamma_id = gamma_a.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
                          alpha_id != beta_id && beta_id != gamma_id && alpha_id != gamma_id &&
                          alpha_b.session_id == alpha_id && beta_b.session_id == beta_id &&
                          gamma_b.session_id == gamma_id,
                      "both windows share identical alpha, beta, and gamma session identities");
        win_a.select(alpha_a, [&] { pump_all(4); });
        win_b.select(gamma_b, [&] { pump_all(4); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 on alpha -> settles -> concurrent fanout alpha -> beta & gamma.
        win_a.type_and_enter(alpha_a, kTurn1Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          return alpha_human_sends == 1u && va &&
                                 test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial);
                      }),
                      "Window A observed Turn 1 live stream on alpha");
        test::enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 2;
                      }),
                      "Turn 1 settled cleanly on alpha");

        test::require(server.drivers().start_driver(std::to_string(beta_id)).is_ok(),
                      "start beta driver for fanout");
        test::require(server.drivers().start_driver(std::to_string(gamma_id)).is_ok(),
                      "start gamma driver for fanout");
        pump_all(2);

        bus::SendRequest req_beta;
        req_beta.from_ai = "alpha";
        req_beta.to = "beta";
        req_beta.subject = "fanout-beta";
        req_beta.body = kBetaReqBody;
        const auto sent_beta = server.bus().send(req_beta);
        test::require(sent_beta.status.ok && !sent_beta.message_id.empty(),
                      "alpha -> beta fanout send succeeded");

        bus::SendRequest req_gamma;
        req_gamma.from_ai = "alpha";
        req_gamma.to = "gamma";
        req_gamma.subject = "fanout-gamma";
        req_gamma.body = kGammaReqBody;
        const auto sent_gamma = server.bus().send(req_gamma);
        test::require(sent_gamma.status.ok && !sent_gamma.message_id.empty(),
                      "alpha -> gamma fanout send succeeded");

        test::require(pump_until([&] {
                          const auto* vb_beta = win_b.transcript(beta_id);
                          const auto* vb_gamma = win_b.transcript(gamma_id);
                          return beta_fanout_sends == 1u && gamma_fanout_sends == 1u &&
                                 host.spawned_specs().size() == 3u &&
                                 vb_beta && test::is_visible_stream_prefix(vb_beta->streaming_text(), kBetaPartial) &&
                                 vb_gamma && test::is_visible_stream_prefix(vb_gamma->streaming_text(), kGammaPartial);
                      }),
                      "both beta and gamma woke and streamed concurrently (spawned_specs == 3)");
        test::require(win_a.focused_session() == alpha_id && win_b.focused_session() == gamma_id,
                      "concurrent fanout preserved independent tab focus on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "beta", kBetaTail, kBetaAnswer);
        test::enqueue_completion(host, "gamma", kGammaTail, kGammaAnswer);
        test::require(pump_until([&] {
                          const auto* vb = win_b.transcript(beta_id);
                          const auto* vg = win_b.transcript(gamma_id);
                          return vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2 &&
                                 vg && vg->streaming_text().empty() && vg->committed_entries().size() == 2;
                      }),
                      "both beta and gamma settled their fanout turns cleanly");

        // Phase 3: Both beta and gamma reply back to alpha -> Window A observes & settles both replies.
        bus::SendRequest rep_beta;
        rep_beta.from_ai = "beta";
        rep_beta.to = "alpha";
        rep_beta.subject = "Re: fanout-beta";
        rep_beta.body = kBetaReplyBody;
        rep_beta.reply_to = sent_beta.message_id;
        test::require(server.bus().send(rep_beta).status.ok, "beta -> alpha reply succeeded");

        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          return alpha_beta_reply_sends == 1u && va &&
                                 test::is_visible_stream_prefix(va->streaming_text(), kAlphaAfterBetaPartial);
                      }),
                      "Window A observed alpha receiving beta's reply");
        test::enqueue_completion(host, "alpha", kAlphaAfterBetaTail, kAlphaAfterBetaAnswer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 4;
                      }),
                      "alpha settled beta's reply cleanly");

        bus::SendRequest rep_gamma;
        rep_gamma.from_ai = "gamma";
        rep_gamma.to = "alpha";
        rep_gamma.subject = "Re: fanout-gamma";
        rep_gamma.body = kGammaReplyBody;
        rep_gamma.reply_to = sent_gamma.message_id;
        test::require(server.bus().send(rep_gamma).status.ok, "gamma -> alpha reply succeeded");

        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          return alpha_gamma_reply_sends == 1u && va &&
                                 test::is_visible_stream_prefix(va->streaming_text(), kAlphaAfterGammaPartial);
                      }),
                      "Window A observed alpha receiving gamma's reply");
        test::enqueue_completion(host, "alpha", kAlphaAfterGammaTail, kAlphaAfterGammaAnswer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 6 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 6;
                      }),
                      "both windows converged on alpha's 6 settled entries");

        // Both windows inspect all 3 AI tabs (all 6 (window, ai) pairs) -> verbatim match.
        win_a.select(beta_a, [&] { pump_all(3); });
        win_a.select(gamma_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });
        win_b.select(alpha_b, [&] { pump_all(3); });
        require_alpha_entries(win_a, alpha_id, kTurn1Prompt, kTurn1Answer,
                              kBetaReplyBody, kAlphaAfterBetaAnswer,
                              kGammaReplyBody, kAlphaAfterGammaAnswer, "Window A alpha exact");
        require_alpha_entries(win_b, alpha_id, kTurn1Prompt, kTurn1Answer,
                              kBetaReplyBody, kAlphaAfterBetaAnswer,
                              kGammaReplyBody, kAlphaAfterGammaAnswer, "Window B alpha exact");
        require_peer_entries(win_a, beta_id, kBetaReqBody, kBetaAnswer, "Window A beta exact");
        require_peer_entries(win_b, beta_id, kBetaReqBody, kBetaAnswer, "Window B beta exact");
        require_peer_entries(win_a, gamma_id, kGammaReqBody, kGammaAnswer, "Window A gamma exact");
        require_peer_entries(win_b, gamma_id, kGammaReqBody, kGammaAnswer, "Window B gamma exact");
        test::require(alpha_human_sends == 1u && beta_fanout_sends == 1u && gamma_fanout_sends == 1u &&
                          alpha_beta_reply_sends == 1u && alpha_gamma_reply_sends == 1u &&
                          host.spawned_specs().size() == 3u,
                      "zero lost or duplicate messages across all 3 AIs");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4: Full server + both-window reopen -> all 3 AIs' transcripts verbatim on both windows, zero spawns/replay.
    {
        test::PerSessionMockHost reopen_host(
            [&](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
        engine::EngineConfig rcfg = base_cfg;
        rcfg.driver_process_host_override = &reopen_host;

        engine::UnifiedServerEngine server(rcfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        engine::EngineConfig cfg_a = rcfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = rcfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };
        for (unsigned i = 0; i < 32 && !(win_a.ready() && win_b.ready()); ++i) pump_all(2);
        test::require(win_a.ready() && win_b.ready(), "both reopened windows reached ready sync state");
        pump_all(4);

        require_alpha_entries(win_a, alpha_id, kTurn1Prompt, kTurn1Answer,
                              kBetaReplyBody, kAlphaAfterBetaAnswer,
                              kGammaReplyBody, kAlphaAfterGammaAnswer, "reopened Window A alpha verbatim");
        require_alpha_entries(win_b, alpha_id, kTurn1Prompt, kTurn1Answer,
                              kBetaReplyBody, kAlphaAfterBetaAnswer,
                              kGammaReplyBody, kAlphaAfterGammaAnswer, "reopened Window B alpha verbatim");
        require_peer_entries(win_a, beta_id, kBetaReqBody, kBetaAnswer, "reopened Window A beta verbatim");
        require_peer_entries(win_b, beta_id, kBetaReqBody, kBetaAnswer, "reopened Window B beta verbatim");
        require_peer_entries(win_a, gamma_id, kGammaReqBody, kGammaAnswer, "reopened Window A gamma verbatim");
        require_peer_entries(win_b, gamma_id, kGammaReqBody, kGammaAnswer, "reopened Window B gamma verbatim");
        test::require(reopen_host.spawned_specs().empty() &&
                          alpha_human_sends == 1u && beta_fanout_sends == 1u && gamma_fanout_sends == 1u &&
                          alpha_beta_reply_sends == 1u && alpha_gamma_reply_sends == 1u,
                      "reopen caused zero driver spawns or duplicate deliveries");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_bus_fanout_test <repo-root>");
        }
        test_two_windows_bus_fanout(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_bus_fanout_test: PASS\n";
    return 0;
}
