// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// With Independent Viewport Geometries, Unpinned Scrollback on Window A, Live
// Compact Resize + Turn 3 Submit on Window B, Re-Pin & Resize, and Both-Window
// Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a at
//      1280x800, window-b at 800x600) viewing alpha via desktop_test_harness.h.
//      Verify clean baseline state on both windows (verify_render_clean()).
//   2. Window A submits Turn 1 and Turn 2 with multi-line replies generating
//      scrollable history -> BOTH windows settle identically (4 entries,
//      verify_render_clean() on both) while keeping independent viewport geometries.
//   3. Scroll Window A up into history (away from bottom) and resize Window B to
//      compact geometry (640x480), then submit Turn 3 from Window B -> Window A
//      keeps its scroll position cleanly without crashing or arena overflow while
//      Window B streams Turn 3 (is_visible_stream_prefix) and settles (6 entries,
//      verify_render_clean() on both).
//   4. Scroll Window A back to bottom and resize both windows -> both render cleanly
//      with all 6 entries verbatim (verify_render_clean() on both); full server +
//      both-window reopen preserves all 6 entries verbatim on BOTH window-a and
//      window-b with zero driver spawns/replay.
#include "desktop_test_harness.h"

#include <cmath>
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

std::string make_multiline_json(unsigned turn_num) {
    std::string out;
    for (unsigned line = 1; line <= 24; ++line) {
        if (line > 1) out += "\\n";
        out += "Turn " + std::to_string(turn_num) + " line " + std::to_string(line) +
               ": verifying dual-window independent viewport resize and transcript scrollback.";
    }
    return out;
}

