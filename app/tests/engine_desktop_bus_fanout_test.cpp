// Standalone behavioral acceptance test: Mock Desktop Multi-AI Peer Bus Fan-Out
// (alpha -> beta + alpha -> gamma simultaneous background turns -> tab inspection -> reopen).
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with 3 roster AIs (alpha, beta, gamma) via
//      desktop_test_harness.h; user selects alpha and completes human Turn 1 (alpha_sends == 1).
//   2. While user stays focused on alpha, send peer bus messages alpha -> beta AND alpha -> gamma
//      simultaneously -> verify BOTH beta and gamma receive their exact peer prompts in parallel
//      (beta_sends == 1, gamma_sends == 1) with zero focus steal from alpha and zero cross-AI bleed.
//   3. Complete gamma first, then beta in the background -> user switches alpha -> beta -> gamma
//      verifying each tab displays its exact peer delivery + settled reply and clean render.
//   4. Full server + desktop reopen on same state_dir -> all 3 AIs' transcripts persist verbatim
//      with zero duplicates and zero replay (sends == 1 each, spawned_specs().size() == 3).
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

void verify_peer_settled(const test::Desktop& desktop,
                         std::uint64_t sid,
                         std::string_view expected_payload,
                         std::string_view forbidden_payload,
                         std::string_view expected_reply) {
    const auto* tx = desktop.transcript(sid);
    check(tx != nullptr, "peer AI transcript exists");
    check(tx->streaming_text().empty(), "peer AI streaming text empty after settle");
    const auto& entries = tx->committed_entries();
    check(entries.size() == 2u, "peer AI has exact 2 committed entries (delivery + reply)");
    check(entries[0].text.find(expected_payload) != std::string::npos,
          "peer AI entry 0 contains its exact peer payload");
    check(entries[0].text.find(forbidden_payload) == std::string::npos,
          "peer AI entry 0 has zero cross-AI payload bleed");
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
              entries[1].text == expected_reply,
          "peer AI entry 1 matches settled reply verbatim");
}

