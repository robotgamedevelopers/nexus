// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing Live Driver Crash (exit 137) + Banner -> Recovery Turn Submitted by
// Window B -> Both Windows Clear Banner & Settle + Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      both viewing alpha via desktop_test_harness.h.
//   2. Window A submits Turn 1 -> alpha streams partial text then crashes (exit 137) ->
//      BOTH Window A and Window B observe driver_down, has_terminal_error,
//      last_exit_status == 137, visible SessionStatusBanner, and verify_render_clean()
//      with zero silent replay (sends == 1, spawned_specs == 1).
//   3. Window B submits recovery Turn 2 (spawns fresh driver #2) -> streams
//      (is_visible_stream_prefix) & settles cleanly -> BOTH Window A and Window B clear
//      driver_down, has_terminal_error, and SessionStatusBanner, display exact settled
//      transcript verbatim, and full server + desktop reopen preserves verbatim with
//      zero replay (sends == 2, spawned_specs == 2).
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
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

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> active_banner() const {
        return window_.shell().active_session_status_banner();
    }

    std::optional<window::SessionStatusBanner> banner_for(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

struct TranscriptSnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<TranscriptSnapshot> snapshot_transcript(const window::SessionTranscript* tx) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty after settle");
    std::vector<TranscriptSnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& entry : tx->committed_entries()) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    check(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        check(entries[i].kind == expected[i].kind &&
                  entries[i].closed == expected[i].closed &&
                  entries[i].text == expected[i].text,
              label);
    }
}

