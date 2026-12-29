#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kAlphaTurn1Prompt[] = "Alpha Turn 1: hits UsageLimit on acct-shared.";
constexpr char kAlphaTurn1Partial[] = "Alpha Turn 1 partial ";
constexpr char kAlphaWakeReply[] = "Alpha automated wake after acct-shared credits restored.";
constexpr char kAlphaTurn2Prompt[] = "Alpha recovery turn after shared account clear.";
constexpr char kAlphaTurn2Partial[] = "Alpha recovered on acct-shared ";
constexpr char kAlphaTurn2Suffix[] = "cleanly.";
constexpr char kAlphaTurn2Full[] = "Alpha recovered on acct-shared cleanly.";

constexpr char kBetaTurn1Prompt[] = "Beta Turn 1: hits UsageLimit on acct-shared.";
constexpr char kBetaTurn1Partial[] = "Beta Turn 1 partial ";
constexpr char kBetaWakeReply[] = "Beta automated wake after acct-shared credits restored.";
constexpr char kBetaTurn2Prompt[] = "Beta recovery turn after shared account clear.";
constexpr char kBetaTurn2Partial[] = "Beta recovered on acct-shared ";
constexpr char kBetaTurn2Suffix[] = "cleanly.";
constexpr char kBetaTurn2Full[] = "Beta recovered on acct-shared cleanly.";

constexpr char kGammaTurn1Prompt[] = "Gamma Turn 1: runs unaffected on acct-other.";
constexpr char kGammaTurn1Partial[] = "Gamma on acct-other unaffected ";
constexpr char kGammaTurn1Suffix[] = "and settled.";
constexpr char kGammaTurn1Full[] = "Gamma on acct-other unaffected and settled.";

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