void run_bus_fanout_test(const char* repo_root) {
    test::Scratch state("nexus-bus-fanout");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    const std::string alpha_prompt = "Alpha, prepare fan-out coordination.";
    const std::string alpha_partial = "Alpha ready ";
    const std::string alpha_tail = "for fan-out.";
    const std::string alpha_answer = alpha_partial + alpha_tail;

    const std::string beta_payload = "BETA_FANOUT_PAYLOAD_01";
    const std::string beta_partial = "Beta processed ";
    const std::string beta_tail = "fan-out task 01.";
    const std::string beta_answer = beta_partial + beta_tail;

    const std::string gamma_payload = "GAMMA_FANOUT_PAYLOAD_02";
    const std::string gamma_partial = "Gamma processed ";
    const std::string gamma_tail = "fan-out task 02.";
    const std::string gamma_answer = gamma_partial + gamma_tail;

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    unsigned gamma_sends = 0;
    std::vector<std::string> beta_lines;
    std::vector<std::string> gamma_lines;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(alpha_prompt) != std::string_view::npos)) {
            const unsigned idx = alpha_sends++;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"a-)" +
                std::to_string(idx) + R"("}}})",
                test::make_text_delta(alpha_partial),
            };
        }
        if (seat == "beta" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(beta_payload) != std::string_view::npos)) {
            beta_lines.emplace_back(line);
            const unsigned idx = beta_sends++;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"b-)" +
                std::to_string(idx) + R"("}}})",
                test::make_text_delta(beta_partial),
            };
        }
        if (seat == "gamma" &&
            (line.find("\"type\":\"user\"") != std::string_view::npos ||
             line.find(gamma_payload) != std::string_view::npos)) {
            gamma_lines.emplace_back(line);
            const unsigned idx = gamma_sends++;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"g-)" +
                std::to_string(idx) + R"("}}})",
                test::make_text_delta(gamma_partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f4";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::uint64_t gamma_sid = 0;
    std::uint64_t anim_step = 1u;

    // --- Phase 1: Boot 3 AIs, alpha Turn 1, simultaneous bus fan-out, out-of-order background settle ---
    {
        engine::UnifiedServerEngine server(config);
        check(server.open().ok(), "open UnifiedServerEngine");

        test::Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        alpha_sid = alpha.session_id;
        beta_sid = beta.session_id;
        gamma_sid = gamma.session_id;
        check(alpha_sid != 0u && beta_sid != 0u && gamma_sid != 0u,
              "all 3 AI tabs have non-zero session ids");
        check(alpha_sid != beta_sid && beta_sid != gamma_sid && alpha_sid != gamma_sid,
              "all 3 AI tabs have distinct session ids");

        // 1. User selects alpha and completes human Turn 1
        desktop.type_and_submit(alpha, alpha_prompt);
        check(alpha_sends == 1u && host.spawned_specs().size() == 1u,
              "alpha human Turn 1 launched alpha once");
        const auto* alpha_stream = test::wait_for_stream(desktop, alpha_sid);
        check(alpha_stream != nullptr &&
                  test::is_visible_stream_prefix(alpha_stream->streaming_text(), alpha_partial),
              "alpha streamed partial Turn 1 reply");
        test::enqueue_completion(host, "alpha", alpha_tail, alpha_answer);
        check(desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 2u;
        }), "alpha settled human Turn 1");
        verify_alpha_settled(desktop, alpha_sid, alpha_prompt, alpha_answer);

        // 2. Start beta and gamma drivers while user stays focused on alpha, then fan out simultaneously
        check(server.drivers().start_driver(std::to_string(beta_sid)).is_ok(),
              "start beta driver for peer bus delivery");
        check(server.drivers().start_driver(std::to_string(gamma_sid)).is_ok(),
              "start gamma driver for peer bus delivery");
        desktop.pump();
        check(desktop.selected_session() == alpha_sid, "user remains focused on alpha");

        bus::SendRequest req_beta;
        req_beta.from_session = alpha_sid;
        req_beta.to = "beta";
        req_beta.subject = "fanout-beta";
        req_beta.body = beta_payload;

        bus::SendRequest req_gamma;
        req_gamma.from_session = alpha_sid;
        req_gamma.to = "gamma";
        req_gamma.subject = "fanout-gamma";
        req_gamma.body = gamma_payload;

        const auto rc_beta = server.bus().send(req_beta);
        const auto rc_gamma = server.bus().send(req_gamma);
        check(rc_beta.status.ok, "server.bus().send(alpha -> beta) succeeded");
        check(rc_gamma.status.ok, "server.bus().send(alpha -> gamma) succeeded");

        // Both beta and gamma receive their peer prompts in parallel
        check(desktop.pump_until([&]() { return beta_sends == 1u && gamma_sends == 1u; }),
              "both beta and gamma received peer bus fan-out prompts");
        check(beta_lines.size() == 1u &&
                  beta_lines[0].find(beta_payload) != std::string::npos &&
                  beta_lines[0].find(gamma_payload) == std::string::npos,
              "beta stdin received exact beta payload with zero gamma bleed");
        check(gamma_lines.size() == 1u &&
                  gamma_lines[0].find(gamma_payload) != std::string::npos &&
                  gamma_lines[0].find(beta_payload) == std::string::npos,
              "gamma stdin received exact gamma payload with zero beta bleed");

        // Both stream simultaneously in the background while alpha keeps focus
        check(desktop.pump_until([&]() {
            const auto* bs = desktop.transcript(beta_sid);
            const auto* gs = desktop.transcript(gamma_sid);
            return bs && gs &&
                   test::is_visible_stream_prefix(bs->streaming_text(), beta_partial) &&
                   test::is_visible_stream_prefix(gs->streaming_text(), gamma_partial);
        }), "both beta and gamma streamed partial peer replies in parallel");
        check(desktop.selected_session() == alpha_sid,
              "simultaneous peer fan-out did not steal focus from alpha");
        verify_alpha_settled(desktop, alpha_sid, alpha_prompt, alpha_answer);

        // 3. Complete gamma FIRST, then beta SECOND in the background
        test::enqueue_completion(host, "gamma", gamma_tail, gamma_answer);
        check(desktop.pump_until([&]() {
            const auto* gs = desktop.transcript(gamma_sid);
            return gs && gs->streaming_text().empty() && gs->committed_entries().size() == 2u;
        }), "gamma settled first in the background");
        check(desktop.selected_session() == alpha_sid,
              "gamma background completion kept focus on alpha");
        {
            const auto* bs = desktop.transcript(beta_sid);
            check(bs != nullptr && !bs->streaming_text().empty(),
                  "beta is still streaming while gamma has already settled");
        }

        test::enqueue_completion(host, "beta", beta_tail, beta_answer);
        check(desktop.pump_until([&]() {
            const auto* bs = desktop.transcript(beta_sid);
            return bs && bs->streaming_text().empty() && bs->committed_entries().size() == 2u;
        }), "beta settled second in the background");
        check(desktop.selected_session() == alpha_sid,
              "beta background completion kept focus on alpha");

        // Inspect tabs: alpha -> beta -> gamma
        verify_alpha_settled(desktop, alpha_sid, alpha_prompt, alpha_answer);
        verify_render_clean(desktop, anim_step);

        desktop.select(beta);
        check(desktop.selected_session() == beta_sid, "switching to beta focused beta composer");
        verify_peer_settled(desktop, beta_sid, beta_payload, gamma_payload, beta_answer);
        verify_render_clean(desktop, anim_step);

        desktop.select(gamma);
        check(desktop.selected_session() == gamma_sid, "switching to gamma focused gamma composer");
        verify_peer_settled(desktop, gamma_sid, gamma_payload, beta_payload, gamma_answer);
        verify_render_clean(desktop, anim_step);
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
        reopened.shell().set_hide_mode(false);
        reopened.pump();
        const auto alpha = reopened.tab("alpha");
        const auto beta = reopened.tab("beta");
        const auto gamma = reopened.tab("gamma");
        check(alpha.session_id == alpha_sid && beta.session_id == beta_sid && gamma.session_id == gamma_sid,
              "reopened roster retained all 3 AI session identities");

        reopened.select(alpha);
        verify_alpha_settled(reopened, alpha_sid, alpha_prompt, alpha_answer);
        verify_render_clean(reopened, anim_step);

        reopened.select(beta);
        verify_peer_settled(reopened, beta_sid, beta_payload, gamma_payload, beta_answer);
        verify_render_clean(reopened, anim_step);

        reopened.select(gamma);
        verify_peer_settled(reopened, gamma_sid, gamma_payload, beta_payload, gamma_answer);
        verify_render_clean(reopened, anim_step);

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn any driver");
        check(alpha_sends == 1u && beta_sends == 1u && gamma_sends == 1u &&
                  host.spawned_specs().size() == 3u,
              "exact 1 send per AI and 3 total spawns across session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_bus_fanout_test(argv[1]);
        std::cout << "app_engine_desktop_bus_fanout_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_bus_fanout_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
