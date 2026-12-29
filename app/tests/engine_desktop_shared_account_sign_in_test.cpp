#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kAlphaTurn1Prompt[] = "Alpha Turn 1: hits NoCredential on acct-shared.";
constexpr char kAlphaTurn1Partial[] = "Alpha Turn 1 partial ";
constexpr char kAlphaTurn2Prompt[] = "Alpha recovery turn after shared account sign-in resume.";
constexpr char kAlphaTurn2Partial[] = "Alpha recovered after sign-in ";
constexpr char kAlphaTurn2Suffix[] = "cleanly.";
constexpr char kAlphaTurn2Full[] = "Alpha recovered after sign-in cleanly.";

constexpr char kBetaTurn1Prompt[] = "Beta Turn 1: hits NoCredential on acct-shared.";
constexpr char kBetaTurn1Partial[] = "Beta Turn 1 partial ";
constexpr char kBetaTurn2Prompt[] = "Beta recovery turn after shared account sign-in resume.";
constexpr char kBetaTurn2Partial[] = "Beta recovered after sign-in ";
constexpr char kBetaTurn2Suffix[] = "cleanly.";
constexpr char kBetaTurn2Full[] = "Beta recovered after sign-in cleanly.";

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

std::string make_mock_no_cred(std::uint64_t turn, std::string cause) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = drivers::proto::ErrorCode::NoCredential;
    er.cause = std::move(cause);
    return drivers::proto::encode_driver_message(er);
}

