#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kAlphaPrompt[] = "Alpha config isolation turn 1.";
constexpr char kAlphaPartial[] = "Alpha reply ";
constexpr char kAlphaTail[] = "isolated.";
constexpr char kAlphaAnswer[] = "Alpha reply isolated.";

constexpr char kBetaPrompt[] = "Beta config isolation turn 1.";
constexpr char kBetaPartial[] = "Beta reply ";
constexpr char kBetaTail[] = "isolated.";
constexpr char kBetaAnswer[] = "Beta reply isolated.";

constexpr char kGammaPrompt[] = "Gamma config isolation turn 1.";
constexpr char kGammaPartial[] = "Gamma reply ";
constexpr char kGammaTail[] = "isolated.";
constexpr char kGammaAnswer[] = "Gamma reply isolated.";

void require_config_and_transcript(engine::UnifiedServerEngine& server,
                                   const Desktop& desktop,
                                   std::uint64_t sid,
                                   std::string_view expected_model,
                                   std::string_view expected_effort,
                                   std::string_view expected_prompt,
                                   std::string_view expected_answer,
                                   const char* context) {
    const auto* drv = server.drivers().session(std::to_string(sid));
    require(drv != nullptr && drv->config.model == expected_model &&
                drv->config.effort == expected_effort,
            context);
    const auto* settings = desktop.shell().agents_for_session(sid);
    require(settings && settings->parent_model == expected_model && settings->parent_effort == expected_effort,
            context);
    const auto* view = desktop.transcript(sid);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == expected_prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == expected_answer,
            context);
}

