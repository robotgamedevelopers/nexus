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

constexpr char kAlphaPrompt1[] = "Alpha turn 1 that will crash.";
constexpr char kAlphaPartial1[] = "Alpha partial ";

constexpr char kBetaPrompt1[] = "Beta turn 1 isolated from alpha crash.";
constexpr char kBetaPartial1[] = "Beta streaming ";
constexpr char kBetaTail1[] = "unaffected.";
constexpr char kBetaAnswer1[] = "Beta streaming unaffected.";

constexpr char kGammaPrompt1[] = "Gamma turn 1 isolated from alpha crash.";
constexpr char kGammaPartial1[] = "Gamma streaming ";
constexpr char kGammaTail1[] = "unaffected.";
constexpr char kGammaAnswer1[] = "Gamma streaming unaffected.";

constexpr char kAlphaPrompt2[] = "Alpha recovery turn 2.";
constexpr char kAlphaPartial2[] = "Alpha recovered ";
constexpr char kAlphaTail2[] = "cleanly.";
constexpr char kAlphaAnswer2[] = "Alpha recovered cleanly.";

void require_single_settled_turn(const Desktop& desktop,
                                 std::uint64_t sid,
                                 std::string_view prompt,
                                 std::string_view answer,
                                 const char* context) {
    const auto* view = desktop.transcript(sid);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == answer,
            context);
}

void require_alpha_recovered_transcript(const Desktop& desktop,
                                        std::uint64_t alpha_id,
                                        const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() >= 3 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kAlphaPrompt1 &&
                entries[entries.size() - 2].kind == window::TranscriptEntryKind::Person &&
                entries[entries.size() - 2].text == kAlphaPrompt2 &&
                entries.back().kind == window::TranscriptEntryKind::Ai &&
                entries.back().closed && entries.back().text == kAlphaAnswer2,
            context);
}

