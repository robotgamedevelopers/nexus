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

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin transaction on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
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

    const sync::SessionStatusRecord* status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> banner(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void test_two_windows_crash_recovery(const char* repo_root) {
    test::Scratch state("nexus-two-win-crash-rec");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Window A turn one before exit 137 crash.";
    constexpr char kTurn1Partial[] = "Turn one before ";

    constexpr char kTurn2Prompt[] = "Window B explicit recovery turn two.";
    constexpr char kTurn2Partial[] = "Recovered cleanly on ";
    constexpr char kTurn2Tail[] = "driver number two.";
    constexpr char kTurn2Answer[] = "Recovered cleanly on driver number two.";

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twcr-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twcr-t2"}}})",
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
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b810";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<window::TranscriptEntry> settled_entries;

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

        // Phase 1: Baseline ready & clean render on both windows.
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

        // Phase 2: Window A submits Turn 1 -> mid-stream exit 137 crash -> both windows reflect crash.
        win_a.type_and_enter(alpha_a, kTurn1Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return turn1_sends == 1u && host.spawned_specs().size() == 1u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial);
                      }),
                      "both windows observed Turn 1 live stream before crash");

        host.inject_exit("alpha", 137);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* sa = win_a.status(alpha_id);
                          const auto* sb = win_b.status(alpha_id);
                          const auto ba = win_a.banner(alpha_id);
                          const auto bb = win_b.banner(alpha_id);
                          return drv && drv->open_turn == 0 && drv->driver_down &&
                                 drv->last_exit_status == 137 &&
                                 sa && sa->driver_down && sa->has_terminal_error &&
                                 sa->last_exit_status == 137 &&
                                 sb && sb->driver_down && sb->has_terminal_error &&
                                 sb->last_exit_status == 137 &&
                                 ba.has_value() && ba->active && !ba->summary.empty() &&
                                 bb.has_value() && bb->active && !bb->summary.empty() &&
                                 win_a.cursor_look(alpha_id) != sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) != sync::CursorLook::Pulse;
                      }),
                      "both windows synchronously reflected exit 137 crash, banner, and non-Pulse cursor");
        test::require(count_pending_outbox_rows(server.store()) == 0u &&
                          turn1_sends == 1u && host.spawned_specs().size() == 1u,
                      "zero pending outbox rows and zero silent respawn after crash");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits explicit recovery Turn 2 -> driver #2 spawns, clears banner, settles identically.
        win_b.type_and_enter(alpha_b, kTurn2Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return turn2_sends == 1u && host.spawned_specs().size() == 2u &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial);
                      }),
                      "both windows observed Window B recovery Turn 2 streaming with Pulse cursor on driver #2");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Answer);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* sa = win_a.status(alpha_id);
                          const auto* sb = win_b.status(alpha_id);
                          const auto ba = win_a.banner(alpha_id);
                          const auto bb = win_b.banner(alpha_id);
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->driver_alive && !drv->driver_down &&
                                 sa && sa->driver_alive && !sa->driver_down && !sa->has_terminal_error &&
                                 sb && sb->driver_alive && !sb->driver_down && !sb->has_terminal_error &&
                                 (!ba.has_value() || !ba->active) &&
                                 (!bb.has_value() || !bb->active) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 va && va->streaming_text().empty() && !va->committed_entries().empty() &&
                                 va->committed_entries().back().text == kTurn2Answer &&
                                 vb && vb->streaming_text().empty() &&
                                 vb->committed_entries().size() == va->committed_entries().size() &&
                                 vb->committed_entries().back().text == kTurn2Answer;
                      }),
                      "both windows settled Turn 2 identically, cleared error banner, and returned to Grey cursor");
        test::require(count_pending_outbox_rows(server.store()) == 0u &&
                          turn1_sends == 1u && turn2_sends == 1u && host.spawned_specs().size() == 2u,
                      "zero pending outbox rows and exact 2 sends across 2 driver spawns");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        settled_entries = win_a.transcript(alpha_id)->committed_entries();
        const auto& b_entries = win_b.transcript(alpha_id)->committed_entries();
        test::require(settled_entries.size() == b_entries.size(),
                      "Window A and Window B have identical entry counts");
        for (std::size_t i = 0; i < settled_entries.size(); ++i) {
            test::require(settled_entries[i].kind == b_entries[i].kind &&
                              settled_entries[i].closed == b_entries[i].closed &&
                              settled_entries[i].text == b_entries[i].text,
                          "Window A and Window B settled entries matched verbatim");
        }
    }

    // Phase 4: Full server + both-window reopen -> recovered transcript + cleared error state, zero spawns/replay.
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
                          win_b.tab("alpha").session_id == alpha_id,
                      "both reopened windows retained alpha session identity");
        const auto* sa = win_a.status(alpha_id);
        const auto* sb = win_b.status(alpha_id);
        const auto ba = win_a.banner(alpha_id);
        const auto bb = win_b.banner(alpha_id);
        test::require((!sa || (!sa->has_terminal_error && sa->last_exit_status.value_or(0) != 137)) &&
                          (!sb || (!sb->has_terminal_error && sb->last_exit_status.value_or(0) != 137)) &&
                          (!ba.has_value() || ba->summary.find("137") == std::string::npos) &&
                          (!bb.has_value() || bb->summary.find("137") == std::string::npos),
                      "reopened windows preserved cleared terminal error state and no exit-137 crash banner");

        const auto* va = win_a.transcript(alpha_id);
        const auto* vb = win_b.transcript(alpha_id);
        test::require(va && va->streaming_text().empty() &&
                          va->committed_entries().size() == settled_entries.size() &&
                          vb && vb->streaming_text().empty() &&
                          vb->committed_entries().size() == settled_entries.size(),
                      "both reopened windows preserved exact recovered entry count");
        for (std::size_t i = 0; i < settled_entries.size(); ++i) {
            test::require(va->committed_entries()[i].kind == settled_entries[i].kind &&
                              va->committed_entries()[i].closed == settled_entries[i].closed &&
                              va->committed_entries()[i].text == settled_entries[i].text &&
                              vb->committed_entries()[i].kind == settled_entries[i].kind &&
                              vb->committed_entries()[i].closed == settled_entries[i].closed &&
                              vb->committed_entries()[i].text == settled_entries[i].text,
                          "reopened Window A and Window B entries matched verbatim");
        }
        test::require(reopen_host.spawned_specs().empty() && turn1_sends == 1u && turn2_sends == 1u,
                      "reopen caused zero driver spawns or duplicate sends");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_crash_recovery_test <repo-root>");
        }
        test_two_windows_crash_recovery(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_crash_recovery_test: PASS\n";
    return 0;
}
