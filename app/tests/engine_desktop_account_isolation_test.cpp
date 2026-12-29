#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kAlphaTurn1Prompt[] = "Alpha Turn 1: hits UsageLimit on acct-a.";
constexpr char kAlphaTurn1Partial[] = "Alpha Turn 1 partial ";
constexpr char kUsageLimitCause[] = "Weekly usage limit reached on acct-a.";

constexpr char kBetaTurn1Prompt[] = "Beta Turn 1: runs unaffected on acct-b.";
constexpr char kBetaTurn1Partial[] = "Beta on acct-b unaffected ";
constexpr char kBetaTurn1Suffix[] = "and settled.";
constexpr char kBetaTurn1Full[] = "Beta on acct-b unaffected and settled.";

constexpr char kAlphaWakeReply[] = "Alpha automated wake after acct-a credits restored.";

constexpr char kAlphaTurn2Prompt[] = "Alpha Turn 2: recovery after clear_account_credits(acct-a).";
constexpr char kAlphaTurn2Partial[] = "Alpha recovered on acct-a ";
constexpr char kAlphaTurn2Suffix[] = "cleanly.";
constexpr char kAlphaTurn2Full[] = "Alpha recovered on acct-a cleanly.";

std::string make_mock_text(std::uint64_t turn, std::string delta) {
    drivers::proto::Text txt;
    txt.turn = turn;
    txt.delta = std::move(delta);
    return drivers::proto::encode_driver_message(txt);
}

std::string make_mock_done(std::uint64_t turn) {
    drivers::proto::Done done;
    done.turn = turn;
    done.outcome = drivers::proto::Outcome::Ok;
    return drivers::proto::encode_driver_message(done);
}

std::string make_mock_usage_limit(std::uint64_t turn, std::string cause, std::uint64_t resets_at) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = drivers::proto::ErrorCode::UsageLimit;
    er.cause = std::move(cause);
    er.resets_at = resets_at;
    return drivers::proto::encode_driver_message(er);
}

