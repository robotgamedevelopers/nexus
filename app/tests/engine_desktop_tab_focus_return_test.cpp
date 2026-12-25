// Standalone behavioral acceptance test: Mock Desktop Non-AI Tab <-> AI Tab
// Focus Release/Restore + Background Turn Completion & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with 2 roster AIs (alpha, beta) via desktop_test_harness.h.
//      Switching from alpha (composer focused) -> non-AI tabs (Dashboard & Terminal) releases
//      composer focus (focused_composer_session() == 0), so typing + Enter on a non-AI tab does
//      NOT submit to alpha (sends == 0, outbox empty).
//   2. Switching back to alpha restores composer auto-focus (focused_composer_session() == alpha_sid);
//      submit Turn 1, switch to Dashboard while Turn 1 is still streaming, complete Turn 1 in the
//      background -> zero focus steal (Dashboard stays active, focused_composer_session() == 0)
//      and render_active_frame succeeds cleanly (!arena_overflow, cmd_count > 0).
//   3. Switch back to alpha -> Turn 1 settled cleanly (2 entries), submit & settle Turn 2 (4 entries),
//      and full server + desktop reopen preserves both turns verbatim with zero replay
//      (sends == 2, spawned_specs().size() == 1).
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

int g_checks = 0;

void check(bool ok, const char* message) {
    ++g_checks;
    test::require(ok, message);
}

void verify_render_clean(test::Desktop& desktop, std::uint64_t& anim_step) {
    const auto frame = desktop.shell().render_active_frame(++anim_step, desktop.window().window_sync());
    check(!frame.arena_overflow, "render_active_frame must not overflow arena");
    check(!frame.locked, "render_active_frame must not be locked");
    check(!frame.content_blanked, "render_active_frame must not blank content");
    check(frame.node_count > 0u, "render_active_frame produced layout nodes");
    check(frame.cmd_count > 0u, "render_active_frame produced draw commands");
}

void send_text_and_enter(test::Desktop& desktop, std::string_view text) {
    ci::Input in_text;
    in_text.kind = ci::InputKind::text;
    in_text.text = std::string(text);
    desktop.window().route_input(in_text);

    ci::Input in_enter;
    in_enter.kind = ci::InputKind::key_down;
    in_enter.key_sym = 13u;
    nexus::app::test::send_with_enter(desktop.window(), in_enter);
    desktop.pump();
}

std::uint64_t ensure_non_ai_tab(test::Desktop& desktop,
                                window::TabGroup group,
                                std::uint64_t fallback_tab_id,
                                std::string title) {
    for (const auto& t : desktop.shell().tab_strip().tabs()) {
        if (t.group == group) return t.tab_id;
    }
    window::TabState tab;
    tab.tab_id = fallback_tab_id;
    tab.session_id = 0;
    tab.group = group;
    tab.title = std::move(title);
    check(desktop.shell().open_tab(std::move(tab)).is_ok(), "open non-AI tab");
    desktop.pump();
    return fallback_tab_id;
}

void verify_two_turns_settled(const test::Desktop& desktop,
                              std::uint64_t sid,
                              std::string_view p1,
                              std::string_view r1,
                              std::string_view p2,
                              std::string_view r2) {
    const auto* tx = desktop.transcript(sid);
    check(tx != nullptr, "alpha transcript exists");
    check(tx->streaming_text().empty(), "alpha streaming text empty after settled turns");
    const auto& entries = tx->committed_entries();
    check(entries.size() == 4u, "exact 4 committed entries across 2 turns");
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1,
          "entry 0 matches turn 1 prompt");
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == r1,
          "entry 1 matches turn 1 reply");
    check(entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == p2,
          "entry 2 matches turn 2 prompt");
    check(entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed && entries[3].text == r2,
          "entry 3 matches turn 2 reply");
}

