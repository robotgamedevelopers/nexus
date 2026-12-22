#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: hits NoCredential before scheduled wake fires.";
constexpr char kTurn1Partial[] = "Turn 1 partial before auth error ";
constexpr char kNoCredCause[] = "Account token expired; sign in required.";

constexpr char kWakeSubject[] = "deferred-sign-in-wake";
constexpr char kWakeBody[] = "scheduled-wake-due-while-alpha-was-sign-in-held";
constexpr char kWakePartial[] = "Alpha answered deferred scheduled wake ";
constexpr char kWakeSuffix[] = "after sign-in resume.";
constexpr char kWakeFull[] = "Alpha answered deferred scheduled wake after sign-in resume.";

// v1's one prompt for a turn the missing login cut (supervisor.h:100, kInterruptedPrompt).
constexpr char kGoOn[] = "The session was interrupted. Please continue";
constexpr char kGoOnPartial[] = "Alpha went on after the sign-in ";
constexpr char kGoOnSuffix[] = "and finished.";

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

void test_scheduled_wake_while_sign_in_held_and_reopen(const char* repo_root) {
    Scratch state("nexus-wsi");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");

    unsigned turn1_sends = 0;
    unsigned scheduled_wake_sends = 0;
    unsigned go_on_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {make_mock_text(1, kTurn1Partial)};
        }
        if (line.find(kWakeBody) != std::string_view::npos) {
            ++scheduled_wake_sends;
            return {make_mock_text(3, kWakePartial)};
        }
        if (line.find(kGoOn) != std::string_view::npos) {
            ++go_on_sends;
            return {make_mock_text(2, kGoOnPartial)};
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b834";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<std::string> settled_texts;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");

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

        // Phase 1: Schedule one-shot wake targeting alpha (in = "120s").
        bus::ScheduleRequest wreq;
        wreq.author_ai = "alpha";
        wreq.to = "alpha";
        wreq.subject = kWakeSubject;
        wreq.body = kWakeBody;
        wreq.in = "120s";
        wreq.key = "sign-in-held-wake";
        const auto sres = server.bus().schedule(wreq);
        require(sres.status.ok && !sres.id.empty(), "scheduled one-shot 120s wake for alpha");

        // Phase 2: Submit Turn 1 and inject proto::Error{NoCredential} -> sign_in_held + driver_down + banner.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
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
        require(host.spawned_specs().size() == 1u, "only 1 driver spawn before wake deadline");
        desktop.verify_render_clean();

        // Phase 3: Advance ManualClock +150s (PAST the 120s wake deadline) + tick bus 6x.
        // MUST stay sign_in_held && driver_down with zero premature spawn or wake delivery!
        clock.advance(150'000ULL);
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_status = desktop.shell().session_status_for(alpha_id);
        require(scheduled_wake_sends == 0u && turn1_sends == 1u &&
                    host.spawned_specs().size() == 1u &&
                    held_drv && held_drv->open_turn == 0 && held_drv->sign_in_held && held_drv->driver_down &&
                    held_status && held_status->sign_in_held && held_status->driver_down,
                "passing wake deadline while sign_in_held did not prematurely spawn or deliver wake");
        desktop.verify_render_clean();

        // Phase 4 (live): the login lands (clear_account_sign_in_hold, v1 Drivers::signedIn). As v1 does it, the turn
        // the missing login cut is owed one recovery, due 5 s after the failure (recoveryBackoff, drivers.h:167; owe,
        // supervisor.cpp:2654-2663) and long due here, so the sign-in sends v1's "go on" first, as turn 2 (signedIn ->
        // advance -> recover, supervisor.cpp:961-971, 2679-2702). The scheduled wake its sender kept (deliverNote
        // NotNow, hub.cpp:1900-1912) waits for that turn and then goes as turn 3, its own text, once.
        const auto resumed = server.drivers().clear_account_sign_in_hold("acct-alpha", clock.now_ms());
        require(resumed.size() == 1u && resumed[0] == alpha_sid,
                "clear_account_sign_in_hold(acct-alpha) resumed alpha");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return go_on_sends == 1u && scheduled_wake_sends == 0u && drv && drv->open_turn == 2 &&
                           !drv->sign_in_held && !drv->driver_down && status && !status->sign_in_held;
                }, 64),
                "the sign-in sent v1's one go-on first, as turn 2, ahead of the kept wake");
        host.enqueue_stdout("alpha", make_mock_text(2, kGoOnSuffix));
        host.enqueue_stdout("alpha", make_mock_done(2));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return scheduled_wake_sends == 1u && go_on_sends == 1u && drv && drv->open_turn == 3 &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kWakePartial);
                }, 64),
                "after the go-on, the kept scheduled wake was delivered once, as turn 3");
        desktop.verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_text(3, kWakeSuffix));
        host.enqueue_stdout("alpha", make_mock_done(3));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           (!banner.has_value() || !banner->active) &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "deferred scheduled wake settled cleanly and cleared banner");

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present");
        for (const auto& e : view->committed_entries()) settled_texts.push_back(e.text);
        auto has_substr = [&](std::string_view needle) {
            for (const auto& s : settled_texts) if (s.find(needle) != std::string::npos) return true;
            return false;
        };
        require(has_substr(kTurn1Prompt) && has_substr(kWakeBody) && has_substr(kWakeFull) &&
                    turn1_sends == 1u && scheduled_wake_sends == 1u && go_on_sends == 1u,
                "transcript contains Turn 1 and deferred scheduled wake reply");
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

    // Reopen: Full server + desktop reopen preserves verbatim with zero spawns and zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopen kept alpha session identity");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* view = desktop.transcript(alpha_id);
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_texts.size() &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || (!status->sign_in_held && !status->has_terminal_error)),
                "reopen preserved settled entries and cleared sign_in_held/error flags");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "reopen preserved entry verbatim");
        }
        require(turn1_sends == 1u && scheduled_wake_sends == 1u && go_on_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop wake while sign-in held: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_scheduled_wake_while_sign_in_held_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
