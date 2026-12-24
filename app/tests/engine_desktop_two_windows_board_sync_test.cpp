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

void require_single_turn(WindowPeer& peer, std::uint64_t sid,
                         std::string_view prompt, std::string_view answer,
                         const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 2 &&
                      entries[0].kind == window::TranscriptEntryKind::Person &&
                      entries[0].text == prompt &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == answer,
                  context);
}

void test_two_windows_board_sync(const char* repo_root) {
    test::Scratch state("nexus-two-win-board");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Alpha, post the shared release checklist note to the board.";
    constexpr char kTurn1Partial[] = "Posted shared checklist ";
    constexpr char kTurn1Tail[] = "to the board.";
    constexpr char kTurn1Answer[] = "Posted shared checklist to the board.";

    constexpr char kTurn2Prompt[] = "Beta, read Alpha's board note and post a follow-up note.";
    constexpr char kTurn2Partial[] = "Read Alpha's board note ";
    constexpr char kTurn2Tail[] = "and posted follow-up.";
    constexpr char kTurn2Answer[] = "Read Alpha's board note and posted follow-up.";

    constexpr char kBoardNote1[] = "shared-checklist-v2-desktop-ready";
    const std::string kBoardNote2Prefix = "followup-referencing-";

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twb-a1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (seat == "beta" && line.find(kTurn2Prompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twb-b1"}}})",
                test::make_text_delta(kTurn2Partial),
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
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80c";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::string note1_id;
    std::string note2_id;
    std::string note2_text;

    // Phases 1-3: Live server + 2 simultaneous windows (window-a, window-b).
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

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready sync state");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto beta_b = win_b.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id &&
                          alpha_b.session_id == alpha_id && beta_b.session_id == beta_id,
                      "both windows share identical alpha and beta session identities");
        win_a.select(alpha_a, [&] { pump_all(4); });
        win_b.select(alpha_b, [&] { pump_all(4); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 on alpha + posts shared board note #1.
        win_a.type_and_enter(alpha_a, kTurn1Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return alpha_sends == 1u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial);
                      }),
                      "both windows observed Turn 1 live stream on alpha");

        {
            bus::BoardPostRequest post1;
            post1.author_ai = "alpha";
            post1.text = kBoardNote1;
            const auto rc = server.bus().board_post(post1);
            test::require(rc.status.ok && !rc.id.empty(), "alpha posted shared board note #1");
            note1_id = rc.id;
        }
        test::enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 2 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2;
                      }),
                      "both windows settled Turn 1 identically on alpha");
        require_single_turn(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, "Window A Turn 1 settled");
        require_single_turn(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, "Window B Turn 1 settled");
        const std::string beta_board_after_1 = server.bus().board("beta", false);
        test::require(beta_board_after_1.find(note1_id) != std::string::npos &&
                          beta_board_after_1.find(kBoardNote1) != std::string::npos,
                      "board store contains alpha's shared note #1 visible to beta");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits Turn 2 on beta, reads note #1, and posts directed note #2.
        win_a.select(beta_a, [&] { pump_all(4); });
        win_b.select(beta_b, [&] { pump_all(4); });
        win_b.type_and_enter(beta_b, kTurn2Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(beta_id);
                          const auto* vb = win_b.transcript(beta_id);
                          return beta_sends == 1u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial);
                      }),
                      "both windows observed Turn 2 live stream on beta");

        bus::BoardNote note1_out;
        std::string note1_fmt;
        test::require(server.bus().board_read("beta", note1_id, note1_out, note1_fmt).ok &&
                          note1_out.text == kBoardNote1 &&
                          note1_fmt.find(kBoardNote1) != std::string::npos,
                      "beta read alpha's shared board note #1 cleanly");
        note2_text = kBoardNote2Prefix + note1_id;
        {
            bus::BoardPostRequest post2;
            post2.author_ai = "beta";
            post2.to_ai = "alpha";
            post2.text = note2_text;
            const auto rc = server.bus().board_post(post2);
            test::require(rc.status.ok && !rc.id.empty() && rc.id != note1_id,
                          "beta posted directed board note #2 referencing note #1");
            note2_id = rc.id;
        }
        test::enqueue_completion(host, "beta", kTurn2Tail, kTurn2Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(beta_id);
                          const auto* vb = win_b.transcript(beta_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 2 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2;
                      }),
                      "both windows settled Turn 2 identically on beta");
        require_single_turn(win_a, beta_id, kTurn2Prompt, kTurn2Answer, "Window A Turn 2 settled");
        require_single_turn(win_b, beta_id, kTurn2Prompt, kTurn2Answer, "Window B Turn 2 settled");

        const std::string alpha_board_after_2 = server.bus().board("alpha", false);
        test::require(alpha_board_after_2.find(note1_id) != std::string::npos &&
                          alpha_board_after_2.find(note2_id) != std::string::npos &&
                          alpha_board_after_2.find(note2_text) != std::string::npos,
                      "both board items persisted and visible to alpha");
        test::require(alpha_sends == 1u && beta_sends == 1u && host.spawned_specs().size() == 2u,
                      "exactly 1 send and 1 driver spawn per AI");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4: Full server + both-window reopen -> board items + transcripts preserved verbatim, zero spawns/replay.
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
        require_single_turn(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, "reopened Window A alpha");
        require_single_turn(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, "reopened Window B alpha");
        require_single_turn(win_a, beta_id, kTurn2Prompt, kTurn2Answer, "reopened Window A beta");
        require_single_turn(win_b, beta_id, kTurn2Prompt, kTurn2Answer, "reopened Window B beta");

        bus::BoardNote r1_note, r2_note;
        std::string r1_fmt, r2_fmt;
        test::require(server.bus().board_read("alpha", note1_id, r1_note, r1_fmt).ok &&
                          r1_note.text == kBoardNote1 &&
                          server.bus().board_read("alpha", note2_id, r2_note, r2_fmt).ok &&
                          r2_note.text == note2_text,
                      "both board notes persisted verbatim across full server reopen");
        test::require(reopen_host.spawned_specs().empty() && alpha_sends == 1u && beta_sends == 1u,
                      "reopen caused zero driver spawns or duplicate sends");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_board_sync_test <repo-root>");
        }
        test_two_windows_board_sync(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_board_sync_test: PASS\n";
    return 0;
}
