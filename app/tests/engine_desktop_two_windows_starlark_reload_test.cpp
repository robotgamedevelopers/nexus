#include "desktop_test_harness.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;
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

std::string read_file(const fs::path& p) {
    std::ifstream in(p);
    test::require(static_cast<bool>(in), "cannot read Starlark file");
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_starlark_with_mtime_bump(const fs::path& p, std::string_view contents, int bump_seconds) {
    const auto prev_time = fs::last_write_time(p);
    test::write_fixture(p, contents);
    fs::last_write_time(p, prev_time + std::chrono::seconds(bump_seconds));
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

    engine::UnifiedWindowEngine& engine() { return window_; }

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

void require_two_turns(WindowPeer& peer, std::uint64_t sid,
                       std::string_view p1, std::string_view a1,
                       std::string_view p2, std::string_view a2,
                       const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 4 &&
                      entries[0].kind == window::TranscriptEntryKind::Person &&
                      entries[0].text == p1 &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == a1 &&
                      entries[2].kind == window::TranscriptEntryKind::Person &&
                      entries[2].text == p2 &&
                      entries[3].kind == window::TranscriptEntryKind::Ai &&
                      entries[3].closed && entries[3].text == a2,
                  context);
}

void test_two_windows_starlark_reload(const char* repo_root) {
    test::Scratch state("nexus-two-win-starlark");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const fs::path game_copy_root = state.path / "game-copy";
    fs::create_directories(game_copy_root);
    fs::copy(fs::path(repo_root) / "scripts", game_copy_root / "scripts", fs::copy_options::recursive);
    const fs::path dashboard_star = game_copy_root / "scripts/sprint/dashboard.star";
    const std::string original_dashboard = read_file(dashboard_star);
    const std::string clean_v2_dashboard =
        original_dashboard + "\n# two-windows hot-reload v2\ndef _two_windows_reload_v2_probe():\n    return 2\n";

    constexpr char kPrompt1[] = "Window A turn one streaming across dual-window Starlark reload.";
    constexpr char kPartial1A[] = "Turn one pre-reload ";
    constexpr char kPartial1B[] = "and post-reload ";
    constexpr char kPartial1AB[] = "Turn one pre-reload and post-reload ";
    constexpr char kTail1[] = "settled across both windows.";
    constexpr char kAnswer1[] = "Turn one pre-reload and post-reload settled across both windows.";

    constexpr char kPrompt2[] = "Window B turn two under reloaded Starlark v2 bundle.";
    constexpr char kPartial2[] = "Turn two under v2 ";
    constexpr char kTail2[] = "synced cleanly.";
    constexpr char kAnswer2[] = "Turn two under v2 synced cleanly.";

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tws-m1"}}})",
                test::make_text_delta(kPartial1A),
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tws-m2"}}})",
                test::make_text_delta(kPartial2),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig base_cfg;
    base_cfg.state_dir = state.path.string();
    base_cfg.roster_selection_path = (state.path / "selection-server.bin").string();
    base_cfg.game_dir = game_copy_root.string();
    base_cfg.day1_bridge_nova_clis = false;
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80f";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;

    // Phases 1-4 (live): 1 server + 2 simultaneous windows (window-a, window-b).
    {
        engine::UnifiedServerEngine server(base_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");
        test::require(server.loaded_starlark_modules() > 0 && server.starlark_last_error().empty(),
                      "initial v1 Starlark bundle loaded cleanly on server");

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

        // Phase 1: Baseline ready & clean render on both windows under v1 Starlark bundle.
        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready sync state");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        test::require(alpha_id != 0 && alpha_b.session_id == alpha_id,
                      "both windows share identical alpha session identity");
        win_a.select(alpha_a, [&] { pump_all(4); });
        win_b.select(alpha_b, [&] { pump_all(4); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 and holds mid-stream on BOTH windows.
        win_a.type_and_enter(alpha_a, kPrompt1);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return sends == 1u && drv && drv->open_turn == 1 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kPartial1A) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kPartial1A);
                      }),
                      "both windows observed Turn 1 open stream with Pulse cursor");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Overwrite dashboard.star to v2 and hot-reload server + BOTH windows mid-stream!
        write_starlark_with_mtime_bump(dashboard_star, clean_v2_dashboard, 2);
        bool srv_changed = false;
        const auto srv_reload = server.reload_starlark_if_changed(&srv_changed);
        test::require(srv_changed && srv_reload.ok && srv_reload.generation >= 2 &&
                          server.starlark_last_error().empty(),
                      "server Starlark hot-reload v1 -> v2 succeeded mid-stream");

        bool win_a_changed = false;
        const auto win_a_reload = win_a.engine().reload_starlark_if_changed(&win_a_changed);
        test::require(win_a_changed && win_a_reload.ok && win_a.engine().starlark_last_error().empty(),
                      "Window A Starlark hot-reload v1 -> v2 succeeded mid-stream");

        bool win_b_changed = false;
        const auto win_b_reload = win_b.engine().reload_starlark_if_changed(&win_b_changed);
        test::require(win_b_changed && win_b_reload.ok && win_b.engine().starlark_last_error().empty(),
                      "Window B Starlark hot-reload v1 -> v2 succeeded mid-stream");

        pump_all(4);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Turn 1 remains open and receives post-reload delta cleanly on BOTH windows.
        host.enqueue_stdout("alpha", test::make_text_delta(kPartial1B));
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 1 &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kPartial1AB) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kPartial1AB);
                      }),
                      "post-reload delta streamed cleanly to both windows");

        test::enqueue_completion(host, "alpha", kTail1, kAnswer1);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 va && va->streaming_text().empty() && va->committed_entries().size() == 2 &&
                                 va->committed_entries()[1].text == kAnswer1 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2 &&
                                 vb->committed_entries()[1].text == kAnswer1;
                      }),
                      "Turn 1 settled identically on both windows with Grey cursor after reload");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4a: Window B submits Turn 2 under active v2 bundle -> both windows settle identically.
        win_b.type_and_enter(alpha_b, kPrompt2);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return sends == 2u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kPartial2) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kPartial2);
                      }),
                      "both windows observed Window B Turn 2 live stream under v2 bundle");
        test::enqueue_completion(host, "alpha", kTail2, kAnswer2);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 4 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 4;
                      }),
                      "both windows settled Turn 2 identically under v2 bundle");
        require_two_turns(win_a, alpha_id, kPrompt1, kAnswer1, kPrompt2, kAnswer2,
                          "Window A settled both turns");
        require_two_turns(win_b, alpha_id, kPrompt1, kAnswer1, kPrompt2, kAnswer2,
                          "Window B settled both turns");
        test::require(sends == 2u && host.spawned_specs().size() == 1u,
                      "both turns ran on 1 live driver process");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4b: Full server + both-window reopen loads v2 cleanly and preserves all 4 entries verbatim.
    {
        test::PerSessionMockHost reopen_host(
            [&](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
        engine::EngineConfig rcfg = base_cfg;
        rcfg.driver_process_host_override = &reopen_host;

        engine::UnifiedServerEngine server(rcfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");
        test::require(server.loaded_starlark_modules() > 0 && server.starlark_last_error().empty(),
                      "reopened server loaded v2 Starlark bundle cleanly");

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
        require_two_turns(win_a, alpha_id, kPrompt1, kAnswer1, kPrompt2, kAnswer2,
                          "reopened Window A preserved all 4 entries verbatim");
        require_two_turns(win_b, alpha_id, kPrompt1, kAnswer1, kPrompt2, kAnswer2,
                          "reopened Window B preserved all 4 entries verbatim");
        test::require(reopen_host.spawned_specs().empty() && sends == 2u,
                      "reopen caused zero driver spawns or duplicate sends");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_starlark_reload_test <repo-root>");
        }
        test_two_windows_starlark_reload(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_starlark_reload_test: PASS\n";
    return 0;
}
