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

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

std::string find_ai_sid(const drivers::DriverSessionManager& mgr, std::string_view ai_name) {
    for (const auto& sid : mgr.session_ids()) {
        const auto* snap = mgr.session(sid);
        if (snap && snap->config.ai_name == ai_name) return sid;
    }
    return {};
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

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_six_entries(WindowPeer& peer, std::uint64_t sid,
                         std::string_view p1, std::string_view a1,
                         std::string_view p2, std::string_view a2,
                         std::string_view p3, std::string_view a3,
                         const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 6 &&
                      entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1 &&
                      entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == a1 &&
                      entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == p2 &&
                      entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed && entries[3].text == a2 &&
                      entries[4].kind == window::TranscriptEntryKind::Person && entries[4].text == p3 &&
                      entries[5].kind == window::TranscriptEntryKind::Ai && entries[5].closed && entries[5].text == a3,
                  context);
}

void test_two_windows_headless_attach(const char* repo_root) {
    test::Scratch state("nexus-two-win-headless");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Headless turn one before any desktop window attaches.";
    constexpr char kTurn1Partial[] = "Headless turn one ";
    constexpr char kTurn1Tail[] = "settled cleanly.";
    constexpr char kTurn1Answer[] = "Headless turn one settled cleanly.";

    constexpr char kTurn2Prompt[] = "Headless turn two streaming when windows attach.";
    constexpr char kTurn2Chunk1[] = "Mid-stream chunk one ";
    constexpr char kTurn2Chunk2[] = "and chunk two ";
    constexpr char kTurn2Chunk12[] = "Mid-stream chunk one and chunk two ";
    constexpr char kTurn2Tail[] = "settled identically.";
    constexpr char kTurn2Answer[] = "Mid-stream chunk one and chunk two settled identically.";

    constexpr char kTurn3Prompt[] = "Window B turn three after both windows attached.";
    constexpr char kTurn3Partial[] = "Window B turn three ";
    constexpr char kTurn3Tail[] = "confirmed.";
    constexpr char kTurn3Answer[] = "Window B turn three confirmed.";

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twh-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twh-t2"}}})",
                test::make_text_delta(kTurn2Chunk1),
            };
        }
        if (line.find(kTurn3Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twh-t3"}}})",
                test::make_text_delta(kTurn3Partial),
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
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b811";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;

    // Phases 1-4a: Headless Turn 1 -> Headless Turn 2 mid-stream -> attach window-a -> chunk 2 -> attach window-b -> Turn 3.
    {
        engine::UnifiedServerEngine server(base_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine headlessly");
        test::require(server.server_sync() == nullptr && host.spawned_specs().empty(),
                      "server booted headless with zero windows and zero drivers");

        const std::string alpha_sid = find_ai_sid(server.drivers(), "alpha");
        test::require(!alpha_sid.empty(), "alpha primary session provisioned headlessly");
        test::require(server.drivers().start_driver(alpha_sid).is_ok(), "start alpha driver headlessly");

        // Phase 1: Submit and settle Turn 1 completely headlessly.
        std::uint64_t turn1 = 0;
        test::require(server.drivers().submit_prompt(alpha_sid, kTurn1Prompt, &turn1, false, clock.now_ms()).is_ok(),
                      "submit headless Turn 1");
        test::require(turn1 == 1 && sends == 1u && host.spawned_specs().size() == 1u,
                      "headless Turn 1 opened on driver #1");
        for (unsigned i = 0; i < 8; ++i) server.pump_sync();
        test::enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Answer);
        for (unsigned i = 0; i < 16; ++i) {
            server.pump_sync();
            const auto* snap = server.drivers().session(alpha_sid);
            if (snap && snap->open_turn == 0 && snap->transcript.size() == 2) break;
        }
        const auto* after_t1 = server.drivers().session(alpha_sid);
        test::require(after_t1 && after_t1->open_turn == 0 && after_t1->transcript.size() == 2 &&
                          server.server_sync() == nullptr,
                      "headless Turn 1 settled with 2 entries while still headless");

        // Phase 2: Submit Turn 2 headlessly and hold mid-stream, then attach Window A.
        std::uint64_t turn2 = 0;
        test::require(server.drivers().submit_prompt(alpha_sid, kTurn2Prompt, &turn2, false, clock.now_ms()).is_ok(),
                      "submit headless Turn 2");
        test::require(turn2 == 2 && sends == 2u, "headless Turn 2 opened");
        for (unsigned i = 0; i < 16; ++i) {
            server.pump_sync();
            const auto* snap = server.drivers().session(alpha_sid);
            if (snap && snap->open_turn == 2 &&
                test::is_visible_stream_prefix(snap->growing_text, kTurn2Chunk1)) {
                break;
            }
        }
        const auto* mid_headless = server.drivers().session(alpha_sid);
        test::require(mid_headless && mid_headless->open_turn == 2 &&
                          test::is_visible_stream_prefix(mid_headless->growing_text, kTurn2Chunk1) &&
                          server.server_sync() == nullptr,
                      "Turn 2 holding mid-stream headlessly before Window A attaches");

        // Attach Window A while Turn 2 is actively streaming.
        engine::EngineConfig cfg_a = base_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();
        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start Window A sync channel mid-stream");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        auto pump_a = [&](unsigned rounds = 6) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                win_a.render_frame();
            }
        };
        for (unsigned i = 0; i < 32 && !win_a.ready(); ++i) pump_a(2);
        test::require(win_a.ready(), "Window A reached ready sync state mid-stream");
        const auto alpha_a = win_a.tab("alpha");
        alpha_id = alpha_a.session_id;
        test::require(std::to_string(alpha_id) == alpha_sid, "Window A bound to headless alpha session");
        win_a.select(alpha_a, [&] { pump_a(4); });

        bool win_a_caught_up = false;
        for (unsigned i = 0; i < 32; ++i) {
            const auto* va = win_a.transcript(alpha_id);
            if (va && va->committed_entries().size() >= 2 &&
                va->committed_entries()[0].text == kTurn1Prompt &&
                va->committed_entries()[1].text == kTurn1Answer &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn2Chunk1) &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                win_a_caught_up = true;
                break;
            }
            pump_a(2);
        }
        test::require(win_a_caught_up,
                      "Window A caught up to Turn 1 verbatim + live streaming Turn 2 with Pulse cursor");
        win_a.verify_render_clean();

        // Phase 3: Emit chunk 2 on Turn 2, then attach Window B -> both observe live stream & settle identically.
        host.enqueue_stdout("alpha", test::make_text_delta(kTurn2Chunk2));
        pump_a(4);

        engine::EngineConfig cfg_b = base_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();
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
        test::require(sync_b.start().is_ok(), "start Window B ServerSync mid-stream");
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

        test::require(pump_until([&] { return win_b.ready(); }),
                      "Window B reached ready sync state mid-stream");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_b.session_id == alpha_id, "Window B bound to same alpha session");
        win_b.select(alpha_b, [&] { pump_all(4); });

        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn2Chunk12) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Chunk12);
                      }),
                      "both windows observed Turn 2 combined mid-stream with Pulse cursor");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 va && va->streaming_text().empty() && va->committed_entries().size() == 4 &&
                                 va->committed_entries()[3].text == kTurn2Answer &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 4 &&
                                 vb->committed_entries()[3].text == kTurn2Answer;
                      }),
                      "both windows settled Turn 2 identically (4 entries, Grey cursor)");
        test::require(host.spawned_specs().size() == 1u, "Turn 1 + Turn 2 ran on 1 driver spawn");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4a: Submit Turn 3 from Window B -> both windows observe stream & settle identically (6 entries).
        win_b.type_and_enter(alpha_b, kTurn3Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return sends == 3u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn3Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn3Partial);
                      }),
                      "both windows observed Window B Turn 3 live stream");
        test::enqueue_completion(host, "alpha", kTurn3Tail, kTurn3Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 6 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 6;
                      }),
                      "both windows settled Turn 3 identically (6 entries)");
        require_six_entries(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                            kTurn3Prompt, kTurn3Answer, "Window A all 6 entries verbatim");
        require_six_entries(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                            kTurn3Prompt, kTurn3Answer, "Window B all 6 entries verbatim");
        test::require(sends == 3u && host.spawned_specs().size() == 1u,
                      "all 3 turns ran on 1 live driver process");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4b: Full server + both-window reopen -> all 6 entries verbatim on both windows, zero spawns/replay.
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
                          win_b.tab("alpha").session_id == alpha_id,
                      "both reopened windows retained alpha session identity");
        require_six_entries(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                            kTurn3Prompt, kTurn3Answer, "reopened Window A all 6 entries verbatim");
        require_six_entries(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                            kTurn3Prompt, kTurn3Answer, "reopened Window B all 6 entries verbatim");
        test::require(reopen_host.spawned_specs().empty() && sends == 3u,
                      "reopen caused zero driver spawns or duplicate sends");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_headless_attach_test <repo-root>");
        }
        test_two_windows_headless_attach(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_headless_attach_test: PASS\n";
    return 0;
}