void test_desktop_fault_isolation(const char* repo_root) {
    Scratch state("nexus-fault-iso");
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
        if (seat == "alpha" && line.find(kAlphaPrompt1) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fi-a1"}}})",
                make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "alpha" && line.find(kAlphaPrompt2) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fi-a2"}}})",
                make_text_delta(kAlphaPartial2),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt1) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fi-b1"}}})",
                make_text_delta(kBetaPartial1),
            };
        }
        if (seat == "gamma" && line.find(kGammaPrompt1) != std::string_view::npos) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fi-g1"}}})",
                make_text_delta(kGammaPartial1),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7fc";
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

        // 1. Start Turn 1 simultaneously on all 3 AIs; leave user viewing beta.
        desktop.type_and_submit(alpha, kAlphaPrompt1);
        const auto* a1 = wait_for_stream(desktop, alpha_id);
        require(a1 && is_visible_stream_prefix(a1->streaming_text(), kAlphaPartial1),
                "alpha Turn 1 streaming");

        desktop.type_and_submit(gamma, kGammaPrompt1);
        const auto* g1 = wait_for_stream(desktop, gamma_id);
        require(g1 && is_visible_stream_prefix(g1->streaming_text(), kGammaPartial1),
                "gamma Turn 1 streaming");

        desktop.type_and_submit(beta, kBetaPrompt1);
        const auto* b1 = wait_for_stream(desktop, beta_id);
        require(b1 && is_visible_stream_prefix(b1->streaming_text(), kBetaPartial1),
                "beta Turn 1 streaming");
        require(alpha_sends == 1 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 3,
                "all 3 AIs launched independently");
        require(desktop.selected_session() == beta_id, "user is viewing beta tab");

        // 2. Crash ONLY alpha mid-stream (exit 137) while user is viewing beta.
        host.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return st != nullptr && st->driver_down && st->has_terminal_error &&
                           st->last_exit_status.value_or(0) == 137;
                }),
                "alpha transitioned to driver_down + has_terminal_error (exit 137)");

        require(desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Red,
                "alpha cursor reflects down/red fault state");
        require(desktop.selected_session() == beta_id,
                "alpha crash did not steal focus from beta");

        // Verify zero error bleed to beta or gamma, and both remain open & streaming.
        const auto* beta_status = desktop.shell().session_status_for(beta_id);
        require(!beta_status || (!beta_status->driver_down && !beta_status->has_terminal_error),
                "beta has zero error bleed from alpha crash");
        const auto* gamma_status = desktop.shell().session_status_for(gamma_id);
        require(!gamma_status || (!gamma_status->driver_down && !gamma_status->has_terminal_error),
                "gamma has zero error bleed from alpha crash");
        const auto* b_still = desktop.transcript(beta_id);
        const auto* g_still = desktop.transcript(gamma_id);
        require(b_still && is_visible_stream_prefix(b_still->streaming_text(), kBetaPartial1),
                "beta continued streaming unaffected after alpha crash");
        require(g_still && is_visible_stream_prefix(g_still->streaming_text(), kGammaPartial1),
                "gamma continued streaming unaffected after alpha crash");
        desktop.verify_render_clean();

        // Complete beta and gamma cleanly while alpha is down.
        enqueue_completion(host, "beta", kBetaTail1, kBetaAnswer1);
        enqueue_completion(host, "gamma", kGammaTail1, kGammaAnswer1);
        desktop.pump();
        require_single_settled_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                                    "beta settled cleanly while alpha was crashed");
        require_single_settled_turn(desktop, gamma_id, kGammaPrompt1, kGammaAnswer1,
                                    "gamma settled cleanly while alpha was crashed");
        require(desktop.selected_session() == beta_id,
                "focus stayed on beta through completion");

        // 3. Switch to alpha, verify error state persists, submit recovery Turn 2 (driver spawn #4).
        desktop.select(alpha);
        desktop.verify_render_clean();
        const auto* alpha_err = desktop.shell().session_status_for(alpha_id);
        require(alpha_err != nullptr && alpha_err->driver_down && alpha_err->has_terminal_error,
                "alpha tab displays terminal error state before recovery");

        desktop.type_and_submit(alpha, kAlphaPrompt2);
        require(alpha_sends == 2 && host.spawned_specs().size() == 4,
                "recovery Turn 2 on alpha spawned fresh driver #4");
        const auto* a2 = wait_for_stream(desktop, alpha_id);
        require(a2 && is_visible_stream_prefix(a2->streaming_text(), kAlphaPartial2),
                "alpha recovery Turn 2 streamed cleanly");
        enqueue_completion(host, "alpha", kAlphaTail2, kAlphaAnswer2);
        desktop.pump();
        desktop.verify_render_clean();

        const auto* alpha_recovered = desktop.shell().session_status_for(alpha_id);
        require(alpha_recovered != nullptr && !alpha_recovered->driver_down &&
                    !alpha_recovered->has_terminal_error,
                "alpha recovery Turn 2 cleared driver_down and terminal error state");
        require_alpha_recovered_transcript(desktop, alpha_id,
                                           "alpha transcript holds Turn 1 + recovery Turn 2");
        require_single_settled_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                                    "beta stayed intact after alpha recovery");
        require_single_settled_turn(desktop, gamma_id, kGammaPrompt1, kGammaAnswer1,
                                    "gamma stayed intact after alpha recovery");
    }

    // 4. Full server + desktop reopen -> all 3 AIs persist verbatim with zero replay.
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
        require_alpha_recovered_transcript(desktop, alpha_id,
                                           "reopened alpha transcript persisted verbatim");
        require_single_settled_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                                    "reopened beta transcript persisted verbatim");
        require_single_settled_turn(desktop, gamma_id, kGammaPrompt1, kGammaAnswer1,
                                    "reopened gamma transcript persisted verbatim");
        require(alpha_sends == 2 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 4,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_fault_isolation(argv[1]);
        std::cout << "desktop 3-AI fault isolation, alpha exit-137 recovery, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
