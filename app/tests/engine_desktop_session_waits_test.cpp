#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 while durable session waits are active.";
constexpr char kTurn1Partial[] = "Turn 1 partial ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Answer[] = "Turn 1 partial settled.";

constexpr char kTurn2Prompt[] = "Turn 2 after all session waits cleared.";
constexpr char kTurn2Partial[] = "Turn 2 partial ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 partial settled.";

void test_session_waits_lifecycle_reconnect_and_reopen(const char* repo_root) {
    Scratch state("nexus-waits");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sw-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sw-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b808";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        // 1 & 2. Boot desktop, drive kKindSessionWaits (empty -> active -> updated) alongside Turn 1.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            const auto beta = desktop.tab("beta");
            alpha_id = alpha.session_id;
            beta_id = beta.session_id;
            require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                    "alpha and beta have distinct primary sessions");

            desktop.select(alpha);
            require(desktop.pump_until([&] {
                        return desktop.shell().cursor_for_session(alpha_id).state().cursor_state ==
                                   sync::CursorState::Idle &&
                               desktop.shell().cursor_for_session(beta_id).state().cursor_state ==
                                   sync::CursorState::Idle;
                    }),
                    "both alpha and beta start Idle");
            desktop.verify_render_clean();

            // Active wait: start an SSH job + declare ownership on alpha.
            require(server.cursor_engine().start_ssh_job(
                        sync::SshJobRecord{"ssh-job-1", alpha_id, false, false}).is_ok(),
                    "start_ssh_job on alpha");
            require(desktop.pump_until([&] {
                        const auto waits = server.store().list(sync::kKindSessionWaits);
                        const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                        const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                        return !waits.empty() && desktop.window_sync()->list(sync::kKindSessionWaits).empty() &&
                               a_cs.cursor_state == sync::CursorState::Working &&
                               b_cs.cursor_state == sync::CursorState::Idle;
                    }),
                    "the server's active SSH wait moved alpha to Working in the window (which holds no raw waits) while beta stayed Idle");
            desktop.verify_render_clean();

            // Update waits: mark SSH job finished (still uncollected) and add ownership wait,
            // alongside Turn 1 on alpha.
            require(server.cursor_engine().finish_ssh_job("ssh-job-1").is_ok(),
                    "finish_ssh_job on alpha");
            require(server.cursor_engine().declare_ownership(
                        sync::OwnershipRecord{"own-1", "alpha", alpha_id, "bench-build", false}).is_ok(),
                    "declare_ownership on alpha");

            desktop.type_and_submit(alpha, kTurn1Prompt);
            const auto* t1_stream = wait_for_stream(desktop, alpha_id);
            require(alpha_sends == 1 && t1_stream &&
                        is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                    "turn 1 displayed streaming prefix while waits active");
            desktop.verify_render_clean();

            enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Answer);
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                        const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                        return view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                               view->committed_entries()[1].text == kTurn1Answer &&
                               a_cs.cursor_state == sync::CursorState::Working &&
                               b_cs.cursor_state == sync::CursorState::Idle;
                    }),
                    "after Turn 1 settled, alpha stayed Working due to active waits while beta stayed Idle");
            desktop.verify_render_clean();
        }
        // Window disconnected here while waits are still active on alpha.
        server.pump_sync();

        // 3. Reconnect window while waits are active -> snapshot catches up exact waits + Turn 1 transcript.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            require(alpha.session_id == alpha_id, "reconnected window sees same alpha session");
            desktop.select(alpha);

            require(desktop.pump_until([&] {
                        const auto waits = server.store().list(sync::kKindSessionWaits);
                        const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                        const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                        const auto* view = desktop.transcript(alpha_id);
                        return !waits.empty() && desktop.window_sync()->list(sync::kKindSessionWaits).empty() &&
                               a_cs.cursor_state == sync::CursorState::Working &&
                               b_cs.cursor_state == sync::CursorState::Idle &&
                               view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                               view->committed_entries()[1].text == kTurn1Answer;
                    }),
                    "reconnected window preserved active waits, Working state and Turn 1 transcript");
            desktop.verify_render_clean();

            // Clear all waits -> alpha returns to Idle.
            require(server.cursor_engine().collect_ssh_job("ssh-job-1").is_ok(),
                    "collect_ssh_job on alpha");
            require(server.cursor_engine().release_ownership("own-1").is_ok(),
                    "release_ownership on alpha");
            require(desktop.pump_until([&] {
                        const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                        return a_cs.cursor_state == sync::CursorState::Idle;
                    }),
                    "clearing all waits returned alpha cleanly to Idle");
            desktop.verify_render_clean();

            // Complete Turn 2 cleanly after waits cleared.
            desktop.type_and_submit(alpha, kTurn2Prompt);
            const auto* t2_stream = wait_for_stream(desktop, alpha_id);
            require(alpha_sends == 2 && t2_stream &&
                        is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                    "turn 2 streamed cleanly after waits cleared");
            enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                        return view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                               view->committed_entries()[2].text == kTurn2Prompt &&
                               view->committed_entries()[3].text == kTurn2Answer &&
                               a_cs.cursor_state == sync::CursorState::Idle;
                    }),
                    "turn 2 settled cleanly and returned alpha to Idle");
            desktop.verify_render_clean();
        }
    }

    // 4. Full server + desktop reopen: both turns persist cleanly with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Answer &&
                    view->committed_entries()[2].text == kTurn2Prompt &&
                    view->committed_entries()[3].text == kTurn2Answer,
                "reopened desktop window preserved both Turn 1 and Turn 2 verbatim");
        desktop.verify_render_clean();
        require(alpha_sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_session_waits_lifecycle_reconnect_and_reopen(argv[1]);
        std::cout << "desktop session_waits lifecycle, reconnect and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