void run_two_windows_error_sync_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-err-sync");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A before live driver exit 137.";
    const std::string r1_part = "Turn 1 partial output before ";

    const std::string p2 = "Turn 2 recovery prompt submitted by Window B.";
    const std::string r2_part = "Recovered cleanly on fresh driver #2 ";
    const std::string r2_tail = "and synced verbatim to both windows.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-2"}}})",
                test::make_text_delta(r2_part),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b814";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::vector<TranscriptSnapshot> settled_transcript;

    // --- Phase 1: Two simultaneous windows observe crash (exit 137) + banner, then Window B recovers ---
    {
        engine::UnifiedServerEngine server(server_cfg);
        check(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        // Window A via UnifiedServerEngine::start_sync_channel
        sync::MemoryChannelPair link_a;
        check(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        // Window B via concurrent ServerSync on server.store()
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
        check(win_a.ready() && win_b.ready(), "both desktop windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        alpha_sid = alpha_a.session_id;
        const std::string alpha_sid_str = std::to_string(alpha_sid);
        check(alpha_sid != 0u && alpha_b.session_id == alpha_sid,
              "both windows share the same alpha session_id");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 1. Window A submits Turn 1 -> alpha streams partial text then crashes (exit 137).
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() { return sends == 1u; }), "Turn 1 prompt reached mock driver");
        check(host.spawned_specs().size() == 1u, "alpha driver #1 spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after submit");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 partial stream before crash");

        host.inject_exit("alpha", 137);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            return drv && drv->open_turn == 0 && !drv->driver_alive &&
                   drv->driver_down && drv->last_turn_errored &&
                   drv->last_exit_status == 137 &&
                   st_a && st_a->driver_down && st_a->has_terminal_error &&
                   st_a->last_exit_status == 137 &&
                   st_b && st_b->driver_down && st_b->has_terminal_error &&
                   st_b->last_exit_status == 137;
        }), "both windows observed driver_down + has_terminal_error + last_exit_status == 137");

        const auto banner_a = win_a.active_banner();
        const auto banner_b = win_b.active_banner();
        const auto banner_a_sid = win_a.banner_for(alpha_sid);
        const auto banner_b_sid = win_b.banner_for(alpha_sid);
        check(banner_a.has_value() && banner_a->active && !banner_a->summary.empty(),
              "Window A surfaced visible SessionStatusBanner after exit 137");
        check(banner_b.has_value() && banner_b->active && !banner_b->summary.empty(),
              "Window B surfaced visible SessionStatusBanner after exit 137");
        check(banner_a_sid.has_value() && banner_a_sid->active &&
                  banner_b_sid.has_value() && banner_b_sid->active,
              "both windows expose active SessionStatusBanner for alpha session_id");
        check(banner_a->summary == banner_b->summary && banner_a->code == banner_b->code,
              "Window A and Window B display identical error banner");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Repeated ticks must not silently replay Turn 1 or respawn driver.
        pump_all(12);
        check(sends == 1u && host.spawned_specs().size() == 1u,
              "zero silent replay or respawn after exit 137");

        // 2. Window B submits recovery Turn 2 -> spawns fresh driver #2 -> streams & settles cleanly.
        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() { return sends == 2u && host.spawned_specs().size() == 2u; }),
              "Window B recovery Turn 2 spawned driver #2 and sent prompt");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after submit");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed recovery Turn 2 open stream");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* st_a = win_a.session_status(alpha_sid);
            const auto* st_b = win_b.session_status(alpha_sid);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->driver_alive &&
                   !drv->driver_down && !drv->last_turn_errored &&
                   st_a && st_a->driver_alive && !st_a->driver_down && !st_a->has_terminal_error &&
                   st_b && st_b->driver_alive && !st_b->driver_down && !st_b->has_terminal_error &&
                   ta && ta->streaming_text().empty() &&
                   tb && tb->streaming_text().empty() &&
                   ta->committed_entries().size() >= 3u &&
                   tb->committed_entries().size() == ta->committed_entries().size() &&
                   ta->committed_entries().back().text == r2_full &&
                   tb->committed_entries().back().text == r2_full;
        }), "both windows cleared driver_down + terminal error and settled recovery Turn 2");

        const auto cleared_a = win_a.active_banner();
        const auto cleared_b = win_b.active_banner();
        check(!cleared_a.has_value() || !cleared_a->active,
              "Window A cleared SessionStatusBanner after recovery");
        check(!cleared_b.has_value() || !cleared_b->active,
              "Window B cleared SessionStatusBanner after recovery");

        settled_transcript = snapshot_transcript(win_a.transcript(alpha_sid));
        check(settled_transcript.size() >= 3u, "settled transcript contains Turn 1 and recovered Turn 2");
        check(settled_transcript.front().kind == window::TranscriptEntryKind::Person &&
                  settled_transcript.front().text == p1,
              "settled transcript starts with Turn 1 prompt verbatim");
        check(settled_transcript[settled_transcript.size() - 2u].kind == window::TranscriptEntryKind::Person &&
                  settled_transcript[settled_transcript.size() - 2u].text == p2,
              "settled transcript includes Window B recovery Turn 2 prompt verbatim");
        check(settled_transcript.back().kind == window::TranscriptEntryKind::Ai &&
                  settled_transcript.back().closed &&
                  settled_transcript.back().text == r2_full,
              "settled transcript ends with closed Turn 2 answer verbatim");
        verify_transcript_matches(win_b.transcript(alpha_sid), settled_transcript,
                                  "Window B settled transcript matches Window A verbatim");

        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 2u,
              "exact sends == 2 and spawned_specs == 2 after recovery");

        server.stop_sync_channel();
    }

    // --- Phase 2: Full server + desktop reopen preserves verbatim with zero replay ---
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
        const auto alpha = reopened.tab("alpha");
        check(alpha.session_id == alpha_sid, "reopened alpha preserved session_id");
        reopened.select(alpha);

        verify_transcript_matches(reopened.transcript(alpha_sid), settled_transcript,
                                  "reopened desktop transcript matches settled transcript verbatim");

        const auto* drv = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(drv && drv->open_turn == 0 && !drv->last_turn_errored &&
                  drv->transcript.size() == settled_transcript.size(),
              "reopened driver store preserved non-errored settled transcript");

        const auto* st = reopened.shell().session_status_for(alpha_sid);
        check(!st || (!st->has_terminal_error && st->last_exit_status != 137),
              "reopened desktop has no stale terminal error or exit 137");

        reopened.verify_render_clean();
        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 2u && host.spawned_specs().size() == 2u,
              "exact sends == 2 and spawned_specs == 2 across crash + recovery + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_error_sync_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_error_sync_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_error_sync_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
