// Standalone behavioral acceptance test: Mock Desktop Non-Admin Peer Bus Delivery
// + Restricted Window Prompt & Transcript Isolation + Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with non-admin alpha (admin=false, allowed in
//      allow_window_prompt) and admin beta (admin=true, disallowed in allow_window_prompt)
//      via desktop_test_harness.h.
//   2. Complete human Turn 1 on alpha (walled via PlatformWallEnforcer), and confirm direct
//      window prompt submission on beta is cleanly refused (0 outbox rows, 0 spawns).
//   3. Send a peer bus message alpha -> beta via server.bus().send() -> beta's server-side
//      driver receives, streams, and settles the peer turn in the background without stealing
//      focus from alpha; meanwhile, beta's private admin transcript is NOT leaked to the
//      restricted non-admin window (kKindSessionTranscript absent for beta), and direct window
//      prompt submission on beta REMAINS cleanly refused.
//   4. Full server + desktop reopen preserves alpha's window transcript, beta's server-side
//      durable transcript, and the restricted access boundary verbatim with zero replay.
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;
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

void type_and_enter_raw(test::Desktop& desktop, const window::TabState& t, std::string_view text) {
    desktop.select(t);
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

void verify_alpha_settled(const test::Desktop& desktop,
                          std::uint64_t sid,
                          std::string_view prompt,
                          std::string_view reply) {
    const auto* tx = desktop.transcript(sid);
    check(tx != nullptr, "alpha transcript exists");
    check(tx->streaming_text().empty(), "alpha streaming text empty");
    const auto& entries = tx->committed_entries();
    check(entries.size() == 2u, "alpha has exact 2 committed entries");
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == prompt,
          "alpha entry 0 matches human Turn 1 prompt");
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == reply,
          "alpha entry 1 matches human Turn 1 reply");
}

void verify_beta_server_settled_and_unleaked(engine::UnifiedServerEngine& server,
                                             const test::Desktop& desktop,
                                             std::uint64_t beta_sid,
                                             std::string_view payload,
                                             std::string_view reply) {
    // Server-side durable driver session holds the settled peer turn verbatim
    const auto* snap = server.drivers().session(std::to_string(beta_sid));
    check(snap != nullptr, "beta durable server session exists");
    check(snap->open_turn == 0u, "beta server session has no open turn after settle");
    check(snap->growing_text.empty(), "beta server growing_text cleared after settle");
    check(snap->transcript.size() == 2u, "beta server transcript has exact 2 entries (peer prompt + reply)");
    check(snap->transcript[0].text.find(payload) != std::string::npos,
          "beta server entry 0 contains peer bus payload from non-admin alpha");
    check(snap->transcript[1].text == reply,
          "beta server entry 1 matches settled peer reply verbatim");

    // Security isolation: disallowed admin session beta is NOT projected to restricted window
    check(!server.store().get(sync::kKindSessionTranscript, std::to_string(beta_sid)).has_value(),
          "disallowed admin beta transcript is NOT projected into kKindSessionTranscript");
    const auto* win_tx = desktop.transcript(beta_sid);
    if (win_tx != nullptr) {
        check(win_tx->streaming_text().empty(), "restricted window has zero streaming text for beta");
        for (const auto& e : win_tx->committed_entries()) {
            check(e.text.find(payload) == std::string::npos,
                  "restricted window leaks zero beta peer payload");
            check(e.text.find(reply) == std::string::npos,
                  "restricted window leaks zero beta peer reply");
        }
    }
}

