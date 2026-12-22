// Standalone behavioral acceptance test: Mock Desktop ClientLock Idle-Lock
// + Content-Blanking + Input-Blocking + Unlock & Resume + Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with alpha via desktop_test_harness.h; enable ClientLock
//      with a controllable platform authenticator, unlock, and complete Turn 1 (2 entries, sends == 1).
//   2. Advance idle timer past idle_seconds -> trigger idle relock -> verify render_active_frame
//      reports locked == true & content_blanked == true, ZERO Turn 1 prompt/reply text leaks into
//      emitted DrawCmds, Game/Starlark lock override is refused, failed unlock keeps content blanked,
//      and text/Enter input while locked does NOT modify draft or enqueue/dispatch any prompt
//      (sends == 1, outbox empty).
//   3. Grant unlock cleanly -> verify !locked && !content_blanked, Turn 1 transcript renders again,
//      Turn 2 submits/streams/settles cleanly (4 entries, sends == 2), and full server + desktop
//      reopen preserves both turns verbatim with zero replay (sends == 2, spawned_specs().size() == 1).
#include "desktop_test_harness.h"
#include "app/engine/engine_clock.h"

#include <chrono>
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

// The test's times come from the engine's own injected clock (engine_clock.h), the one the window stamps input
// with, never from real time.
const bus::Clock* g_clock = nullptr;

double steady_now_sec() noexcept {
    return std::chrono::duration<double>(engine::engine_steady_now(g_clock).time_since_epoch()).count();
}