void test_two_account_credit_isolation_and_reopen(const char* repo_root) {
    Scratch state("nexus-acctiso");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-a"],"admin":true},{"name":"beta","accounts":["acct-b"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-a","provider":"claude","billing":"subscription"},{"name":"acct-b","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_wake_sends = 0;
    unsigned alpha_t2_sends = 0;
    unsigned beta_t1_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        // What a limit cut comes back as itself (app/drivers/limit_moves.cpp), here where v1 said to go on.
        const bool goes_on = line.find("Continue the unfinished request below") != std::string_view::npos;
        if (seat == "alpha") {
            if (!goes_on && line.find(kAlphaTurn1Prompt) != std::string_view::npos) {
                ++alpha_t1_sends;
                return {make_mock_text(1, kAlphaTurn1Partial)};
            }
            if (goes_on) {
                ++alpha_wake_sends;
                return {
                    make_mock_text(2, kAlphaWakeReply),
                    make_mock_done(2),
                };
            }
            if (!goes_on && line.find(kAlphaTurn2Prompt) != std::string_view::npos) {
                ++alpha_t2_sends;
                return {make_mock_text(3, kAlphaTurn2Partial)};
            }
        }
        if (seat == "beta" && !goes_on && line.find(kBetaTurn1Prompt) != std::string_view::npos) {
            ++beta_t1_sends;
            return {make_mock_text(1, kBetaTurn1Partial)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82d";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<std::string> alpha_settled;
    std::vector<std::string> beta_settled;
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

        // Switch both sessions to Harness::Mock so we can inject proto::Error{UsageLimit} directly.
        for (const std::string& sid : {alpha_sid, beta_sid}) {
            const auto* snap = server.drivers().session(sid);
            require(snap != nullptr, "driver session exists");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Mock;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "switch session harness to Mock");
        }

        // Phase 1: Boot and submit Turn 1 on alpha (acct-a) -> inject proto::Error{UsageLimit}.
        desktop.select(alpha);
        desktop.verify_render_clean();

        desktop.type_and_submit(alpha, kAlphaTurn1Prompt);
        const auto* a1_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_t1_sends == 1u && a1_stream &&
                    is_visible_stream_prefix(a1_stream->streaming_text(), kAlphaTurn1Partial),
                "alpha Turn 1 displayed streaming prefix");
        desktop.verify_render_clean();

        const std::uint64_t reset_s = clock.now_ms() / 1000ULL + 3'600ULL;
        host.enqueue_stdout("alpha", make_mock_usage_limit(1, kUsageLimitCause, reset_s));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                           status && status->credits_out && status->driver_down && status->has_terminal_error &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "UsageLimit on alpha surfaced credits_out, driver_down, has_terminal_error, and active banner");
        desktop.verify_render_clean();

        // Phase 2: Switch to beta (acct-b) -> verify beta is completely unaffected and completes Turn 1 cleanly!
        desktop.select(beta);
        const auto* beta_drv_before = server.drivers().session(beta_sid);
        const auto* beta_status_before = desktop.shell().session_status_for(beta_id);
        require(beta_drv_before && !beta_drv_before->credits.out() && !beta_drv_before->driver_down &&
                    (!beta_status_before ||
                     (!beta_status_before->credits_out && !beta_status_before->driver_down &&
                      !beta_status_before->has_terminal_error)),
                "beta on acct-b is completely unaffected by alpha's UsageLimit on acct-a");
        desktop.verify_render_clean();

        desktop.type_and_submit(beta, kBetaTurn1Prompt);
        const auto* b1_stream = wait_for_stream(desktop, beta_id);
        require(beta_t1_sends == 1u && b1_stream &&
                    is_visible_stream_prefix(b1_stream->streaming_text(), kBetaTurn1Partial),
                "beta Turn 1 streamed cleanly while alpha is out of credits");
        desktop.verify_render_clean();

        host.enqueue_stdout("beta", make_mock_text(1, kBetaTurn1Suffix));
        host.enqueue_stdout("beta", make_mock_done(1));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    const auto* status = desktop.shell().session_status_for(beta_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           !drv->credits.out() && !drv->driver_down &&
                           (!status || (!status->credits_out && !status->has_terminal_error)) &&
                           desktop.shell().cursor_for_session(beta_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kBetaTurn1Prompt &&
                           view->committed_entries()[1].text == kBetaTurn1Full;
                }),
                "beta Turn 1 settled cleanly on acct-b");
        const auto* alpha_still_held = server.drivers().session(alpha_sid);
        require(alpha_still_held && alpha_still_held->credits.out() && alpha_still_held->driver_down &&
                    alpha_t1_sends == 1u && alpha_wake_sends == 0u && alpha_t2_sends == 0u,
                "alpha stayed credit-held with zero replay while beta ran");
        desktop.verify_render_clean();

        // Restoring the healthy account must leave the other account's hold intact.
        require(server.drivers().clear_account_credits("acct-b", clock.now_ms()).empty(),
                "clearing beta's credits woke no sessions");
        (void)server.tick_bus();
        desktop.pump();
        const auto* held = server.drivers().session(alpha_sid);
        const auto* held_status = desktop.shell().session_status_for(alpha_id);
        require(held && held->credits.out() && held->driver_down && held->queue.size() == 1u &&
                    held_status && held_status->credits_out && alpha_wake_sends == 0u,
                "alpha remained held after clearing beta's credits");

        const auto woke = server.drivers().clear_account_credits("acct-a", clock.now_ms());
        require(woke == std::vector<std::string>{alpha_sid}, "only alpha woke on credit restoration");
        desktop.select(alpha);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && !drv->credits.out() && !drv->driver_down &&
                           status && !status->credits_out && !status->driver_down && !status->has_terminal_error;
                }),
                "clear_account_credits(acct-a) cleared alpha's credit hold and settled automated wake turn");
        desktop.verify_render_clean();

        desktop.type_and_submit(alpha, kAlphaTurn2Prompt);
        const auto* a2_stream = wait_for_stream(desktop, alpha_id);
        constexpr std::uint64_t rec_turn = 3;
        require(alpha_wake_sends == 1u && alpha_t2_sends == 1u && a2_stream &&
                    is_visible_stream_prefix(a2_stream->streaming_text(), kAlphaTurn2Partial),
                "alpha recovery turn streamed cleanly after clear_account_credits(acct-a)");
        desktop.verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_text(rec_turn, kAlphaTurn2Suffix));
        host.enqueue_stdout("alpha", make_mock_done(rec_turn));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == rec_turn + 1 &&
                           !drv->credits.out() && !drv->driver_down &&
                           status && !status->credits_out && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "alpha recovery turn settled cleanly");
        desktop.verify_render_clean();

        const auto* av = desktop.transcript(alpha_id);
        const auto* bv = desktop.transcript(beta_id);
        require(av != nullptr && bv != nullptr, "both alpha and beta transcripts present");
        for (const auto& e : av->committed_entries()) alpha_settled.push_back(e.text);
        for (const auto& e : bv->committed_entries()) beta_settled.push_back(e.text);
        auto has = [](const std::vector<std::string>& v, std::string_view needle) {
            for (const auto& s : v) if (s == needle) return true;
            return false;
        };
        require(has(alpha_settled, kAlphaTurn1Prompt) && has(alpha_settled, kAlphaTurn2Prompt) &&
                    has(alpha_settled, kAlphaTurn2Full) && !has(alpha_settled, kBetaTurn1Prompt) &&
                    beta_settled.size() == 2 && beta_settled[0] == kBetaTurn1Prompt &&
                    beta_settled[1] == kBetaTurn1Full,
                "alpha and beta transcripts are strictly isolated");

        // Restore Claude harness on both before server reopen so roster validation matches accounts.json.
        for (const std::string& sid : {alpha_sid, beta_sid}) {
            const auto* snap = server.drivers().session(sid);
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "restore Claude harness before reopen");
        }
    }

    // Phase 4: Full server + desktop reopen preserves both alpha and beta verbatim with zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopen kept alpha and beta session identities");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* av = desktop.transcript(alpha_id);
        const auto* bv = desktop.transcript(beta_id);
        const auto* as = desktop.shell().session_status_for(alpha_id);
        const auto* bs = desktop.shell().session_status_for(beta_id);
        require(av && av->streaming_text().empty() && av->committed_entries().size() == alpha_settled.size() &&
                    bv && bv->streaming_text().empty() && bv->committed_entries().size() == beta_settled.size() &&
                    (!as || (!as->credits_out && !as->has_terminal_error)) &&
                    (!bs || (!bs->credits_out && !bs->has_terminal_error)),
                "reopen preserved both alpha and beta with zero credit/error flags");
        for (std::size_t i = 0; i < alpha_settled.size(); ++i) {
            require(av->committed_entries()[i].text == alpha_settled[i], "alpha entry preserved verbatim");
        }
        for (std::size_t i = 0; i < beta_settled.size(); ++i) {
            require(bv->committed_entries()[i].text == beta_settled[i], "beta entry preserved verbatim");
        }
        require(alpha_t1_sends == 1u && alpha_wake_sends == 1u &&
                    alpha_t2_sends == 1u && beta_t1_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop two-account isolation: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_two_account_credit_isolation_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
