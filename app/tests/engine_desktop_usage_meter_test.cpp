#include "desktop_test_harness.h"

#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kAlphaT1Prompt[] = "Alpha turn 1 with usage metrics.";
constexpr char kAlphaT1Partial[] = "Alpha T1 ";
constexpr char kAlphaT1Suffix[] = "done.";
constexpr char kAlphaT1Answer[] = "Alpha T1 done.";

constexpr char kAlphaT2Prompt[] = "Alpha turn 2 with higher cumulative usage.";
constexpr char kAlphaT2Partial[] = "Alpha T2 ";
constexpr char kAlphaT2Suffix[] = "done.";
constexpr char kAlphaT2Answer[] = "Alpha T2 done.";

constexpr char kBetaT1Prompt[] = "Beta turn 1 with independent usage.";
constexpr char kBetaT1Partial[] = "Beta T1 ";
constexpr char kBetaT1Suffix[] = "done.";
constexpr char kBetaT1Answer[] = "Beta T1 done.";

void require_clean_render(Desktop& desktop, std::uint64_t& anim_step, const char* label) {
    const auto frame = desktop.shell().render_active_frame(anim_step++);
    require(!frame.arena_overflow && frame.cmd_count > 0 && frame.node_count > 0, label);
}

void enqueue_completion_with_usage(PerSessionMockHost& host,
                                   const std::string& seat,
                                   std::string_view tail_delta,
                                   std::string_view full_answer,
                                   std::uint64_t input_tokens,
                                   std::uint64_t output_tokens,
                                   std::uint64_t cache_read_tokens,
                                   std::uint64_t context_used,
                                   std::uint64_t context_window,
                                   std::string_view cost_usd_literal) {
    if (!tail_delta.empty()) {
        host.enqueue_stdout(seat, make_text_delta(tail_delta));
    }
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat,
        std::string(R"({"type":"result","subtype":"success","is_error":false,"total_cost_usd":)") +
            std::string(cost_usd_literal) +
            R"(,"context_used":)" + std::to_string(context_used) +
            R"(,"context_window":)" + std::to_string(context_window) +
            R"(,"usage":{"input_tokens":)" + std::to_string(input_tokens) +
            R"(,"output_tokens":)" + std::to_string(output_tokens) +
            R"(,"cache_read_input_tokens":)" + std::to_string(cache_read_tokens) +
            R"(},"result":")" + std::string(full_answer) + R"("})");
}

bool approx_eq(double a, double b) {
    return std::fabs(a - b) < 1e-6;
}

