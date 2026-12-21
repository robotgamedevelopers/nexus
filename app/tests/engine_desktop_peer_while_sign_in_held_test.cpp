#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: hits NoCredential so alpha becomes sign_in_held.";
constexpr char kTurn1Partial[] = "Turn 1 partial before auth error ";
constexpr char kNoCredCause[] = "Account token expired; sign in required.";

constexpr char kPeerSubject[] = "peer-during-sign-in-hold";
constexpr char kPeerBody[] = "beta-peer-message-arrived-while-alpha-sign-in-held";
constexpr char kPeerPartial[] = "Alpha answered held peer message ";
constexpr char kPeerSuffix[] = "after sign-in resume.";
constexpr char kPeerFull[] = "Alpha answered held peer message after sign-in resume.";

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

void test_peer_bus_while_target_sign_in_held_and_reopen(const char* repo_root) {
    Scratch state("nexus-psi");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true},{"name":"beta","accounts":["acct-beta"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"},{"name":"acct-beta","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_peer_sends = 0;
    unsigned beta_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_t1_sends;
            return {make_mock_text(1, kTurn1Partial)};
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_sends;
            return {make_mock_text(2, kPeerPartial)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b832";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<std::string> alpha_settled;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // Switch alpha to Harness::Mock so we can inject proto::Error{NoCredential} directly.
        {
            const auto* snap = server.drivers().session(alpha_sid);
            require(snap != nullptr, "alpha driver session exists");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Mock;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "switch alpha session harness to Mock");
        }

        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Turn 1 on alpha hits proto::Error{NoCredential} -> sign_in_held + driver_down + banner.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_t1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "alpha Turn 1 displayed streaming prefix");
        desktop.verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_no_cred(1, kNoCredCause));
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
                "NoCredential placed alpha in sign_in_held + driver_down with active banner");
        const std::size_t spawns_while_held = host.spawned_specs().size();
        desktop.verify_render_clean();

        // Phase 2: While alpha is sign_in_held, send peer bus message beta -> alpha and tick bus 6x.
        // MUST NOT prematurely spawn or deliver while held!
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        require(server.bus().send(sreq).status.ok, "peer bus send beta -> alpha accepted while alpha held");

        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_status = desktop.shell().session_status_for(alpha_id);
        require(alpha_peer_sends == 0u && alpha_t1_sends == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == spawns_while_held &&
                    held_drv && held_drv->open_turn == 0 && held_drv->sign_in_held && held_drv->driver_down &&
                    held_status && held_status->sign_in_held && held_status->driver_down,
                "peer bus message did not prematurely spawn or deliver while alpha was sign_in_held");
        desktop.verify_render_clean();

        // Phase 3: clear_account_sign_in_hold("acct-alpha") + tick bus -> delivers pending peer bus message cleanly!
        const auto resumed = server.drivers().clear_account_sign_in_hold("acct-alpha", clock.now_ms());
        require(resumed.size() == 1u && resumed[0] == alpha_sid,
                "clear_account_sign_in_hold(acct-alpha) resumed alpha");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return alpha_peer_sends == 1u && drv && drv->open_turn == 2 &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kPeerPartial);
                }, 64),
                "clearing sign_in_held delivered pending peer bus message cleanly to alpha");
        desktop.verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_text(2, kPeerSuffix));
        host.enqueue_stdout("alpha", make_mock_done(2));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "peer bus Turn 2 settled cleanly on alpha");

        const auto* av = desktop.transcript(alpha_id);
        const auto* bv = desktop.transcript(beta_id);
        require(av != nullptr, "alpha transcript present");
        for (const auto& e : av->committed_entries()) alpha_settled.push_back(e.text);
        auto has_substr = [&](std::string_view needle) {
            for (const auto& s : alpha_settled) if (s.find(needle) != std::string::npos) return true;
            return false;
        };
        require(has_substr(kTurn1Prompt) && has_substr(kPeerBody) && has_substr(kPeerFull) &&
                    (!bv || (bv->committed_entries().empty() && bv->streaming_text().empty())) &&
                    alpha_t1_sends == 1u && alpha_peer_sends == 1u && beta_sends == 0u,
                "alpha transcript contains Turn 1 and delivered peer Turn 2 with zero bleed onto beta");
        desktop.verify_render_clean();

        // Restore Claude harness before reopen so roster validation matches accounts.json.
        {
            const auto* snap = server.drivers().session(alpha_sid);
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "restore Claude harness before reopen");
        }
    }

    // Phase 4: Full server + desktop reopen preserves verbatim with zero spawns and zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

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
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(av && av->streaming_text().empty() &&
                    av->committed_entries().size() == alpha_settled.size() &&
                    (!bv || (bv->committed_entries().empty() && bv->streaming_text().empty())) &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || (!status->sign_in_held && !status->has_terminal_error)),
                "reopen preserved settled history and cleared sign_in_held/error flags");
        for (std::size_t i = 0; i < alpha_settled.size(); ++i) {
            require(av->committed_entries()[i].text == alpha_settled[i],
                    "reopen preserved alpha entry verbatim");
        }
        require(alpha_t1_sends == 1u && alpha_peer_sends == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop peer while sign-in held: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_peer_bus_while_target_sign_in_held_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
