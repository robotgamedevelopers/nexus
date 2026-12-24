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

void require_alpha_transcript(WindowPeer& peer, std::uint64_t alpha_id,
                              std::string_view p1, std::string_view a1,
                              std::string_view reply_body, std::string_view a2,
                              const char* context) {
    const auto* view = peer.transcript(alpha_id);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 4 &&
                      entries[0].kind == window::TranscriptEntryKind::Person &&
                      entries[0].text == p1 &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == a1 &&
                      entries[2].text.find(reply_body) != std::string::npos &&
                      entries[3].kind == window::TranscriptEntryKind::Ai &&
                      entries[3].closed && entries[3].text == a2,
                  context);
}

void require_beta_transcript(WindowPeer& peer, std::uint64_t beta_id,
                             std::string_view peer_body, std::string_view beta_answer,
                             const char* context) {
    const auto* view = peer.transcript(beta_id);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 2 &&
                      entries[0].text.find(peer_body) != std::string::npos &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == beta_answer,
                  context);
}

void test_two_windows_peer_bus(const char* repo_root) {
    test::Scratch state("nexus-two-win-peer-bus");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Alpha, coordinate with Beta over peer bus.";
    constexpr char kTurn1Partial[] = "Alpha starting ";
    constexpr char kTurn1Tail[] = "coordination.";
    constexpr char kTurn1Answer[] = "Alpha starting coordination.";

    constexpr char kPeer1Subject[] = "sync-check";
    constexpr char kPeer1Body[] = "alpha-to-beta-peer-bus-request";
    constexpr char kBetaPartial[] = "Beta received request ";
    constexpr char kBetaTail[] = "and replied on thread.";
    constexpr char kBetaAnswer[] = "Beta received request and replied on thread.";

    constexpr char kPeer2Subject[] = "Re: sync-check";
    constexpr char kPeer2Body[] = "beta-to-alpha-threaded-peer-reply";
    constexpr char kAlphaReplyPartial[] = "Alpha acknowledged ";
    constexpr char kAlphaReplyTail[] = "Beta's threaded reply.";
    constexpr char kAlphaReplyAnswer[] = "Alpha acknowledged Beta's threaded reply.";

    unsigned alpha_human_sends = 0;
    unsigned beta_peer_sends = 0;
    unsigned alpha_peer_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twp-a1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (seat == "beta" && line.find(kPeer1Body) != std::string_view::npos) {
            ++beta_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twp-b1"}}})",
                test::make_text_delta(kBetaPartial),
            };
        }
        if (seat == "alpha" && line.find(kPeer2Body) != std::string_view::npos) {
            ++alpha_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twp-a2"}}})",
                test::make_text_delta(kAlphaReplyPartial),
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
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80e";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;

    // Phases 1-3: Live server + 2 simultaneous windows (window-a on alpha, window-b on beta).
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

        // Phase 1: Baseline ready, window-a on alpha, window-b on beta.
        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready sync state");
        const auto alpha_a = win_a.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id &&
                          alpha_b.session_id == alpha_id && beta_b.session_id == beta_id,
                      "both windows share identical alpha and beta session identities");
        win_a.select(alpha_a, [&] { pump_all(4); });
        win_b.select(beta_b, [&] { pump_all(4); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 on alpha, settles, then sends peer bus alpha -> beta.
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
                      "start beta driver for peer bus delivery");
        pump_all(2);

        bus::SendRequest req1;
        req1.from_ai = "alpha";
        req1.to = "beta";
        req1.subject = kPeer1Subject;
        req1.body = kPeer1Body;
        const auto sent1 = server.bus().send(req1);
        test::require(sent1.status.ok && !sent1.message_id.empty(), "alpha -> beta peer send succeeded");

        test::require(pump_until([&] {
                          const auto* vb = win_b.transcript(beta_id);
                          return beta_peer_sends == 1u && vb &&
                                 test::is_visible_stream_prefix(vb->streaming_text(), kBetaPartial);
                      }),
                      "Window B observed beta receiving and streaming alpha's peer bus message");
        test::require(win_a.focused_session() == alpha_id && win_b.focused_session() == beta_id,
                      "peer bus delivery preserved independent tab focus on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "beta", kBetaTail, kBetaAnswer);
        test::require(pump_until([&] {
                          const auto* vb = win_b.transcript(beta_id);
                          return vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2;
                      }),
                      "beta settled peer bus turn cleanly on Window B");

        // Phase 3: Beta sends threaded reply back to alpha (reply_to = sent1.message_id) -> Window A observes & settles.
        bus::SendRequest req2;
        req2.from_ai = "beta";
        req2.to = "alpha";
        req2.subject = kPeer2Subject;
        req2.body = kPeer2Body;
        req2.reply_to = sent1.message_id;
        const auto sent2 = server.bus().send(req2);
        test::require(sent2.status.ok && !sent2.message_id.empty(), "beta -> alpha threaded reply succeeded");

        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          return alpha_peer_sends == 1u && va &&
                                 test::is_visible_stream_prefix(va->streaming_text(), kAlphaReplyPartial);
                      }),
                      "Window A observed alpha receiving and streaming beta's threaded reply");
        test::enqueue_completion(host, "alpha", kAlphaReplyTail, kAlphaReplyAnswer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 4 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 4;
                      }),
                      "both windows converged on alpha's settled threaded reply");

        // Both windows inspect both alpha and beta tabs -> identical transcripts, zero duplicate delivery.
        win_a.select(beta_a, [&] { pump_all(4); });
        win_b.select(alpha_b, [&] { pump_all(4); });
        require_alpha_transcript(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kPeer2Body, kAlphaReplyAnswer,
                                 "Window A alpha transcript exact");
        require_alpha_transcript(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kPeer2Body, kAlphaReplyAnswer,
                                 "Window B alpha transcript exact");
        require_beta_transcript(win_a, beta_id, kPeer1Body, kBetaAnswer, "Window A beta transcript exact");
        require_beta_transcript(win_b, beta_id, kPeer1Body, kBetaAnswer, "Window B beta transcript exact");
        test::require(alpha_human_sends == 1u && beta_peer_sends == 1u && alpha_peer_sends == 1u &&
                          host.spawned_specs().size() == 2u,
                      "zero duplicate peer bus deliveries and 1 driver spawn per AI");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4: Full server + both-window reopen -> verbatim alpha & beta transcripts, zero spawns/replay.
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

        test::require(win_a.tab("alpha").session_id == alpha_id &&
                          win_b.tab("alpha").session_id == alpha_id &&
                          win_a.tab("beta").session_id == beta_id &&
                          win_b.tab("beta").session_id == beta_id,
                      "reopened windows retained exact alpha and beta session identities");
        require_alpha_transcript(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kPeer2Body, kAlphaReplyAnswer,
                                 "reopened Window A alpha transcript verbatim");
        require_alpha_transcript(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kPeer2Body, kAlphaReplyAnswer,
                                 "reopened Window B alpha transcript verbatim");
        require_beta_transcript(win_a, beta_id, kPeer1Body, kBetaAnswer,
                                "reopened Window A beta transcript verbatim");
        require_beta_transcript(win_b, beta_id, kPeer1Body, kBetaAnswer,
                                "reopened Window B beta transcript verbatim");
        test::require(reopen_host.spawned_specs().empty() &&
                          alpha_human_sends == 1u && beta_peer_sends == 1u && alpha_peer_sends == 1u,
                      "reopen caused zero driver spawns or duplicate peer bus deliveries");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_peer_bus_test <repo-root>");
        }
        test_two_windows_peer_bus(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_peer_bus_test: PASS\n";
    return 0;
}