void run_non_admin_peer_bus_test(const char* repo_root) {
    test::Scratch state("nexus-non-admin-bus");
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    test::write_fixture(
        config_dir / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // alpha is non-admin (walled & allowed in allow_window_prompt); beta is admin (disallowed in allow_window_prompt).
    test::write_fixture(
        config_dir / "ais.json",
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":false},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    const auto bin_dir = state.path / "bin";
    fs::create_directories(bin_dir);
    const auto wall_exec_path = bin_dir / "nexus-wall-exec";
    test::write_fixture(wall_exec_path, "#!/bin/sh\nexit 0\n");
    fs::permissions(wall_exec_path, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace);
    const std::string binary = fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true";
    test::write_fixture(config_dir / "driver-launch.json",
                        R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    nexus::app::test::store_claude_fixture_tokens(config_dir);

    const std::string alpha_prompt = "Non-admin alpha, prepare peer request.";
    const std::string alpha_partial = "Alpha walled ";
    const std::string alpha_tail = "turn complete.";
    const std::string alpha_answer = alpha_partial + alpha_tail;

    const std::string peer_payload = "ALPHA_NON_ADMIN_PEER_PAYLOAD";
    const std::string beta_partial = "Beta handled ";
    const std::string beta_tail = "non-admin peer bus request.";
    const std::string beta_answer = beta_partial + beta_tail;

    unsigned alpha_sends = 0;
    unsigned beta_peer_sends = 0;
    unsigned beta_human_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(alpha_prompt) != std::string_view::npos)) {
            const unsigned idx = alpha_sends++;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"na-a-)" +
                std::to_string(idx) + R"("}}})",
                test::make_text_delta(alpha_partial),
            };
        }
        if (seat == "beta") {
            if (line.find(peer_payload) != std::string_view::npos) {
                const unsigned idx = beta_peer_sends++;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"na-b-)" +
                    std::to_string(idx) + R"("}}})",
                    test::make_text_delta(beta_partial),
                };
            }
            if (line.find("DISALLOWED_WINDOW_PROMPT") != std::string_view::npos) {
                ++beta_human_sends;
            }
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f5";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.wall_exec_bin = wall_exec_path.generic_string();
    config.local_roster_window = true;
    config.allow_window_prompt = [](const std::string&, const std::string& ai) {
        return ai == "alpha";
    };

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::uint64_t anim_step = 1u;

    // --- Phase 1: Walled alpha Turn 1, refused beta window prompt, peer bus alpha -> beta ---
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

        // 1. Complete human Turn 1 on non-admin alpha (wrapped by PlatformWallEnforcer)
        desktop.type_and_submit(alpha, alpha_prompt);
        check(alpha_sends == 1u && host.spawned_specs().size() == 1u,
              "non-admin alpha launched once for Turn 1");
        check(!host.spawned_specs()[0].argv.empty() &&
                  host.spawned_specs()[0].argv[0] != binary,
              "non-admin alpha launch is wrapped by PlatformWallEnforcer");

        const auto* alpha_stream = test::wait_for_stream(desktop, alpha_sid);
        check(alpha_stream != nullptr &&
                  test::is_visible_stream_prefix(alpha_stream->streaming_text(), alpha_partial),
              "alpha streamed partial Turn 1 reply");
        test::enqueue_completion(host, "alpha", alpha_tail, alpha_answer);
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 2u;
        }), "alpha settled Turn 1");
        verify_alpha_settled(desktop, alpha_sid, alpha_prompt, alpha_answer);

        // 2. Direct window prompt submission on disallowed beta is cleanly refused
        type_and_enter_raw(desktop, beta, "DISALLOWED_WINDOW_PROMPT_1");
        check(beta_human_sends == 0u && beta_peer_sends == 0u,
              "disallowed direct window prompt on beta was not delivered");
        check(host.spawned_specs().size() == 1u,
              "disallowed direct window prompt on beta did not spawn beta");
        check(server.store().list(sync::kKindSessionPromptQueue).empty(),
              "outbox remains empty after refused window prompt on beta");

        // Return focus to alpha before peer bus send
        desktop.select(alpha);
        check(desktop.selected_session() == alpha_sid, "focus returned to alpha");

        // 3. Peer bus message alpha -> beta succeeds in background without stealing focus
        check(server.drivers().start_driver(std::to_string(beta_sid)).is_ok(),
              "start admin beta driver for peer bus delivery");
        desktop.pump();
        check(desktop.selected_session() == alpha_sid, "starting beta driver kept focus on alpha");

        bus::SendRequest req;
        req.from_session = alpha_sid;
        req.to = "beta";
        req.subject = "non-admin-handoff";
        req.body = peer_payload;
        const auto receipt = server.bus().send(req);
        check(receipt.status.ok, "server.bus().send(alpha -> beta) succeeded");

        check(desktop.pump_until([&]() { return beta_peer_sends == 1u; }),
              "beta mock driver received peer bus delivery from non-admin alpha");
        check(desktop.pump_until([&]() {
            const auto* snap = server.drivers().session(std::to_string(beta_sid));
            return snap && test::is_visible_stream_prefix(snap->growing_text, beta_partial);
        }), "beta server session streamed partial peer reply in background");
        check(desktop.selected_session() == alpha_sid,
              "peer delivery to beta did not steal focus from alpha");

        test::enqueue_completion(host, "beta", beta_tail, beta_answer);
        check(desktop.pump_until([&]() {
            const auto* snap = server.drivers().session(std::to_string(beta_sid));
            return snap && snap->open_turn == 0u && snap->transcript.size() == 2u;
        }), "beta server session settled peer turn in background");
        check(desktop.selected_session() == alpha_sid,
              "beta background completion kept focus on alpha");
        verify_alpha_settled(desktop, alpha_sid, alpha_prompt, alpha_answer);
        verify_beta_server_settled_and_unleaked(server, desktop, beta_sid, peer_payload, beta_answer);
        verify_render_clean(desktop, anim_step);

        // Switch to beta -> direct window prompt REMAINS cleanly refused and transcript stays un-leaked
        desktop.select(beta);
        verify_render_clean(desktop, anim_step);

        type_and_enter_raw(desktop, beta, "DISALLOWED_WINDOW_PROMPT_2");
        check(beta_human_sends == 0u && beta_peer_sends == 1u,
              "direct window prompt on beta remains refused after peer bus turn");
        check(server.store().list(sync::kKindSessionPromptQueue).empty(),
              "outbox remains empty after second refused window prompt on beta");
        verify_beta_server_settled_and_unleaked(server, desktop, beta_sid, peer_payload, beta_answer);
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
        const auto beta = reopened.tab("beta");
        check(alpha.session_id == alpha_sid && beta.session_id == beta_sid,
              "reopened roster retained both alpha and beta session identities");

        reopened.select(alpha);
        verify_alpha_settled(reopened, alpha_sid, alpha_prompt, alpha_answer);
        verify_render_clean(reopened, anim_step);

        reopened.select(beta);
        verify_beta_server_settled_and_unleaked(reopened_server, reopened, beta_sid, peer_payload, beta_answer);
        verify_render_clean(reopened, anim_step);

        // Access boundary persists after reopen: direct window prompt on beta still refused
        type_and_enter_raw(reopened, beta, "DISALLOWED_WINDOW_PROMPT_AFTER_REOPEN");
        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "reopen preserved zero replay and refused direct window prompt on beta");
        check(reopened_server.store().list(sync::kKindSessionPromptQueue).empty(),
              "outbox empty after refused beta prompt post-reopen");
        check(alpha_sends == 1u && beta_peer_sends == 1u && beta_human_sends == 0u &&
                  host.spawned_specs().size() == 2u,
              "exact send/spawn counts preserved across session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_non_admin_peer_bus_test(argv[1]);
        std::cout << "app_engine_desktop_non_admin_peer_bus_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_non_admin_peer_bus_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