bool frame_contains_text(const window::RenderedFrame& frame, std::string_view needle) noexcept {
    if (frame.cmds == nullptr) return false;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        if (!frame.cmds[i].text.empty() && frame.cmds[i].text.find(needle) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

void verify_two_turns_settled(const test::Desktop& desktop,
                              std::uint64_t sid,
                              std::string_view p1,
                              std::string_view r1,
                              std::string_view p2,
                              std::string_view r2) {
    const auto* tx = desktop.transcript(sid);
    check(tx != nullptr, "alpha transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty after settled turns");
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

void run_client_lock_test(const char* repo_root) {
    test::Scratch state("nexus-client-lock");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string prompt1 = "TURN1_SECRET_PROMPT_ALPHA";
    const std::string reply1_part1 = "TURN1_CONFIDENTIAL_REPLY visible ";
    const std::string reply1_part2 = "when unlocked.";
    const std::string reply1_full = reply1_part1 + reply1_part2;

    const std::string prompt2 = "TURN2_POST_UNLOCK_PROMPT";
    const std::string reply2_part1 = "TURN2_POST_UNLOCK reply ";
    const std::string reply2_part2 = "confirmed.";
    const std::string reply2_full = reply2_part1 + reply2_part2;

    unsigned sends = 0;
    std::vector<std::string> received_prompts;
    test::PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") == std::string_view::npos &&
            line.find("TURN1_") == std::string_view::npos &&
            line.find("TURN2_") == std::string_view::npos &&
            line.find("BLOCKED_") == std::string_view::npos) {
            return {};
        }
        received_prompts.emplace_back(line);
        const unsigned idx = sends++;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-)" +
            std::to_string(idx) + R"("}}})",
        };
    });

    bus::ManualClock clock;
    g_clock = &clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f2";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t anim_step = 1u;

    // --- Phase 1: Boot, Turn 1, Idle-Lock, Content-Blanking, Blocked Input, Unlock, Turn 2 ---
    {
        engine::UnifiedServerEngine server(config);
        check(server.open().ok(), "open UnifiedServerEngine");

        test::Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_sid = alpha.session_id;
        check(alpha_sid != 0u, "alpha tab has non-zero session_id");

        // Enable ClientLock with 60s idle timeout and a controllable authenticator
        window::LockAnswer next_auth_answer = window::LockAnswer::Granted;
        unsigned auth_requests = 0;
        desktop.shell().client_lock() = window::ClientLock(60.0, true);
        desktop.shell().set_authenticator(window::make_platform_authenticator(
            window::PlatformAuthKind::LinuxPamPolkit,
            [&](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
                ++auth_requests;
                cb(attempt, next_auth_answer,
                   next_auth_answer == window::LockAnswer::Granted ? "granted" : "cancelled");
            }));

        // Initially locked on launch -> unlock at t=10.0
        check(!desktop.shell().client_lock().draws_content(), "lock starts locked before initial unlock");
        check(desktop.shell().request_unlock(steady_now_sec()) == 1u, "initial unlock attempt issued");
        check(desktop.shell().client_lock().state() == window::LockState::Unlocked,
              "initial unlock succeeded");
        check(desktop.shell().client_lock().draws_content(), "content drawable after unlock");

        // Complete Turn 1 while unlocked
        desktop.type_and_submit(alpha, prompt1);
        check(sends == 1u, "turn 1 prompt sent once");
        check(host.spawned_specs().size() == 1u, "mock driver spawned once");

        host.enqueue_stdout("alpha", test::make_text_delta(reply1_part1));
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && test::is_visible_stream_prefix(st->streaming_text(), reply1_part1);
        }), "turn 1 partial stream visible");

        test::enqueue_completion(host, "alpha", reply1_part2, reply1_full);
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 2u;
        }), "turn 1 settled with 2 entries");

        // Verify Turn 1 transcript text IS rendered while unlocked
        const auto unlocked_frame =
            desktop.shell().render_active_frame(++anim_step, desktop.window().window_sync());
        check(!unlocked_frame.locked && !unlocked_frame.content_blanked,
              "unlocked frame is not locked and not blanked");
        check(!unlocked_frame.arena_overflow, "unlocked frame has zero arena overflow");
        check(frame_contains_text(unlocked_frame, reply1_full) ||
              frame_contains_text(unlocked_frame, prompt1),
              "unlocked frame renders turn 1 transcript content");

        // Trigger idle relock via tick_lock after 65s of idle (> 60s threshold)
        const double lock_base = steady_now_sec();
        desktop.shell().record_user_input(lock_base);
        desktop.shell().tick_lock(lock_base + 65.0);
        check(desktop.shell().client_lock().state() == window::LockState::Locked,
              "idle timeout transitioned ClientLock to Locked");
        check(desktop.shell().client_lock().reason() == window::LockReason::Idle,
              "ClientLock reason is Idle");
        check(!desktop.shell().client_lock().draws_content(),
              "ClientLock immediately blanks content on idle lock");

        // Verify render_active_frame reports locked + content_blanked and leaks ZERO Turn 1 text
        const auto locked_frame =
            desktop.shell().render_active_frame(++anim_step, desktop.window().window_sync());
        check(locked_frame.locked, "locked frame reports locked == true");
        check(locked_frame.content_blanked, "locked frame reports content_blanked == true");
        check(!locked_frame.arena_overflow, "locked frame has zero arena overflow");
        check(locked_frame.cmd_count > 0u, "locked frame draws lock overlay");
        check(!frame_contains_text(locked_frame, prompt1),
              "locked frame leaks zero Turn 1 prompt text in DrawCmds");
        check(!frame_contains_text(locked_frame, reply1_full),
              "locked frame leaks zero Turn 1 reply text in DrawCmds");
        check(!frame_contains_text(locked_frame, "TURN1_"),
              "locked frame leaks zero Turn 1 prefix in DrawCmds");

        // Security wall: Game/Starlark override must be refused and lock must stay engaged
        check(!desktop.shell().game_attempt_lock_override("disable_lock").is_ok(),
              "Game/Starlark lock override refused");
        check(desktop.shell().client_lock().state() == window::LockState::Locked,
              "lock remains Locked after refused game override");

        // Configure authenticator to cancel so any accidental unlock trigger stays locked
        next_auth_answer = window::LockAnswer::Cancelled;

        // Route text + Enter while locked -> must NOT modify draft or dispatch any prompt
        ci::Input blocked_text;
        blocked_text.kind = ci::InputKind::text;
        blocked_text.text = "BLOCKED_WHILE_LOCKED_PROMPT";
        desktop.window().route_input(blocked_text);
        check(desktop.shell().draft_for_session(alpha_sid).text.empty(),
              "text input while locked must not modify composer draft");

        ci::Input blocked_enter;
        blocked_enter.kind = ci::InputKind::key_down;
        blocked_enter.key_sym = 13u;
        desktop.window().route_input(blocked_enter);
        desktop.pump();

        check(desktop.shell().draft_for_session(alpha_sid).text.empty(),
              "draft remains empty after Enter while locked");
        check(sends == 1u, "no prompt dispatched while locked (sends still == 1)");
        check(received_prompts.size() == 1u, "mock driver received zero prompts while locked");
        check(server.store().list(sync::kKindSessionPromptQueue).empty(),
              "prompt queue/outbox remains empty while locked");

        // Failed unlock attempt leaves window locked & content blanked
        check(desktop.shell().request_unlock(steady_now_sec()) != 0u, "cancelled unlock attempt issued");
        check(desktop.shell().client_lock().state() == window::LockState::Locked,
              "cancelled unlock keeps ClientLock Locked");
        const auto still_locked =
            desktop.shell().render_active_frame(++anim_step, desktop.window().window_sync());
        check(still_locked.locked && still_locked.content_blanked,
              "frame stays locked and content_blanked after cancelled unlock");
        check(!frame_contains_text(still_locked, "TURN1_"),
              "still-locked frame leaks zero Turn 1 text");

        // Grant unlock cleanly at t=80.0
        next_auth_answer = window::LockAnswer::Granted;
        check(desktop.shell().request_unlock(steady_now_sec()) != 0u, "granted unlock attempt issued");
        check(desktop.shell().client_lock().state() == window::LockState::Unlocked,
              "granted unlock transitioned ClientLock to Unlocked");
        check(desktop.shell().client_lock().draws_content(),
              "content drawable again after unlock");
        check(auth_requests >= 3u, "authenticator invoked for initial, cancelled, and granted unlocks");

        const auto resumed_frame =
            desktop.shell().render_active_frame(++anim_step, desktop.window().window_sync());
        check(!resumed_frame.locked && !resumed_frame.content_blanked,
              "resumed frame is unlocked and not blanked");
        check(!resumed_frame.arena_overflow, "resumed frame has zero arena overflow");
        check(frame_contains_text(resumed_frame, reply1_full) ||
              frame_contains_text(resumed_frame, prompt1),
              "Turn 1 transcript renders again after unlock");

        // Submit, stream, and settle Turn 2 cleanly after unlock
        desktop.type_and_submit(alpha, prompt2);
        check(sends == 2u, "turn 2 prompt sent after unlock");
        check(host.spawned_specs().size() == 1u, "turn 2 reused existing mock driver");

        host.enqueue_stdout("alpha", test::make_text_delta(reply2_part1));
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && test::is_visible_stream_prefix(st->streaming_text(), reply2_part1);
        }), "turn 2 partial stream visible");

        test::enqueue_completion(host, "alpha", reply2_part2, reply2_full);
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 4u;
        }), "turn 2 settled cleanly with 4 total entries");

        verify_two_turns_settled(desktop, alpha_sid, prompt1, reply1_full, prompt2, reply2_full);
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
        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "total sends == 2 and spawned_specs == 1 across full session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_client_lock_test(argv[1]);
        std::cout << "app_engine_desktop_client_lock_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_client_lock_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