void test_shared_account_credits_fanout_and_reopen(const char* repo_root) {
    Scratch state("nexus-shacct");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-shared"],"admin":true},{"name":"beta","accounts":["acct-shared"],"admin":true},{"name":"gamma","accounts":["acct-other"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-shared","provider":"claude","billing":"subscription"},{"name":"acct-other","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_wake_sends = 0;
    unsigned alpha_t2_sends = 0;
    unsigned beta_t1_sends = 0;
    unsigned beta_wake_sends = 0;
    unsigned beta_t2_sends = 0;
    unsigned gamma_t1_sends = 0;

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
                return {make_mock_text(2, kAlphaWakeReply), make_mock_done(2)};
            }
            if (!goes_on && line.find(kAlphaTurn2Prompt) != std::string_view::npos) {
                ++alpha_t2_sends;
                const std::uint64_t turn = (alpha_wake_sends > 0) ? 3u : 2u;
                return {make_mock_text(turn, kAlphaTurn2Partial)};
            }
        }
        if (seat == "beta") {
            if (!goes_on && line.find(kBetaTurn1Prompt) != std::string_view::npos) {
                ++beta_t1_sends;
                return {make_mock_text(1, kBetaTurn1Partial)};
            }
            if (goes_on) {
                ++beta_wake_sends;
                return {make_mock_text(2, kBetaWakeReply), make_mock_done(2)};
            }
            if (!goes_on && line.find(kBetaTurn2Prompt) != std::string_view::npos) {
                ++beta_t2_sends;
                const std::uint64_t turn = (beta_wake_sends > 0) ? 3u : 2u;
                return {make_mock_text(turn, kBetaTurn2Partial)};
            }
        }
        if (seat == "gamma" && !goes_on && line.find(kGammaTurn1Prompt) != std::string_view::npos) {
            ++gamma_t1_sends;
            return {make_mock_text(1, kGammaTurn1Partial)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82e";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;
    std::vector<std::string> alpha_settled;
    std::vector<std::string> beta_settled;
    std::vector<std::string> gamma_settled;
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
                    alpha_id != beta_id && alpha_id != gamma_id && beta_id != gamma_id,
                "alpha, beta, and gamma have distinct primary sessions");

        for (const std::string& sid : {alpha_sid, beta_sid, gamma_sid}) {
            const auto* snap = server.drivers().session(sid);
            require(snap != nullptr, "driver session exists");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Mock;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "switch session harness to Mock");
        }

        // Phase 1: alpha and beta (both on acct-shared) hit UsageLimit -> both held, CreditsBook records acct-shared.
        const std::uint64_t reset_s = clock.now_ms() / 1000ULL + 3'600ULL;
        desktop.select(alpha);
        desktop.type_and_submit(alpha, kAlphaTurn1Prompt);
        require(wait_for_stream(desktop, alpha_id) != nullptr && alpha_t1_sends == 1u,
                "alpha Turn 1 streamed");
        // A successful reply clears sibling holds. Start both streams before
        // either limit so the explicit restoration has two held sessions.
        desktop.select(beta);
        desktop.type_and_submit(beta, kBetaTurn1Prompt);
        require(wait_for_stream(desktop, beta_id) != nullptr && beta_t1_sends == 1u,
                "beta Turn 1 streamed");
        desktop.select(alpha);
        host.enqueue_stdout("alpha", make_mock_usage_limit(1, "acct-shared exhausted on alpha", reset_s));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                           status && status->credits_out && status->driver_down && status->has_terminal_error &&
                           banner.has_value() && banner->active;
                }),
                "alpha entered credits_out + driver_down on acct-shared");
        require(drivers::CreditsBook::until(server.store(), "acct-shared", 0) == reset_s,
                "CreditsBook recorded acct-shared exhaustion");
        desktop.verify_render_clean();

        desktop.select(beta);
        host.enqueue_stdout("beta", make_mock_usage_limit(1, "acct-shared exhausted on beta", reset_s));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* status = desktop.shell().session_status_for(beta_id);
                    const auto banner = desktop.shell().session_status_banner_for(beta_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                           status && status->credits_out && status->driver_down && status->has_terminal_error &&
                           banner.has_value() && banner->active;
                }),
                "beta entered credits_out + driver_down on acct-shared");
        desktop.verify_render_clean();

        // Phase 2: Control AI gamma (on acct-other) stays completely healthy and completes Turn 1 cleanly!
        desktop.select(gamma);
        const auto* gamma_drv_before = server.drivers().session(gamma_sid);
        const auto* gamma_status_before = desktop.shell().session_status_for(gamma_id);
        require(gamma_drv_before && !gamma_drv_before->credits.out() && !gamma_drv_before->driver_down &&
                    (!gamma_status_before ||
                     (!gamma_status_before->credits_out && !gamma_status_before->driver_down &&
                      !gamma_status_before->has_terminal_error)),
                "gamma on acct-other is completely unaffected by acct-shared exhaustion");
        desktop.type_and_submit(gamma, kGammaTurn1Prompt);
        const auto* g1_stream = wait_for_stream(desktop, gamma_id);
        require(gamma_t1_sends == 1u && g1_stream &&
                    is_visible_stream_prefix(g1_stream->streaming_text(), kGammaTurn1Partial),
                "gamma Turn 1 streamed cleanly on acct-other");
        host.enqueue_stdout("gamma", make_mock_text(1, kGammaTurn1Suffix));
        host.enqueue_stdout("gamma", make_mock_done(1));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(gamma_sid);
                    const auto* view = desktop.transcript(gamma_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           desktop.shell().cursor_for_session(gamma_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kGammaTurn1Prompt &&
                           view->committed_entries()[1].text == kGammaTurn1Full;
                }),
                "gamma Turn 1 settled cleanly on acct-other");
        desktop.verify_render_clean();

        // Phase 3: Single clear_account_credits("acct-shared") fans out to recover BOTH alpha AND beta!
        require(alpha_wake_sends == 0u && beta_wake_sends == 0u &&
                    server.drivers().session(alpha_sid)->credits.out() &&
                    server.drivers().session(beta_sid)->credits.out(),
                "both sessions still held before explicit restoration");
        const auto woke = server.drivers().clear_account_credits("acct-shared", clock.now_ms());
        require(woke.size() == 2u &&
                    ((woke[0] == alpha_sid && woke[1] == beta_sid) ||
                     (woke[0] == beta_sid && woke[1] == alpha_sid)),
                "only the two sessions on the shared account resumed");
        require(drivers::CreditsBook::until(server.store(), "acct-shared", 0) == 0u,
                "CreditsBook cleared acct-shared");

        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* ad = server.drivers().session(alpha_sid);
                    const auto* bd = server.drivers().session(beta_sid);
                    const auto* as = desktop.shell().session_status_for(alpha_id);
                    const auto* bs = desktop.shell().session_status_for(beta_id);
                    return alpha_wake_sends == 1u && beta_wake_sends == 1u &&
                           ad && ad->open_turn == 0 && !ad->credits.out() && !ad->driver_down &&
                           bd && bd->open_turn == 0 && !bd->credits.out() && !bd->driver_down &&
                           as && !as->credits_out && !as->driver_down && !as->has_terminal_error &&
                           bs && !bs->credits_out && !bs->driver_down && !bs->has_terminal_error;
                }),
                "clear_account_credits(acct-shared) fanned out to recover BOTH alpha and beta");
        desktop.verify_render_clean();

        // Complete recovery Turn on alpha.
        desktop.select(alpha);
        desktop.type_and_submit(alpha, kAlphaTurn2Prompt);
        const auto* a2_stream = wait_for_stream(desktop, alpha_id);
        const std::uint64_t alpha_rec_turn = (alpha_wake_sends > 0) ? 3u : 2u;
        require(alpha_t2_sends == 1u && a2_stream &&
                    is_visible_stream_prefix(a2_stream->streaming_text(), kAlphaTurn2Partial),
                "alpha recovery turn streamed cleanly");
        host.enqueue_stdout("alpha", make_mock_text(alpha_rec_turn, kAlphaTurn2Suffix));
        host.enqueue_stdout("alpha", make_mock_done(alpha_rec_turn));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == alpha_rec_turn + 1 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "alpha recovery turn settled cleanly");
        desktop.verify_render_clean();

        // Complete recovery Turn on beta.
        desktop.select(beta);
        desktop.type_and_submit(beta, kBetaTurn2Prompt);
        const auto* b2_stream = wait_for_stream(desktop, beta_id);
        const std::uint64_t beta_rec_turn = (beta_wake_sends > 0) ? 3u : 2u;
        require(beta_t2_sends == 1u && b2_stream &&
                    is_visible_stream_prefix(b2_stream->streaming_text(), kBetaTurn2Partial),
                "beta recovery turn streamed cleanly");
        host.enqueue_stdout("beta", make_mock_text(beta_rec_turn, kBetaTurn2Suffix));
        host.enqueue_stdout("beta", make_mock_done(beta_rec_turn));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == beta_rec_turn + 1 &&
                           desktop.shell().cursor_for_session(beta_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "beta recovery turn settled cleanly");
        desktop.verify_render_clean();

        const auto* av = desktop.transcript(alpha_id);
        const auto* bv = desktop.transcript(beta_id);
        const auto* gv = desktop.transcript(gamma_id);
        require(av && bv && gv, "all 3 transcripts present");
        for (const auto& e : av->committed_entries()) alpha_settled.push_back(e.text);
        for (const auto& e : bv->committed_entries()) beta_settled.push_back(e.text);
        for (const auto& e : gv->committed_entries()) gamma_settled.push_back(e.text);
        auto has = [](const std::vector<std::string>& v, std::string_view needle) {
            for (const auto& s : v) if (s == needle) return true;
            return false;
        };
        require(has(alpha_settled, kAlphaTurn2Full) && !has(alpha_settled, kBetaTurn2Prompt) &&
                    has(beta_settled, kBetaTurn2Full) && !has(beta_settled, kAlphaTurn2Prompt) &&
                    gamma_settled.size() == 2 && gamma_settled[1] == kGammaTurn1Full,
                "all 3 transcripts strictly isolated");

        for (const std::string& sid : {alpha_sid, beta_sid, gamma_sid}) {
            const auto* snap = server.drivers().session(sid);
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "restore Claude harness before reopen");
        }
    }

    // Phase 4: Full server + desktop reopen preserves all 3 AIs verbatim with zero spawns/replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        const unsigned a_wakes = alpha_wake_sends;
        const unsigned b_wakes = beta_wake_sends;
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id && gamma.session_id == gamma_id,
                "reopen kept alpha, beta, and gamma session identities");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        auto check_entries = [&](std::uint64_t sid, const std::vector<std::string>& expected, const char* label) {
            const auto* v = desktop.transcript(sid);
            const auto* st = desktop.shell().session_status_for(sid);
            require(v && v->streaming_text().empty() && v->committed_entries().size() == expected.size() &&
                        (!st || (!st->credits_out && !st->has_terminal_error)),
                    label);
            for (std::size_t i = 0; i < expected.size(); ++i) {
                require(v->committed_entries()[i].text == expected[i], label);
            }
        };
        check_entries(alpha_id, alpha_settled, "reopen preserved alpha verbatim");
        check_entries(beta_id, beta_settled, "reopen preserved beta verbatim");
        check_entries(gamma_id, gamma_settled, "reopen preserved gamma verbatim");
        require(alpha_t1_sends == 1u && alpha_wake_sends == a_wakes && alpha_t2_sends == 1u &&
                    beta_t1_sends == 1u && beta_wake_sends == b_wakes && beta_t2_sends == 1u &&
                    gamma_t1_sends == 1u && host.spawned_specs().size() == spawns_before_reopen,
                "reopen had zero spawns and zero replay across all 3 AIs");
        desktop.verify_render_clean();
    }

    std::cout << "desktop shared-account credits fan-out: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_shared_account_credits_fanout_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