void run_tab_focus_return_test(const char* repo_root) {
    test::Scratch state("nexus-tab-focus");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":false}]})");

    const std::string prompt1 = "Background streaming turn 1 on alpha.";
    const std::string reply1_part1 = "Streaming turn 1 response ";
    const std::string reply1_part2 = "completed while on Dashboard.";
    const std::string reply1_full = reply1_part1 + reply1_part2;

    const std::string prompt2 = "Follow-up turn 2 after returning to alpha.";
    const std::string reply2_part1 = "Turn 2 response ";
    const std::string reply2_part2 = "settled cleanly.";
    const std::string reply2_full = reply2_part1 + reply2_part2;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") == std::string_view::npos &&
            line.find("Background streaming") == std::string_view::npos &&
            line.find("Follow-up turn 2") == std::string_view::npos &&
            line.find("NON_AI_TAB_") == std::string_view::npos) {
            return {};
        }
        const unsigned idx = sends++;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-)" +
            std::to_string(idx) + R"("}}})",
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f3";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::uint64_t anim_step = 1u;

    // --- Phase 1: Focus release on non-AI tabs, background completion, return & Turn 2 ---
    {
        engine::UnifiedServerEngine server(config);
        check(server.open().ok(), "open UnifiedServerEngine");

        test::Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_sid = alpha.session_id;
        beta_sid = beta.session_id;
        check(alpha_sid != 0u && beta_sid != 0u && alpha_sid != beta_sid,
              "alpha and beta have distinct non-zero session ids");

        const std::uint64_t dash_tab_id =
            ensure_non_ai_tab(desktop, window::TabGroup::Dashboard, 9001u, "Dashboard");
        const std::uint64_t term_tab_id =
            ensure_non_ai_tab(desktop, window::TabGroup::Terminal, 9002u, "Terminal");

        // Select alpha -> composer owns focus
        desktop.select(alpha);
        check(desktop.shell().focused_composer_session() == alpha_sid,
              "alpha composer owns focus when alpha tab is active");

        // Switch to Dashboard -> composer focus released; typing + Enter does NOT submit to alpha
        check(desktop.shell().select_tab(dash_tab_id, 0).is_ok(), "select Dashboard tab");
        desktop.pump();
        check(desktop.shell().tab_strip().active_tab_id() == dash_tab_id,
              "Dashboard tab is active");
        check(desktop.shell().focused_composer_session() == 0u,
              "Dashboard tab releases composer focus");
        send_text_and_enter(desktop, "NON_AI_TAB_DASHBOARD_INPUT");
        check(desktop.shell().draft_for_session(alpha_sid).text.empty(),
              "typing on Dashboard did not modify alpha draft");
        check(desktop.shell().draft_for_session(beta_sid).text.empty(),
              "typing on Dashboard did not modify beta draft");
        check(sends == 0u && host.spawned_specs().empty(),
              "Enter on Dashboard did not submit prompt or spawn driver");
        check(server.store().list(sync::kKindSessionPromptQueue).empty(),
              "outbox empty after input on Dashboard");
        verify_render_clean(desktop, anim_step);

        // Switch to Terminal -> composer focus also released; typing + Enter does NOT submit
        check(desktop.shell().select_tab(term_tab_id, 0).is_ok(), "select Terminal tab");
        desktop.pump();
        check(desktop.shell().tab_strip().active_tab_id() == term_tab_id,
              "Terminal tab is active");
        check(desktop.shell().focused_composer_session() == 0u,
              "Terminal tab releases composer focus");
        send_text_and_enter(desktop, "NON_AI_TAB_TERMINAL_INPUT");
        check(sends == 0u && host.spawned_specs().empty(),
              "Enter on Terminal did not submit prompt or spawn driver");
        verify_render_clean(desktop, anim_step);

        // Return to alpha -> composer auto-focus restored, submit Turn 1
        desktop.select(alpha);
        check(desktop.shell().focused_composer_session() == alpha_sid,
              "returning to alpha restores composer focus");
        desktop.type_and_submit(alpha, prompt1);
        check(sends == 1u && host.spawned_specs().size() == 1u,
              "turn 1 sent once and spawned alpha driver");

        // Observe partial stream on alpha
        host.enqueue_stdout("alpha", test::make_text_delta(reply1_part1));
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && test::is_visible_stream_prefix(st->streaming_text(), reply1_part1);
        }), "turn 1 partial stream visible on alpha");

        // Switch to Dashboard WHILE Turn 1 is still streaming
        check(desktop.shell().select_tab(dash_tab_id, 0).is_ok(),
              "switch to Dashboard mid-stream");
        desktop.pump();
        check(desktop.shell().tab_strip().active_tab_id() == dash_tab_id,
              "Dashboard active mid-stream");
        check(desktop.shell().focused_composer_session() == 0u,
              "composer focus released on Dashboard mid-stream");

        // Complete Turn 1 in background -> zero focus steal, Dashboard renders cleanly
        test::enqueue_completion(host, "alpha", reply1_part2, reply1_full);
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 2u;
        }), "turn 1 settled cleanly in background");
        check(desktop.shell().tab_strip().active_tab_id() == dash_tab_id,
              "background completion did not steal active tab from Dashboard");
        check(desktop.shell().focused_composer_session() == 0u,
              "background completion did not steal composer focus while on Dashboard");
        verify_render_clean(desktop, anim_step);

        // Return to alpha -> verify Turn 1 settled, submit & settle Turn 2
        desktop.select(alpha);
        check(desktop.shell().focused_composer_session() == alpha_sid,
              "returning to alpha after background completion restores composer focus");
        {
            const auto* tx = desktop.transcript(alpha_sid);
            check(tx != nullptr && tx->committed_entries().size() == 2u,
                  "alpha shows settled Turn 1 (2 entries) upon return");
            check(tx->committed_entries()[0].text == prompt1 &&
                  tx->committed_entries()[1].text == reply1_full,
                  "Turn 1 prompt and reply match verbatim");
        }

        desktop.type_and_submit(alpha, prompt2);
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "turn 2 sent and reused alpha driver");
        host.enqueue_stdout("alpha", test::make_text_delta(reply2_part1));
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && test::is_visible_stream_prefix(st->streaming_text(), reply2_part1);
        }), "turn 2 partial stream visible");
        test::enqueue_completion(host, "alpha", reply2_part2, reply2_full);
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 4u;
        }), "turn 2 settled with 4 total entries");

        verify_two_turns_settled(desktop, alpha_sid, prompt1, reply1_full, prompt2, reply2_full);
        verify_render_clean(desktop, anim_step);

        const auto* beta_tx = desktop.transcript(beta_sid);
        check(beta_tx == nullptr || beta_tx->committed_entries().empty(),
              "beta transcript remained completely untouched");
    }

    // --- Phase 2: Full server + desktop reopen on same state_dir ---
    {
        unsigned reopened_sends = 0;
        test::PerSessionMockHost reopened_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++reopened_sends;
            return {};
        });
        engine::EngineConfig reopened_cfg = config;
        reopened_cfg.driver_process_host_override = &reopened_host;

        engine::UnifiedServerEngine reopened_server(reopened_cfg);
        check(reopened_server.open().ok(), "reopen UnifiedServerEngine");

        test::Desktop reopened(reopened_server, reopened_cfg);
        const auto alpha = reopened.tab("alpha");
        check(alpha.session_id == alpha_sid, "reopened alpha preserves session_id");
        reopened.select(alpha);

        verify_two_turns_settled(reopened, alpha_sid, prompt1, reply1_full, prompt2, reply2_full);
        verify_render_clean(reopened, anim_step);
        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "total sends == 2 and spawned_specs == 1 across session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_tab_focus_return_test(argv[1]);
        std::cout << "app_engine_desktop_tab_focus_return_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_tab_focus_return_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