void test_desktop_multi_ai_config_isolation(const char* repo_root) {
    Scratch state("nexus-cfg-iso");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[)"
        R"({"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"],"admin":true},)"
        R"({"name":"gamma","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    unsigned gamma_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ci-a1"}}})",
                make_text_delta(kAlphaPartial),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ci-b1"}}})",
                make_text_delta(kBetaPartial),
            };
        }
        if (seat == "gamma" && line.find(kGammaPrompt) != std::string_view::npos) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ci-g1"}}})",
                make_text_delta(kGammaPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ff";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        gamma_id = gamma.session_id;
        require(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
                    alpha_id != beta_id && beta_id != gamma_id && alpha_id != gamma_id,
                "alpha, beta, and gamma have 3 distinct primary sessions");

        // 1. Configure distinct /model & /effort on alpha, then beta, then gamma.
        desktop.type_and_submit(alpha, "/model m-alpha low");
        require(desktop.pump_until([&] {
                    const auto* d = server.drivers().session(std::to_string(alpha_id));
                    const auto* v = desktop.transcript(alpha_id);
                    const auto* row = desktop.shell().agents_for_session(alpha_id);
                    return d && d->config.model == "m-alpha" && d->config.effort == "low" &&
                           row && row->parent_model == "m-alpha" && row->parent_effort == "low" &&
                           d->transcript.empty() && v && v->committed_entries().empty() && v->streaming_text().empty();
                }),
                "alpha /model m-alpha low applied cleanly");

        desktop.type_and_submit(beta, "/model m-beta high");
        require(desktop.pump_until([&] {
                    const auto* d = server.drivers().session(std::to_string(beta_id));
                    const auto* v = desktop.transcript(beta_id);
                    const auto* row = desktop.shell().agents_for_session(beta_id);
                    return d && d->config.model == "m-beta" && d->config.effort == "high" &&
                           row && row->parent_model == "m-beta" && row->parent_effort == "high" &&
                           d->transcript.empty() && v && v->committed_entries().empty() && v->streaming_text().empty();
                }),
                "beta /model m-beta high applied cleanly");

        desktop.type_and_submit(gamma, "/model m-gamma max");
        require(desktop.pump_until([&] {
                    const auto* d = server.drivers().session(std::to_string(gamma_id));
                    const auto* v = desktop.transcript(gamma_id);
                    const auto* row = desktop.shell().agents_for_session(gamma_id);
                    return d && d->config.model == "m-gamma" && d->config.effort == "max" &&
                           row && row->parent_model == "m-gamma" && row->parent_effort == "max" &&
                           d->transcript.empty() && v && v->committed_entries().empty() && v->streaming_text().empty();
                }),
                "gamma /model m-gamma max applied cleanly");

        // Verify changing beta and gamma never mutated alpha's config or emitted notices into alpha's transcript.
        const auto* alpha_drv = server.drivers().session(std::to_string(alpha_id));
        const auto* alpha_tx = desktop.transcript(alpha_id);
        require(alpha_drv && alpha_drv->config.model == "m-alpha" && alpha_drv->config.effort == "low" &&
                    alpha_drv->transcript.empty() &&
                    alpha_tx && alpha_tx->committed_entries().empty() && alpha_tx->streaming_text().empty(),
                "alpha config and transcript completely isolated from beta and gamma changes");
        require(alpha_sends == 0 && beta_sends == 0 && gamma_sends == 0 &&
                    host.spawned_specs().empty(),
                "slash config commands spawned zero drivers");

        // 2. Complete Turn 1 on all 3 AIs -> each retains its own exact model/effort + transcript.
        desktop.type_and_submit(alpha, kAlphaPrompt);
        desktop.type_and_submit(beta, kBetaPrompt);
        desktop.type_and_submit(gamma, kGammaPrompt);
        require(alpha_sends == 1 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 3,
                "each AI launched its own mock driver once");

        const auto* a1 = wait_for_stream(desktop, alpha_id);
        const auto* b1 = wait_for_stream(desktop, beta_id);
        const auto* g1 = wait_for_stream(desktop, gamma_id);
        require(a1 && is_visible_stream_prefix(a1->streaming_text(), kAlphaPartial) &&
                    b1 && is_visible_stream_prefix(b1->streaming_text(), kBetaPartial) &&
                    g1 && is_visible_stream_prefix(g1->streaming_text(), kGammaPartial),
                "all 3 AIs streamed Turn 1 replies");

        enqueue_completion(host, "alpha", kAlphaTail, kAlphaAnswer);
        enqueue_completion(host, "beta", kBetaTail, kBetaAnswer);
        enqueue_completion(host, "gamma", kGammaTail, kGammaAnswer);
        desktop.pump();
        desktop.verify_render_clean();

        require_config_and_transcript(server, desktop, alpha_id, "m-alpha", "low",
                                      kAlphaPrompt, kAlphaAnswer, "alpha config + transcript exact");
        require_config_and_transcript(server, desktop, beta_id, "m-beta", "high",
                                      kBetaPrompt, kBetaAnswer, "beta config + transcript exact");
        require_config_and_transcript(server, desktop, gamma_id, "m-gamma", "max",
                                      kGammaPrompt, kGammaAnswer, "gamma config + transcript exact");
    }

    // 3. Full server + desktop reopen -> all 3 distinct configs and transcripts persist verbatim, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id &&
                    desktop.tab("beta").session_id == beta_id &&
                    desktop.tab("gamma").session_id == gamma_id,
                "reopened roster retained all 3 AI session identities");
        require_config_and_transcript(server, desktop, alpha_id, "m-alpha", "low",
                                      kAlphaPrompt, kAlphaAnswer, "reopened alpha config + transcript verbatim");
        require_config_and_transcript(server, desktop, beta_id, "m-beta", "high",
                                      kBetaPrompt, kBetaAnswer, "reopened beta config + transcript verbatim");
        require_config_and_transcript(server, desktop, gamma_id, "m-gamma", "max",
                                      kGammaPrompt, kGammaAnswer, "reopened gamma config + transcript verbatim");
        require(alpha_sends == 1 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 3,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_multi_ai_config_isolation(argv[1]);
        std::cout << "desktop 3-AI /model & /effort config isolation, turns, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
