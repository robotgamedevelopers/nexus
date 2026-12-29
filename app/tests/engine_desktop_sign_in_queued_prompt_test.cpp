#include "desktop_test_harness.h"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: hits NoCredential while human Turn 2 is queued.";
constexpr char kTurn1Partial[] = "Turn 1 partial before auth error ";
constexpr char kNoCredCause[] = "Account token expired; sign in required.";

constexpr char kTurn2Prompt[] = "Turn 2: queued behind Turn 1 while Turn 1 hits sign_in_held.";
constexpr char kTurn2Partial[] = "Queued Turn 2 resumed after sign-in ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Queued Turn 2 resumed after sign-in cleanly.";

constexpr char kRecoveryPrompt[] = "Turn 3: follow-up recovery prompt after sign-in resume.";
constexpr char kRecoveryPartial[] = "Recovery Turn 3 after sign-in ";
constexpr char kRecoverySuffix[] = "done.";
constexpr char kRecoveryFull[] = "Recovery Turn 3 after sign-in done.";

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

std::string make_mock_error(std::uint64_t turn, drivers::proto::ErrorCode code, std::string cause) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = code;
    er.cause = std::move(cause);
    return drivers::proto::encode_driver_message(er);
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_sign_in_held_with_queued_prompt_and_reopen(const char* repo_root) {
    Scratch state("nexus-siq");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned recovery_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {make_mock_text(1, kTurn1Partial)};
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {make_mock_text(2, kTurn2Partial)};
        }
        if (line.find(kRecoveryPrompt) != std::string_view::npos) {
            ++recovery_sends;
            return {make_mock_text(3, kRecoveryPartial)};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82c";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.login_reaches_drivers = false;   // no secret is asked for here: its dialog, over the composer, has its own tests

    std::uint64_t alpha_id = 0;
    std::vector<std::string> settled_texts;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        auto desktop = std::make_unique<Desktop>(server, config);

        const auto alpha = desktop->tab("alpha");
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

        desktop->select(alpha);
        desktop->verify_render_clean();

        // Phase 1: Submit Turn 1, observe open partial stream, then queue human Turn 2 while Turn 1 is open.
        desktop->type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(*desktop, alpha_id);
        require(turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        require(desktop->pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 &&
                           desktop->shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse;
                }),
                "turn 1 is open with Pulse cursor");
        desktop->verify_render_clean();

        desktop->type_and_submit(alpha, kTurn2Prompt);
        require(desktop->pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "human Turn 2 queued behind open Turn 1");
        require(turn1_sends == 1u && turn2_sends == 0u && recovery_sends == 0u,
                "queued Turn 2 did not dispatch while Turn 1 open");
        desktop->verify_render_clean();

        // Phase 2: Inject proto::Error{NoCredential} on Turn 1 -> sign_in_held + driver_down + visible banner,
        // zero auto-drain of queued Turn 2 across ticks and window reconnect.
        host.enqueue_stdout("alpha", make_mock_error(1, drivers::proto::ErrorCode::NoCredential, kNoCredCause));
        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop->shell().session_status_for(alpha_id);
                    const auto banner = desktop->shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                           drv->queue.size() == 1u &&
                           status && status->sign_in_held && status->driver_down &&
                           status->has_terminal_error && status->error_code == "no_credential" &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "NoCredential surfaced sign_in_held, driver_down, error banner, and held queued Turn 2");

        // Repeated ticks + window disconnect/reconnect while held MUST NOT auto-drain or replay.
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop->pump(2);
        }
        desktop.reset();
        for (unsigned i = 0; i < 4; ++i) {
            server.pump_sync();
            (void)server.tick_bus();
        }
        desktop = std::make_unique<Desktop>(server, config);
        const auto alpha2 = desktop->tab("alpha");
        require(alpha2.session_id == alpha_id, "reconnect kept alpha session identity");
        desktop->select(alpha2);
        desktop->pump(4);

        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_status = desktop->shell().session_status_for(alpha_id);
        const auto held_banner = desktop->shell().session_status_banner_for(alpha_id);
        require(held_drv && held_drv->open_turn == 0 && held_drv->sign_in_held && held_drv->driver_down &&
                    held_drv->queue.size() == 1u &&
                    held_status && held_status->sign_in_held && held_status->driver_down &&
                    held_banner.has_value() && held_banner->active &&
                    turn1_sends == 1u && turn2_sends == 0u && recovery_sends == 0u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "ticks and reconnect while sign_in_held did not auto-drain or silently replay");
        desktop->verify_render_clean();

        // Phase 3: Call resume_after_sign_in -> clears sign_in_held & driver_down, drains queued Turn 2 in FIFO order;
        // then submit explicit recovery Turn 3 -> streams & settles cleanly.
        require(server.drivers().resume_after_sign_in(alpha_sid).is_ok(),
                "resume_after_sign_in succeeded");
        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop->shell().session_status_for(alpha_id);
                    const auto* view = desktop->transcript(alpha_id);
                    return turn2_sends == 1u && drv && drv->open_turn == 2 && drv->queue.empty() &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }, 64),
                "resume_after_sign_in cleared sign_in_held and drained queued Turn 2 cleanly");
        desktop->verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_text(2, kTurn2Suffix));
        host.enqueue_stdout("alpha", make_mock_done(2));
        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop->transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           desktop->shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "resumed Turn 2 settled cleanly");
        desktop->verify_render_clean();

        // Submit explicit recovery Turn 3 via alpha's desktop composer.
        desktop->type_and_submit(alpha2, kRecoveryPrompt);
        const auto* rec_stream = wait_for_stream(*desktop, alpha_id);
        require(recovery_sends == 1u && rec_stream &&
                    is_visible_stream_prefix(rec_stream->streaming_text(), kRecoveryPartial),
                "recovery Turn 3 streamed cleanly after sign-in resume");
        desktop->verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_text(3, kRecoverySuffix));
        host.enqueue_stdout("alpha", make_mock_done(3));
        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop->transcript(alpha_id);
                    const auto* status = desktop->shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           desktop->shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() >= 5;
                }),
                "recovery Turn 3 settled cleanly");

        const auto* view = desktop->transcript(alpha_id);
        require(view != nullptr, "settled transcript present");
        for (const auto& entry : view->committed_entries()) {
            settled_texts.push_back(entry.text);
        }
        auto has_text = [&](std::string_view needle) {
            for (const auto& t : settled_texts) {
                if (t == needle) return true;
            }
            return false;
        };
        require(has_text(kTurn1Prompt) && has_text(kTurn2Prompt) && has_text(kTurn2Full) &&
                    has_text(kRecoveryPrompt) && has_text(kRecoveryFull) &&
                    turn1_sends == 1u && turn2_sends == 1u && recovery_sends == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "all settled prompts and replies present with zero duplicate sends");
        desktop->verify_render_clean();

        // Restore Claude harness before server reopen so roster validation matches accounts.json.
        {
            const auto* snap = server.drivers().session(alpha_sid);
            require(snap != nullptr, "alpha driver session exists before reopen");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "restore Claude harness before reopen");
        }
    }

    // Phase 4: Full server + desktop reopen preserves all settled entries verbatim with zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);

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
                "reopen preserved settled entry count and cleared sign_in_held");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "reopen preserved settled entry verbatim");
        }
        require(turn1_sends == 1u && turn2_sends == 1u && recovery_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen did not spawn or replay any turn");
        desktop.verify_render_clean();
    }

    std::cout << "desktop sign-in held + queued prompt: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_sign_in_held_with_queued_prompt_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
