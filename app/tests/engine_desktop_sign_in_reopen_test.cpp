#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: hits NoCredential while Turn 2 is queued before server reopen.";
constexpr char kTurn1Partial[] = "Turn 1 partial before auth error ";
constexpr char kNoCredCause[] = "Account token expired before server shutdown.";

constexpr char kTurn2Prompt[] = "Turn 2: queued behind Turn 1 and must survive sign_in_held + server reopen.";
constexpr char kTurn2Partial[] = "Queued Turn 2 drained after reopen sign-in ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Queued Turn 2 drained after reopen sign-in cleanly.";

constexpr char kTurn3Prompt[] = "Turn 3: explicit follow-up after sign-in resume on reopened server.";
constexpr char kTurn3Partial[] = "Turn 3 after reopen sign-in ";
constexpr char kTurn3Suffix[] = "done.";
constexpr char kTurn3Full[] = "Turn 3 after reopen sign-in done.";

std::string make_mock_text(std::uint64_t turn, std::string delta) {
    drivers::proto::Text txt;
    txt.turn = turn;
    txt.delta = std::move(delta);
    return drivers::proto::encode_driver_message(txt);
}

std::string make_mock_no_cred(std::uint64_t turn, std::string cause) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = drivers::proto::ErrorCode::NoCredential;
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