void test_usage_meter_accounting_and_reopen(const char* repo_root) {
    Scratch state("nexus-umeter");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaT1Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"um-a1"}}})",
                make_text_delta(kAlphaT1Partial),
            };
        }
        if (seat == "alpha" && line.find(kAlphaT2Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"um-a2"}}})",
                make_text_delta(kAlphaT2Partial),
            };
        }
        if (seat == "beta" && line.find(kBetaT1Prompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"um-b1"}}})",
                make_text_delta(kBetaT1Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b806";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t anim_step = 1;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // 1. Initial clean state: zero usage meter on both AIs.
        desktop.select(alpha);
        require(!server.drivers().session(alpha_sid)->meter.has_value() &&
                    !server.drivers().session(beta_sid)->meter.has_value(),
                "both sessions start without usage meter");
        require_clean_render(desktop, anim_step, "initial render succeeded");

        // 2. Alpha Turn 1 with distinct token counts and cost.
        desktop.type_and_submit(alpha, kAlphaT1Prompt);
        const auto* a1_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_sends == 1 && a1_stream &&
                    is_visible_stream_prefix(a1_stream->streaming_text(), kAlphaT1Partial),
                "alpha turn 1 streamed cleanly");
        enqueue_completion_with_usage(host, "alpha", kAlphaT1Suffix, kAlphaT1Answer,
                                      1000, 250, 400, 1650, 200000, "0.0125");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->meter.has_value() &&
                           view && view->streaming_text().empty() && view->committed_entries().size() == 2;
                }),
                "alpha turn 1 settled with usage meter");
        {
            const auto& m = *server.drivers().session(alpha_sid)->meter;
            require(m.tokens.has_value() && m.tokens->input == 1000 && m.tokens->output == 250 &&
                        m.tokens->cached_read == 400 && m.context_used == 1650 &&
                        m.context_window == 200000 && m.cost_usd.has_value() &&
                        approx_eq(*m.cost_usd, 0.0125),
                    "alpha turn 1 recorded exact tokens, context and cost");
            require(!server.drivers().session(beta_sid)->meter.has_value(),
                    "alpha usage did not bleed onto beta");
        }
        require_clean_render(desktop, anim_step, "post-alpha-t1 render succeeded");

        // Alpha Turn 2 with higher cumulative usage + /usage check through desktop composer.
        desktop.type_and_submit(alpha, kAlphaT2Prompt);
        const auto* a2_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_sends == 2 && a2_stream &&
                    is_visible_stream_prefix(a2_stream->streaming_text(), kAlphaT2Partial),
                "alpha turn 2 streamed cleanly");
        enqueue_completion_with_usage(host, "alpha", kAlphaT2Suffix, kAlphaT2Answer,
                                      2400, 600, 900, 3900, 200000, "0.0350");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->meter.has_value() &&
                           drv->meter->tokens.has_value() && drv->meter->tokens->input == 2400 &&
                           view && view->streaming_text().empty() && view->committed_entries().size() == 4;
                }),
                "alpha turn 2 settled with updated usage meter");
        {
            const auto& m = *server.drivers().session(alpha_sid)->meter;
            require(m.tokens->input == 2400 && m.tokens->output == 600 &&
                        m.tokens->cached_read == 900 && m.context_used == 3900 &&
                        m.cost_usd.has_value() && approx_eq(*m.cost_usd, 0.0350),
                    "alpha turn 2 recorded exact updated tokens, context and cost");
            require(!server.drivers().session(beta_sid)->meter.has_value(),
                    "alpha turn 2 usage did not bleed onto beta");
        }
        // This fixture reports tokens and cost only. Wait for the following
        // /info notice to prove /usage was processed without adding a card.
        desktop.type_and_submit(alpha, "/usage");
        desktop.type_and_submit(alpha, "/info");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->committed_entries().size() == 5 &&
                           view->committed_entries().back().kind == window::TranscriptEntryKind::Notice &&
                           view->committed_entries().back().text.find("**Session info**") != std::string::npos;
                }),
                "alpha token-only meter produced no usage card");
        require_clean_render(desktop, anim_step, "post-alpha-usage render succeeded");

        // 3. Beta Turn 1 with independent usage + tab switch render verification.
        desktop.type_and_submit(beta, kBetaT1Prompt);
        const auto* b1_stream = wait_for_stream(desktop, beta_id);
        require(beta_sends == 1 && b1_stream &&
                    is_visible_stream_prefix(b1_stream->streaming_text(), kBetaT1Partial),
                "beta turn 1 streamed cleanly");
        enqueue_completion_with_usage(host, "beta", kBetaT1Suffix, kBetaT1Answer,
                                      500, 120, 80, 700, 200000, "0.0042");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    return drv && drv->open_turn == 0 && drv->meter.has_value() &&
                           view && view->streaming_text().empty() && view->committed_entries().size() == 2;
                }),
                "beta turn 1 settled with independent usage meter");
        {
            const auto& bm = *server.drivers().session(beta_sid)->meter;
            const auto& am = *server.drivers().session(alpha_sid)->meter;
            require(bm.tokens.has_value() && bm.tokens->input == 500 && bm.tokens->output == 120 &&
                        bm.tokens->cached_read == 80 && bm.context_used == 700 &&
                        bm.cost_usd.has_value() && approx_eq(*bm.cost_usd, 0.0042),
                    "beta turn 1 recorded exact independent tokens and cost");
            require(am.tokens->input == 2400 && am.tokens->output == 600 &&
                        am.tokens->cached_read == 900 && approx_eq(*am.cost_usd, 0.0350),
                    "beta usage did not mutate alpha meter");
        }
        // This fixture reports tokens and cost only. Wait for the following
        // /info notice to prove /usage was processed without adding a card.
        desktop.type_and_submit(beta, "/usage");
        desktop.type_and_submit(beta, "/info");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(beta_id);
                    return view && view->committed_entries().size() == 3 &&
                           view->committed_entries().back().kind == window::TranscriptEntryKind::Notice &&
                           view->committed_entries().back().text.find("**Session info**") != std::string::npos;
                }),
                "beta token-only meter produced no usage card");
        require_clean_render(desktop, anim_step, "beta tab render succeeded");
        desktop.select(alpha);
        require_clean_render(desktop, anim_step, "alpha tab render after switch succeeded");
    }

    // 4. Full server + desktop reopen: transcripts survive verbatim without double-counting or replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");

        desktop.select(alpha);
        const auto* a_view = desktop.transcript(alpha_id);
        require(a_view && a_view->streaming_text().empty() && a_view->committed_entries().size() == 5 &&
                    a_view->committed_entries()[0].text == kAlphaT1Prompt &&
                    a_view->committed_entries()[1].text == kAlphaT1Answer &&
                    a_view->committed_entries()[2].text == kAlphaT2Prompt &&
                    a_view->committed_entries()[3].text == kAlphaT2Answer &&
                    a_view->committed_entries()[4].kind == window::TranscriptEntryKind::Notice &&
                    a_view->committed_entries()[4].text.find("**Session info**") != std::string::npos,
                "reopened alpha preserved both turns and the session info notice");
        require_clean_render(desktop, anim_step, "reopened alpha render succeeded");

        desktop.select(beta);
        const auto* b_view = desktop.transcript(beta_id);
        require(b_view && b_view->streaming_text().empty() && b_view->committed_entries().size() == 3 &&
                    b_view->committed_entries()[0].text == kBetaT1Prompt &&
                    b_view->committed_entries()[1].text == kBetaT1Answer &&
                    b_view->committed_entries()[2].kind == window::TranscriptEntryKind::Notice &&
                    b_view->committed_entries()[2].text.find("**Session info**") != std::string::npos,
                "reopened beta preserved turn 1 and the session info notice");
        require_clean_render(desktop, anim_step, "reopened beta render succeeded");

        require(alpha_sends == 2 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen did not replay or double-count any turns");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_usage_meter_accounting_and_reopen(argv[1]);
        std::cout << "desktop usage meter accounting across turns, AIs and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
