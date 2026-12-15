#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kAlphaPrompt[] = "Alpha concurrent turn 1.";
constexpr char kAlphaPartial[] = "Alpha partial ";
constexpr char kAlphaSuffix[] = "settled second.";
constexpr char kAlphaAnswer[] = "Alpha partial settled second.";

constexpr char kBetaPrompt[] = "Beta concurrent turn 1.";
constexpr char kBetaPartial[] = "Beta partial ";
constexpr char kBetaSuffix[] = "settled third.";
constexpr char kBetaAnswer[] = "Beta partial settled third.";

constexpr char kGammaPrompt[] = "Gamma concurrent turn 1.";
constexpr char kGammaPartial[] = "Gamma partial ";
constexpr char kGammaSuffix[] = "settled first.";
constexpr char kGammaAnswer[] = "Gamma partial settled first.";

void require_clean_render(Desktop& desktop, std::uint64_t& anim_step, const char* label) {
    const auto frame = desktop.shell().render_active_frame(anim_step++);
    require(!frame.arena_overflow && frame.cmd_count > 0 && frame.node_count > 0, label);
}

void require_completed(const Desktop& desktop, std::uint64_t id,
                       std::string_view expected_prompt, std::string_view expected_answer,
                       const char* label) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), label);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == expected_prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
                entries[1].text == expected_answer,
            label);
}

void test_three_ai_simultaneous_and_out_of_order(const char* repo_root) {
    Scratch state("nexus-3ai");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    unsigned gamma_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"3ai-a"}}})",
                make_text_delta(kAlphaPartial),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"3ai-b"}}})",
                make_text_delta(kBetaPartial),
            };
        }
        if (seat == "gamma" && line.find(kGammaPrompt) != std::string_view::npos) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"3ai-g"}}})",
                make_text_delta(kGammaPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b807";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;
    std::uint64_t anim_step = 1;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        gamma_id = gamma.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);
        const std::string gamma_sid = std::to_string(gamma_id);
        require(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
                    alpha_id != beta_id && beta_id != gamma_id && alpha_id != gamma_id,
                "alpha, beta and gamma have 3 distinct primary sessions");

        // 1. Submit Turn 1 on alpha, beta, gamma so ALL THREE stream simultaneously.
        desktop.type_and_submit(alpha, kAlphaPrompt);
        const auto* a_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_sends == 1 && a_stream &&
                    is_visible_stream_prefix(a_stream->streaming_text(), kAlphaPartial),
                "alpha streaming partial text");

        desktop.type_and_submit(beta, kBetaPrompt);
        const auto* b_stream = wait_for_stream(desktop, beta_id);
        require(beta_sends == 1 && b_stream &&
                    is_visible_stream_prefix(b_stream->streaming_text(), kBetaPartial),
                "beta streaming partial text while alpha stays open");

        desktop.type_and_submit(gamma, kGammaPrompt);
        const auto* g_stream = wait_for_stream(desktop, gamma_id);
        require(gamma_sends == 1 && g_stream &&
                    is_visible_stream_prefix(g_stream->streaming_text(), kGammaPartial),
                "gamma streaming partial text while alpha and beta stay open");

        require(desktop.pump_until([&] {
                    const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                    const auto g_cs = desktop.shell().cursor_for_session(gamma_id).state();
                    return server.drivers().session(alpha_sid)->open_turn == 1 &&
                           server.drivers().session(beta_sid)->open_turn == 1 &&
                           server.drivers().session(gamma_sid)->open_turn == 1 &&
                           a_cs.look == sync::CursorLook::Pulse &&
                           b_cs.look == sync::CursorLook::Pulse &&
                           g_cs.look == sync::CursorLook::Pulse;
                }),
                "all 3 sessions simultaneously open with CursorLook::Pulse");
        require(host.spawned_specs().size() == 3, "exactly 3 mock drivers spawned");
        require_clean_render(desktop, anim_step, "all-3-streaming render succeeded");

        // 2. Complete strictly out-of-order: gamma -> alpha -> beta while switching tabs mid-flight.
        // Switch user focus to beta before completing gamma in background.
        desktop.select(beta);
        enqueue_completion(host, "gamma", kGammaSuffix, kGammaAnswer);
        require(desktop.pump_until([&] {
                    const auto g_cs = desktop.shell().cursor_for_session(gamma_id).state();
                    const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* gv = desktop.transcript(gamma_id);
                    return gv && gv->streaming_text().empty() && gv->committed_entries().size() == 2 &&
                           g_cs.look == sync::CursorLook::Grey &&
                           a_cs.look == sync::CursorLook::Pulse &&
                           b_cs.look == sync::CursorLook::Pulse;
                }),
                "gamma settled first (Pulse -> Grey) while alpha and beta remained Pulse");
        require(desktop.shell().focused_composer_session() == beta_id,
                "background gamma completion did not steal focus from beta");
        require_completed(desktop, gamma_id, kGammaPrompt, kGammaAnswer, "gamma transcript exact");
        require_clean_render(desktop, anim_step, "post-gamma render succeeded");

        // Switch user focus to gamma before completing alpha in background.
        desktop.select(gamma);
        enqueue_completion(host, "alpha", kAlphaSuffix, kAlphaAnswer);
        require(desktop.pump_until([&] {
                    const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* av = desktop.transcript(alpha_id);
                    return av && av->streaming_text().empty() && av->committed_entries().size() == 2 &&
                           a_cs.look == sync::CursorLook::Grey &&
                           b_cs.look == sync::CursorLook::Pulse;
                }),
                "alpha settled second (Pulse -> Grey) while beta remained Pulse");
        require(desktop.shell().focused_composer_session() == gamma_id,
                "background alpha completion did not steal focus from gamma");
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer, "alpha transcript exact");
        require_clean_render(desktop, anim_step, "post-alpha render succeeded");

        // Switch user focus to alpha before completing beta last in background.
        desktop.select(alpha);
        enqueue_completion(host, "beta", kBetaSuffix, kBetaAnswer);
        require(desktop.pump_until([&] {
                    const auto b_cs = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* bv = desktop.transcript(beta_id);
                    return bv && bv->streaming_text().empty() && bv->committed_entries().size() == 2 &&
                           b_cs.look == sync::CursorLook::Grey;
                }),
                "beta settled third (Pulse -> Grey)");
        require(desktop.shell().focused_composer_session() == alpha_id,
                "background beta completion did not steal focus from alpha");
        require_completed(desktop, beta_id, kBetaPrompt, kBetaAnswer, "beta transcript exact");
        require_clean_render(desktop, anim_step, "all-3-settled render succeeded");
    }

    // 3. Full server + desktop reopen: all 3 transcripts survive verbatim with zero duplicates/replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id && gamma.session_id == gamma_id,
                "reopened roster retained all 3 session identities");

        desktop.select(alpha);
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer, "reopened alpha preserved");
        require_clean_render(desktop, anim_step, "reopened alpha render succeeded");

        desktop.select(beta);
        require_completed(desktop, beta_id, kBetaPrompt, kBetaAnswer, "reopened beta preserved");
        require_clean_render(desktop, anim_step, "reopened beta render succeeded");

        desktop.select(gamma);
        require_completed(desktop, gamma_id, kGammaPrompt, kGammaAnswer, "reopened gamma preserved");
        require_clean_render(desktop, anim_step, "reopened gamma render succeeded");

        require(alpha_sends == 1 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 3,
                "reopen did not replay any of the 3 concurrent turns");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_three_ai_simultaneous_and_out_of_order(argv[1]);
        std::cout << "desktop 3-AI simultaneous streaming and out-of-order completion: 3/3 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
