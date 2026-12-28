#include "app/drivers/json.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kAlphaProtoPrompt[] = "Alpha prompt triggering Protocol error.";
constexpr char kAlphaRatePrompt[] = "Alpha prompt triggering RateLimit error.";
constexpr char kAlphaOtherPrompt[] = "Alpha prompt triggering Other error.";
constexpr char kAlphaRecoverPrompt[] = "Alpha recovery turn after error matrix.";
constexpr char kAlphaRecoverAnswer[] = "Alpha recovered cleanly after error matrix.";

constexpr char kBetaHarnessPrompt[] = "Beta prompt triggering Harness error.";

constexpr char kProtoCause[] = "Malformed vendor frame on alpha.";
constexpr char kOtherCause[] = "Transient unexpected driver error on alpha.";
constexpr char kHarnessCause[] = "Harness backend failed turn on beta.";

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::string make_proto_error(std::uint64_t turn, drivers::proto::ErrorCode code, std::string cause) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = code;
    er.cause = std::move(cause);
    return drivers::proto::encode_driver_message(er);
}

void test_error_code_matrix_isolation_and_reopen(const char* repo_root) {
    Scratch state("nexus-errcodes");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    unsigned alpha_claude_sends = 0;
    std::vector<std::string> beta_claude_prompts;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue frame;
        require(drivers::parse_json(line, frame).is_ok(), "decode the outgoing driver frame");
        if (frame.get_str("type") == "user") {
            const auto* message = frame.get("message");
            const auto content = message ? message->get_str("content") : std::nullopt;
            require(content.has_value(), "decode the outgoing Claude prompt");
            if (seat == "alpha") ++alpha_claude_sends;
            if (seat == "beta") beta_claude_prompts.push_back(*content);
            return {};
        }
        if (frame.get_str("kind") != "send") return {};
        const auto prompt = frame.get_str("prompt");
        require(prompt.has_value(), "decode the outgoing Mock prompt");
        if (seat == "alpha") {
            if (ends_with(*prompt, kAlphaProtoPrompt)) {
                ++alpha_sends;
                return {make_proto_error(1, drivers::proto::ErrorCode::Protocol, kProtoCause)};
            }
            if (ends_with(*prompt, kAlphaRatePrompt)) {
                ++alpha_sends;
                return {make_proto_error(2, drivers::proto::ErrorCode::RateLimit, "Rate limit hit")};
            }
            if (ends_with(*prompt, kAlphaOtherPrompt)) {
                ++alpha_sends;
                return {make_proto_error(3, drivers::proto::ErrorCode::Other, kOtherCause)};
            }
            if (ends_with(*prompt, kAlphaRecoverPrompt)) {
                ++alpha_sends;
                drivers::proto::Text txt;
                txt.turn = 4;
                txt.delta = kAlphaRecoverAnswer;
                drivers::proto::Done done;
                done.turn = 4;
                done.outcome = drivers::proto::Outcome::Ok;
                return {
                    drivers::proto::encode_driver_message(txt),
                    drivers::proto::encode_driver_message(done),
                };
            }
        }
        if (seat == "beta" && ends_with(*prompt, kBetaHarnessPrompt)) {
            ++beta_sends;
            return {make_proto_error(1, drivers::proto::ErrorCode::Harness, kHarnessCause)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80e";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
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

        // Switch both sessions to Harness::Mock so they accept arbitrary proto::Error codes directly.
        for (const std::string& sid : {alpha_sid, beta_sid}) {
            const auto* snap = server.drivers().session(sid);
            require(snap != nullptr, "driver session exists");
            auto cfg = snap->config;
            cfg.harness = drivers::Harness::Mock;
            require(server.drivers().create_or_update_session(std::move(cfg)).is_ok(),
                    "switch session harness to Mock");
        }

        // 1. Alpha: Protocol -> RateLimit -> Other sequentially, verifying exact code/message + banner + zero bleed.
        auto expect_alpha_error = [&](std::string_view prompt, unsigned expected_sends,
                                      std::string_view expected_code, std::string_view expected_msg,
                                      const char* label) {
            desktop.type_and_submit(alpha, prompt);
            require(desktop.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* st = desktop.shell().session_status_for(alpha_id);
                        return alpha_sends == expected_sends && drv && drv->open_turn == 0 &&
                               drv->last_turn_errored && drv->last_error_code == expected_code &&
                               drv->last_error_message == expected_msg &&
                               st && st->has_terminal_error && st->error_code == expected_code &&
                               st->error_message == expected_msg;
                    }),
                    label);
            const auto banner = desktop.shell().active_session_status_banner();
            require(banner.has_value() && banner->active && !banner->summary.empty(), label);
            const auto* beta_st = desktop.shell().session_status_for(beta_id);
            require(!beta_st || !beta_st->has_terminal_error,
                    "alpha error did not bleed onto beta");
            desktop.verify_render_clean();
        };

        expect_alpha_error(kAlphaProtoPrompt, 1u, "protocol", kProtoCause,
                           "alpha Protocol error surfaced cleanly");
        expect_alpha_error(kAlphaRatePrompt, 2u, "rate-limit", "Provider rate limit reached.",
                           "alpha RateLimit error surfaced cleanly");
        expect_alpha_error(kAlphaOtherPrompt, 3u, "other", kOtherCause,
                           "alpha Other error surfaced cleanly");

        // 2. Beta: Harness error -> isolated on beta with exact code/message + visible banner.
        desktop.type_and_submit(beta, kBetaHarnessPrompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* st = desktop.shell().session_status_for(beta_id);
                    return beta_sends == 1u && drv && drv->open_turn == 0 &&
                           drv->last_turn_errored && drv->last_error_code == "driver_turn_failed" &&
                           drv->last_error_message == kHarnessCause &&
                           st && st->has_terminal_error && st->error_code == "driver_turn_failed" &&
                           st->error_message == kHarnessCause;
                }),
                "beta Harness error surfaced cleanly");
        const auto beta_banner = desktop.shell().active_session_status_banner();
        require(beta_banner.has_value() && beta_banner->active && !beta_banner->summary.empty(),
                "beta Harness error exposed visible banner");
        desktop.verify_render_clean();

        // 3. Recover alpha with a clean Turn 4 while leaving beta in Harness error state.
        desktop.type_and_submit(alpha, kAlphaRecoverPrompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return alpha_sends == 4u && drv && drv->open_turn == 0 && !drv->last_turn_errored &&
                           st && !st->has_terminal_error &&
                           view && view->streaming_text().empty() &&
                           !view->committed_entries().empty() &&
                           view->committed_entries().back().text == kAlphaRecoverAnswer;
                }),
                "alpha recovered cleanly and cleared terminal error");
        // Beta must STILL hold its Harness error untouched.
        const auto* beta_still_err = desktop.shell().session_status_for(beta_id);
        require(beta_still_err && beta_still_err->has_terminal_error &&
                    beta_still_err->error_code == "driver_turn_failed" &&
                    beta_still_err->error_message == kHarnessCause,
                "alpha recovery did not clear beta Harness error");
        desktop.verify_render_clean();

        // Restore Claude harness on both before server reopen so roster validation matches accounts.json.
        for (const std::string& sid : {alpha_sid, beta_sid}) {
            const auto* snap = server.drivers().session(sid);
            auto cfg = snap->config;
            cfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(cfg)).is_ok(),
                    "restore Claude harness before reopen");
        }
    }

    // 4. Full server + desktop reopen: alpha stays healthy/recovered, beta goes on by itself, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");

        desktop.select(alpha);
        const auto* a_drv = server.drivers().session(alpha_sid);
        const auto* a_st = desktop.shell().session_status_for(alpha_id);
        const auto* a_view = desktop.transcript(alpha_id);
        require(a_drv && !a_drv->last_turn_errored && (!a_st || !a_st->has_terminal_error) &&
                    a_view && !a_view->committed_entries().empty() &&
                    a_view->committed_entries().back().text == kAlphaRecoverAnswer,
                "reopened alpha stayed non-errored with recovered answer");
        desktop.verify_render_clean();

        desktop.select(beta);
        // The server ended while beta's recovery was owed: the next one tells it to go on (v1 supervisor.cpp:171-192).
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* b_drv = server.drivers().session(beta_sid);
                    const auto* b_st = desktop.shell().session_status_for(beta_id);
                    return b_drv && b_drv->open_turn == 2 && b_drv->open_turn_is_wake && !b_drv->last_turn_errored &&
                           b_st && !b_st->has_terminal_error;
                }),
                "reopened beta was told to go on and its Harness error is cleared");
        desktop.verify_render_clean();

        require(alpha_sends == 4u && beta_sends == 1u,
                "each original Mock prompt was sent once");
        require(alpha_claude_sends == 0 && beta_claude_prompts.size() == 1,
                "reopen sent only one Claude prompt, to beta");
        std::string_view recovery_prompt = beta_claude_prompts.front();
        // A fresh harness may receive the old transcript as context ahead of the current recovery prompt.
        constexpr std::string_view kSummaryEnd = "[nexus: the person's prompt follows.]\n\n";
        if (const auto summary_end = recovery_prompt.find(kSummaryEnd); summary_end != std::string_view::npos) {
            recovery_prompt.remove_prefix(summary_end + kSummaryEnd.size());
        }
        require(ends_with(recovery_prompt, "The session was interrupted. Please continue") &&
                    recovery_prompt.find(kBetaHarnessPrompt) == std::string_view::npos,
                "beta received the recovery wake without replaying its old prompt");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_error_code_matrix_isolation_and_reopen(argv[1]);
        std::cout << "desktop proto::Error code matrix, isolation and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