void test_sign_in_held_queued_prompt_survives_reopen(const char* repo_root) {
    Scratch state("nexus-sireopen");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");

    bus::ManualClock clock;
    engine::EngineConfig base_config;
    base_config.state_dir = state.path.string();
    base_config.game_dir = repo_root;
    base_config.day1_bridge_nova_clis = false;
    base_config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b831";
    base_config.clock_override = &clock;
    base_config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string alpha_sid;
    std::vector<std::string> settled_texts;

    // Phase 1: Boot server #1, submit Turn 1, queue Turn 2 while open, inject proto::Error{NoCredential}.
    {
        unsigned turn1_sends = 0;
        unsigned turn2_sends = 0;
        PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_sends;
                return {make_mock_text(1, kTurn1Partial)};
            }
            if (line.find(kTurn2Prompt) != std::string_view::npos) {
                ++turn2_sends;
                return {};
            }
            return {};
        });

        engine::EngineConfig cfg1 = base_config;
        cfg1.driver_process_host_override = &host1;
        engine::UnifiedServerEngine server(cfg1);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("server #1 open: " + opening.what);
        Desktop desktop(server, cfg1);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        alpha_sid = std::to_string(alpha_id);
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

        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        desktop.verify_render_clean();

        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "human Turn 2 queued behind open Turn 1");
        require(turn1_sends == 1u && turn2_sends == 0u,
                "queued Turn 2 did not dispatch while Turn 1 open");
        desktop.verify_render_clean();

        host1.enqueue_stdout("alpha", make_mock_no_cred(1, kNoCredCause));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                           drv->queue.size() == 1u &&
                           status && status->sign_in_held && status->driver_down &&
                           status->has_terminal_error && status->error_code == "no_credential" &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "NoCredential set sign_in_held, driver_down, active banner, and held queued Turn 2");
        require(turn1_sends == 1u && turn2_sends == 0u && count_pending_outbox_rows(server.store()) == 0u,
                "zero silent replay before server shutdown");
        desktop.verify_render_clean();

        // Restore Claude harness before shutdown so server #2 roster validation matches accounts.json.
        {
            const auto* snap = server.drivers().session(alpha_sid);
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                    "restore Claude harness before shutdown");
        }
    }

    // Phase 2 & 3: Reopen server #2 + desktop with fresh reopened_host -> prove zero auto-spawn/drain,
    // verify persisted sign_in_held + banner + queue.size()==1, then clear_account_sign_in_hold -> drain Turn 2 + Turn 3.
    {
        unsigned turn1_replays = 0;
        unsigned turn2_sends = 0;
        unsigned turn3_sends = 0;
        PerSessionMockHost reopened_host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_replays;
                return {};
            }
            if (line.find(kTurn2Prompt) != std::string_view::npos) {
                ++turn2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sr-t2"}}})",
                    make_text_delta(kTurn2Partial),
                };
            }
            if (line.find(kTurn3Prompt) != std::string_view::npos) {
                ++turn3_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sr-t3"}}})",
                    make_text_delta(kTurn3Partial),
                };
            }
            return {};
        });

        engine::EngineConfig cfg2 = base_config;
        cfg2.driver_process_host_override = &reopened_host;
        engine::UnifiedServerEngine server(cfg2);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("server #2 reopen: " + reopening.what);
        Desktop desktop(server, cfg2);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopen #1 kept alpha session identity");
        desktop.select(alpha);

        // Pump several rounds on sign_in_held reopen -> MUST NOT auto-spawn or auto-drain!
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_status = desktop.shell().session_status_for(alpha_id);
        const auto held_banner = desktop.shell().session_status_banner_for(alpha_id);
        require(reopened_host.spawned_specs().empty() &&
                    turn1_replays == 0u && turn2_sends == 0u && turn3_sends == 0u &&
                    held_drv && held_drv->open_turn == 0 && held_drv->sign_in_held &&
                    // Down by the hold: the driver the harness change above started was seen to end by the stop.
                    server.drivers().session_activity(alpha_sid) == drivers::SessionActivity::Down &&
                    held_drv->queue.size() == 1u &&
                    held_status && held_status->sign_in_held &&
                    held_status->has_terminal_error && held_status->error_code == "no_credential" &&
                    held_banner.has_value() && held_banner->active && !held_banner->summary.empty() &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen on sign_in_held did not auto-spawn/drain and preserved held banner + queued Turn 2");
        desktop.verify_render_clean();

        // Phase 3: clear_account_sign_in_hold("acct-alpha") -> spawns fresh driver on reopened_host,
        // clears sign_in_held/driver_down, and drains queued Turn 2 cleanly in FIFO order!
        const auto resumed = server.drivers().clear_account_sign_in_hold("acct-alpha", clock.now_ms());
        require(resumed.size() == 1u && resumed[0] == alpha_sid,
                "clear_account_sign_in_hold(acct-alpha) resumed alpha on reopened server");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return reopened_host.spawned_specs().size() == 1u && turn2_sends == 1u &&
                           turn1_replays == 0u && drv && drv->open_turn == 2 && drv->queue.empty() &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }, 64),
                "reopened sign-in resume spawned fresh driver and drained queued Turn 2 cleanly");
        desktop.verify_render_clean();

        enqueue_completion(reopened_host, "alpha", kTurn2Suffix, kTurn2Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "resumed queued Turn 2 settled cleanly on reopened server");
        desktop.verify_render_clean();

        // Submit explicit Turn 3 via composer -> streams & settles cleanly.
        desktop.type_and_submit(alpha, kTurn3Prompt);
        const auto* t3_stream = wait_for_stream(desktop, alpha_id);
        require(turn3_sends == 1u && t3_stream &&
                    is_visible_stream_prefix(t3_stream->streaming_text(), kTurn3Partial),
                "explicit Turn 3 streamed cleanly after sign-in resume");
        desktop.verify_render_clean();

        enqueue_completion(reopened_host, "alpha", kTurn3Suffix, kTurn3Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                           !drv->sign_in_held && !drv->driver_down &&
                           status && !status->sign_in_held && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "explicit Turn 3 settled cleanly");

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "settled transcript present");
        for (const auto& e : view->committed_entries()) settled_texts.push_back(e.text);
        auto has = [&](std::string_view needle) {
            for (const auto& s : settled_texts) if (s == needle) return true;
            return false;
        };
        require(has(kTurn1Prompt) && has(kTurn2Prompt) && has(kTurn2Full) &&
                    has(kTurn3Prompt) && has(kTurn3Full) &&
                    turn1_replays == 0u && turn2_sends == 1u && turn3_sends == 1u &&
                    reopened_host.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "all settled entries present with zero replay");
        desktop.verify_render_clean();
    }

    // Phase 4: Final server #3 + desktop reopen preserves verbatim with zero spawns and zero replay.
    {
        unsigned final_sends = 0;
        PerSessionMockHost final_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++final_sends;
            return {};
        });
        engine::EngineConfig cfg3 = base_config;
        cfg3.driver_process_host_override = &final_host;
        engine::UnifiedServerEngine server(cfg3);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("server #3 final reopen: " + reopening.what);
        Desktop desktop(server, cfg3);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "final reopen kept alpha session identity");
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
                "final reopen preserved settled entries and cleared sign_in_held/error flags");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "final reopen preserved settled entry verbatim");
        }
        require(final_host.spawned_specs().empty() && final_sends == 0u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "final reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop sign-in held + reopen: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_sign_in_held_queued_prompt_survives_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