std::string make_multiline_decoded(unsigned turn_num) {
    std::string out;
    for (unsigned line = 1; line <= 24; ++line) {
        if (line > 1) out += '\n';
        out += "Turn " + std::to_string(turn_num) + " line " + std::to_string(line) +
               ": verifying dual-window independent viewport resize and transcript scrollback.";
    }
    return out;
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
    WindowPeer(const engine::EngineConfig& config, int width_px, int height_px)
        : window_(config), width_px_(width_px), height_px_(height_px) {}

    template <class Channel>
    void open(Channel& channel) {
        check(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
        window_.shell().set_viewport(window::FormFactor::Desktop,
                                     static_cast<float>(width_px_),
                                     static_cast<float>(height_px_));
    }

    void resize(int width_px, int height_px) {
        width_px_ = width_px;
        height_px_ = height_px;
        window_.shell().set_viewport(window::FormFactor::Desktop,
                                     static_cast<float>(width_px_),
                                     static_cast<float>(height_px_));
        render_frame();
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        check(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                          "", ++frame_, width_px_, height_px_, rgba_, 1.0f, nullptr, true).ok(),
              "render window peer RGBA frame");
        const std::size_t expected_rgba =
            static_cast<std::size_t>(width_px_) * static_cast<std::size_t>(height_px_) * 4u;
        check(rgba_.size() == expected_rgba, "render_surface_rgba output matches W*H*4 bytes");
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

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

    window::WindowShell& shell() { return window_.shell(); }

private:
    engine::UnifiedWindowEngine window_;
    int width_px_ = 1280;
    int height_px_ = 800;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void verify_turns(const window::SessionTranscript* tx,
                  const std::vector<std::string>& prompts,
                  const std::vector<std::string>& answers) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty after settled turns");
    const auto& entries = tx->committed_entries();
    check(entries.size() == prompts.size() * 2u, "exact 2*N committed entries with zero duplicates");
    for (std::size_t i = 0; i < prompts.size(); ++i) {
        check(entries[i * 2u].kind == window::TranscriptEntryKind::Person &&
                  entries[i * 2u].text == prompts[i],
              "person entry matches prompt verbatim");
        check(entries[i * 2u + 1u].kind == window::TranscriptEntryKind::Ai &&
                  entries[i * 2u + 1u].closed && entries[i * 2u + 1u].text == answers[i],
              "ai entry matches reply verbatim");
    }
}

void run_two_windows_resize_scroll_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-scroll");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A: generate scrollable multi-line history.";
    const std::string r1_json = make_multiline_json(1);
    const std::string r1_full = make_multiline_decoded(1);

    const std::string p2 = "Turn 2 from Window A: extend scrollable multi-line history.";
    const std::string r2_json = make_multiline_json(2);
    const std::string r2_full = make_multiline_decoded(2);

    const std::string p3 = "Turn 3 from compact Window B while Window A is scrolled up.";
    const std::string r3_part = "Turn 3 compact stream ";
    const std::string r3_tail = "completed cleanly while Window A stayed unpinned.";
    const std::string r3_full = r3_part + r3_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rs-t1"}}})",
                test::make_text_delta(r1_json),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rs-t2"}}})",
                test::make_text_delta(r2_json),
            };
        }
        if (line.find(p3) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rs-t3"}}})",
                test::make_text_delta(r3_part),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b824";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phases 1-4a: Independent viewports -> Scrollable history -> Unpin A + Compact B + Turn 3 -> Re-pin & Resize ---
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
        WindowPeer win_a(cfg_a, 1280, 800);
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
        WindowPeer win_b(cfg_b, 800, 600);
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
        const auto alpha_b = win_b.tab("alpha");
        alpha_sid = alpha_a.session_id;
        check(alpha_sid != 0u && alpha_b.session_id == alpha_sid,
              "both windows share the same alpha session_id");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        // Phase 1: Clean baseline state at 1280x800 (Window A) and 800x600 (Window B).
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 and Turn 2 with multi-line replies -> 4 entries on both windows.
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() { return sends == 1u; }), "Turn 1 reached mock driver");
        test::enqueue_completion(host, "alpha", "", r1_json);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "both windows settled multi-line Turn 1");

        win_a.type_and_enter(alpha_a, p2);
        check(pump_until([&]() { return sends == 2u; }), "Turn 2 reached mock driver");
        test::enqueue_completion(host, "alpha", "", r2_json);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4u;
        }), "both windows settled multi-line Turn 2 (4 entries)");

        verify_turns(win_a.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Scroll Window A up into history + resize Window B to 640x480 + submit Turn 3 from Window B.
        const auto* ta_before = win_a.transcript(alpha_sid);
        check(ta_before != nullptr, "Window A transcript exists before scroll");
        const auto vp_a = ta_before->viewport(window::HideModeConfig{}, 1000.0f, 600.0f);
        check(vp_a.max_scroll_y > 100.0f, "Window A multi-line history overflows viewport height");

        check(win_a.shell().scroll_transcript_at(640.0f, 350.0f, 240.0f, 1.0),
              "Window A first upward scroll handled");
        const float scroll_after_up1 = win_a.transcript(alpha_sid)->scroll_y();
        check(win_a.shell().scroll_transcript_at(640.0f, 350.0f, 240.0f, 1.1),
              "Window A second upward scroll handled");
        win_a.render_frame();
        win_a.verify_render_clean();

        const float unpinned_scroll_y = win_a.transcript(alpha_sid)->scroll_y();
        check(unpinned_scroll_y >= 0.0f && unpinned_scroll_y < scroll_after_up1,
              "Window A scrolled up monotonically away from bottom");

        // Resize Window B to compact 640x480 and submit Turn 3.
        win_b.resize(640, 480);
        win_b.verify_render_clean();

        win_b.type_and_enter(alpha_b, p3);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 3u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r3_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r3_part);
        }), "both windows received the live stream before checking scroll position");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 3 submit");

        // Window A must preserve its unpinned scroll_y while Turn 3 streams!
        check(std::abs(win_a.transcript(alpha_sid)->scroll_y() - unpinned_scroll_y) <= 1.0f,
              "Window A preserved unpinned scroll position during Window B Turn 3 streaming");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", r3_tail, r3_full);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && ta->streaming_text().empty() && ta->committed_entries().size() == 6u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 6u;
        }), "both windows settled Turn 3 (6 entries)");

        check(std::abs(win_a.transcript(alpha_sid)->scroll_y() - unpinned_scroll_y) <= 1.0f,
              "Window A preserved unpinned scroll position after Turn 3 settled");
        verify_turns(win_a.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Scroll Window A back to bottom and resize both windows -> both render cleanly.
        check(win_a.shell().scroll_transcript_at(640.0f, 350.0f, -100000.0f, 2.0),
              "Window A scrolled back to bottom cleanly");
        win_a.resize(960, 720);
        win_b.resize(1440, 900);
        pump_all(4);

        verify_turns(win_a.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 3u && host.spawned_specs().size() == 1u,
              "exact sends == 3 and spawned_specs == 1 across all 3 turns");

        server.stop_sync_channel();
    }

    // --- Phase 4b: Full server + BOTH-window reopen preserves all 6 entries verbatim with zero replay ---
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
        WindowPeer win_a(cfg_a, 1280, 800);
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
        WindowPeer win_b(cfg_b, 800, 600);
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
        const auto alpha_b = win_b.tab("alpha");
        check(alpha_a.session_id == alpha_sid && alpha_b.session_id == alpha_sid,
              "both reopened windows preserved alpha session_id");
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        verify_turns(win_a.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});

        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 4 &&
                  durable->transcript.size() == 6u,
              "reopened driver store preserved all 6 transcript entries");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not spawn driver or replay prompts");
        check(sends == 3u && host.spawned_specs().size() == 1u,
              "exact sends == 3 and spawned_specs == 1 across full session + reopen");

        reopened_server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_resize_scroll_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_resize_scroll_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_resize_scroll_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