void test_shared_account_sign_in_fanout_and_reopen(const char* repo_root) {
    Scratch state("nexus-shsi");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-shared"],"admin":true},{"name":"beta","accounts":["acct-shared"],"admin":true},{"name":"gamma","accounts":["acct-other"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-shared","provider":"claude","billing":"subscription"},{"name":"acct-other","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_t2_sends = 0;
    unsigned beta_t1_sends = 0;
    unsigned beta_t2_sends = 0;
    unsigned gamma_t1_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") {
            if (line.find(kAlphaTurn1Prompt) != std::string_view::npos) {
                ++alpha_t1_sends;
                return {make_mock_text(1, kAlphaTurn1Partial)};
            }
            if (line.find(kAlphaTurn2Prompt) != std::string_view::npos) {
                ++alpha_t2_sends;
                return {make_mock_text(2, kAlphaTurn2Partial)};
            }
        }
        if (seat == "beta") {
            if (line.find(kBetaTurn1Prompt) != std::string_view::npos) {
                ++beta_t1_sends;
                return {make_mock_text(1, kBetaTurn1Partial)};
            }
            if (line.find(kBetaTurn2Prompt) != std::string_view::npos) {
                ++beta_t2_sends;
                return {make_mock_text(2, kBetaTurn2Partial)};
            }
        }
        if (seat == "gamma" && line.find(kGammaTurn1Prompt) != std::string_view::npos) {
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82f";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.login_reaches_drivers = false;   // no secret is asked for here: its dialog, over the composer, has its own tests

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

        // Phase 1: alpha and beta (sharing acct-shared) both hit proto::Error{NoCredential} -> sign_in_held + banner.
        desktop.select(alpha);
        desktop.type_and_submit(alpha, kAlphaTurn1Prompt);
        require(wait_for_stream(desktop, alpha_id) != nullptr && alpha_t1_sends == 1u,
                "alpha Turn 1 streamed");
        host.enqueue_stdout("alpha", make_mock_no_cred(1, "acct-shared token expired on alpha"));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                           status && status->sign_in_held && status->driver_down &&
                           status->has_terminal_error && status->error_code == "no_credential" &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "alpha entered sign_in_held + driver_down on acct-shared");
        desktop.verify_render_clean();

        desktop.select(beta);
        desktop.type_and_submit(beta, kBetaTurn1Prompt);
        require(wait_for_stream(desktop, beta_id) != nullptr && beta_t1_sends == 1u,
                "beta Turn 1 streamed");
        host.enqueue_stdout("beta", make_mock_no_cred(1, "acct-shared token expired on beta"));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* status = desktop.shell().session_status_for(beta_id);
                    const auto banner = desktop.shell().session_status_banner_for(beta_id);
                    return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                           status && status->sign_in_held && status->driver_down &&
                           status->has_terminal_error && status->error_code == "no_credential" &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "beta entered sign_in_held + driver_down on acct-shared");
        desktop.verify_render_clean();

        // Phase 2: Control AI gamma (on acct-other) stays completely unaffected and completes Turn 1 cleanly!
        desktop.select(gamma);
        const auto* gamma_drv_before = server.drivers().session(gamma_sid);
        const auto* gamma_status_before = desktop.shell().session_status_for(gamma_id);
        require(gamma_drv_before && !gamma_drv_before->sign_in_held && !gamma_drv_before->driver_down &&
                    (!gamma_status_before ||
                     (!gamma_status_before->sign_in_held && !gamma_status_before->driver_down &&
                      !gamma_status_before->has_terminal_error)),
                "gamma on acct-other is completely unaffected by acct-shared sign_in_held");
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

        // Phase 3: clear_account_sign_in_hold("acct-shared") fans out resume_after_sign_in to BOTH alpha & beta!
        const auto resumed = server.drivers().clear_account_sign_in_hold("acct-shared", clock.now_ms());
        require(resumed.size() == 2u &&
                    ((resumed[0] == alpha_sid && resumed[1] == beta_sid) ||
                     (resumed[0] == beta_sid && resumed[1] == alpha_sid)),
                "only the two sessions on the shared account resumed");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* ad = server.drivers().session(alpha_sid);
                    const auto* bd = server.drivers().session(beta_sid);
                    const auto* as = desktop.shell().session_status_for(alpha_id);
                    const auto* bs = desktop.shell().session_status_for(beta_id);
                    return ad && !ad->sign_in_held && !ad->driver_down &&
                           bd && !bd->sign_in_held && !bd->driver_down &&
                           as && !as->sign_in_held && !as->driver_down &&
                           bs && !bs->sign_in_held && !bs->driver_down;
                }),
                "both alpha and beta cleared sign_in_held and driver_down");
        desktop.verify_render_clean();

        // Complete fresh human recovery turns on both alpha and beta.
        desktop.select(alpha);
        desktop.type_and_submit(alpha, kAlphaTurn2Prompt);
        const auto* a2_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_t2_sends == 1u && a2_stream &&
                    is_visible_stream_prefix(a2_stream->streaming_text(), kAlphaTurn2Partial),
                "alpha recovery turn streamed cleanly");
        host.enqueue_stdout("alpha", make_mock_text(2, kAlphaTurn2Suffix));
        host.enqueue_stdout("alpha", make_mock_done(2));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           desktop.shell().session_status_for(alpha_id) &&
                           !desktop.shell().session_status_for(alpha_id)->has_terminal_error;
                }),
                "alpha recovery turn settled cleanly and cleared terminal error");
        desktop.verify_render_clean();

        desktop.select(beta);
        desktop.type_and_submit(beta, kBetaTurn2Prompt);
        const auto* b2_stream = wait_for_stream(desktop, beta_id);
        require(beta_t2_sends == 1u && b2_stream &&
                    is_visible_stream_prefix(b2_stream->streaming_text(), kBetaTurn2Partial),
                "beta recovery turn streamed cleanly");
        host.enqueue_stdout("beta", make_mock_text(2, kBetaTurn2Suffix));
        host.enqueue_stdout("beta", make_mock_done(2));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           desktop.shell().cursor_for_session(beta_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           desktop.shell().session_status_for(beta_id) &&
                           !desktop.shell().session_status_for(beta_id)->has_terminal_error;
                }),
                "beta recovery turn settled cleanly and cleared terminal error");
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
                        (!st || (!st->sign_in_held && !st->has_terminal_error)),
                    label);
            for (std::size_t i = 0; i < expected.size(); ++i) {
                require(v->committed_entries()[i].text == expected[i], label);
            }
        };
        check_entries(alpha_id, alpha_settled, "reopen preserved alpha verbatim");
        check_entries(beta_id, beta_settled, "reopen preserved beta verbatim");
        check_entries(gamma_id, gamma_settled, "reopen preserved gamma verbatim");
        require(alpha_t1_sends == 1u && alpha_t2_sends == 1u &&
                    beta_t1_sends == 1u && beta_t2_sends == 1u &&
                    gamma_t1_sends == 1u && host.spawned_specs().size() == spawns_before_reopen,
                "reopen had zero spawns and zero replay across all 3 AIs");
        desktop.verify_render_clean();
    }

    std::cout << "desktop shared-account sign-in fan-out: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_shared_account_sign_in_fanout_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
