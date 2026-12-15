#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: crashes exit 137 with Turn 2 queued before full server restart.";
constexpr char kTurn1Partial[] = "Turn 1 partial before crash ";

constexpr char kTurn2Prompt[] = "Turn 2: queued behind Turn 1 and must survive crash + server reopen.";
constexpr char kTurn2Partial[] = "Queued Turn 2 drained after reopen ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Queued Turn 2 drained after reopen cleanly.";

constexpr char kRecoveryPrompt[] = "Turn 3: explicit recovery prompt on reopened server.";
constexpr char kRecoveryPartial[] = "Recovery prompt on reopened server ";
constexpr char kRecoverySuffix[] = "succeeded.";
constexpr char kRecoveryFull[] = "Recovery prompt on reopened server succeeded.";

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_queued_prompt_survives_crash_and_reopen(const char* repo_root) {
    Scratch state("nexus-qreopen");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    bus::ManualClock clock;
    engine::EngineConfig base_config;
    base_config.state_dir = state.path.string();
    base_config.game_dir = repo_root;
    base_config.day1_bridge_nova_clis = false;
    base_config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82b";
    base_config.clock_override = &clock;
    base_config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string alpha_sid;
    std::vector<std::string> settled_texts;

    // Phase 1: Boot server #1, submit Turn 1, queue Turn 2 while open, crash Turn 1 (exit 137).
    {
        unsigned turn1_sends = 0;
        unsigned turn2_sends = 0;
        PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qr-t1"}}})",
                    make_text_delta(kTurn1Partial),
                };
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
        desktop.select(alpha);
        desktop.verify_render_clean();

        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse;
                }),
                "turn 1 is open with Pulse cursor");
        desktop.verify_render_clean();

        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "human Turn 2 queued behind open Turn 1");
        require(turn1_sends == 1u && turn2_sends == 0u && host1.spawned_specs().size() == 1u,
                "queued Turn 2 did not dispatch while Turn 1 open");
        desktop.verify_render_clean();

        host1.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_exit_status && *drv->last_exit_status == 137 &&
                           drv->queue.size() == 1u &&
                           status && status->driver_down && status->has_terminal_error &&
                           status->last_exit_status && *status->last_exit_status == 137 &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "exit 137 surfaced driver_down, error banner, and preserved queued Turn 2");
        require(turn1_sends == 1u && turn2_sends == 0u && host1.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "zero silent replay before server shutdown");
        desktop.verify_render_clean();
    }

    // Phase 2 & 3: Reopen BOTH server & desktop on crashed state -> prove zero auto-spawn/replay,
    // verify persisted error banner + queue.size() == 1, then recover cleanly in strict FIFO order.
    {
        unsigned turn1_replays = 0;
        unsigned turn2_sends = 0;
        unsigned recovery_sends = 0;
        PerSessionMockHost reopened_host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_replays;
                return {};
            }
            if (line.find(kTurn2Prompt) != std::string_view::npos) {
                ++turn2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qr-t2"}}})",
                    make_text_delta(kTurn2Partial),
                };
            }
            if (line.find(kRecoveryPrompt) != std::string_view::npos) {
                ++recovery_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qr-t3"}}})",
                    make_text_delta(kRecoveryPartial),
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

        // Pump several rounds on crashed reopen -> MUST NOT auto-spawn or auto-replay Turn 1 or Turn 2!
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* crashed_drv = server.drivers().session(alpha_sid);
        const auto* crashed_status = desktop.shell().session_status_for(alpha_id);
        const auto crashed_banner = desktop.shell().session_status_banner_for(alpha_id);
        require(reopened_host.spawned_specs().empty() &&
                    turn1_replays == 0u && turn2_sends == 0u && recovery_sends == 0u &&
                    crashed_drv && crashed_drv->open_turn == 0 && crashed_drv->driver_down &&
                    crashed_drv->last_exit_status && *crashed_drv->last_exit_status == 137 &&
                    crashed_drv->queue.size() == 1u &&
                    crashed_status && crashed_status->driver_down && crashed_status->has_terminal_error &&
                    crashed_status->last_exit_status && *crashed_status->last_exit_status == 137 &&
                    crashed_banner.has_value() && crashed_banner->active && !crashed_banner->summary.empty() &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen on crashed state did not auto-spawn/replay and preserved exit 137 banner + queued Turn 2");
        desktop.verify_render_clean();

        // Phase 3: Submit explicit recovery prompt on reopened desktop -> spawns fresh driver,
        // clears error banner, drains queued Turn 2 + recovery Turn 3 cleanly in FIFO order.
        desktop.type_and_submit(alpha, kRecoveryPrompt);
        const auto* first_stream = wait_for_stream(desktop, alpha_id);
        require(reopened_host.spawned_specs().size() == 1u && turn1_replays == 0u && first_stream != nullptr,
                "explicit recovery prompt spawned fresh driver on reopened host");
        const bool turn2_ran_first = (turn2_sends == 1u && recovery_sends == 0u);
        require(turn2_ran_first
                    ? is_visible_stream_prefix(first_stream->streaming_text(), kTurn2Partial)
                    : (recovery_sends == 1u && is_visible_stream_prefix(first_stream->streaming_text(), kRecoveryPartial)),
                "reopened fresh driver streamed active turn cleanly");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 2 && !drv->driver_down &&
                           status && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse;
                }),
                "reopened recovery turn cleared driver_down and has_terminal_error");
        desktop.verify_render_clean();

        if (turn2_ran_first) {
            enqueue_completion(reopened_host, "alpha", kTurn2Suffix, kTurn2Full);
            require(desktop.pump_until([&] {
                        (void)server.tick_bus();
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* view = desktop.transcript(alpha_id);
                        return recovery_sends == 1u && drv && drv->open_turn == 3 && drv->queue.empty() &&
                               view && is_visible_stream_prefix(view->streaming_text(), kRecoveryPartial);
                    }, 64),
                    "recovery prompt drained next in strict FIFO order on reopened host");
            desktop.verify_render_clean();
            enqueue_completion(reopened_host, "alpha", kRecoverySuffix, kRecoveryFull);
        } else {
            enqueue_completion(reopened_host, "alpha", kRecoverySuffix, kRecoveryFull);
            require(desktop.pump_until([&] {
                        (void)server.tick_bus();
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* view = desktop.transcript(alpha_id);
                        return turn2_sends == 1u && drv && drv->open_turn == 3 && drv->queue.empty() &&
                               view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                    }, 64),
                    "queued Turn 2 drained next on reopened host");
            desktop.verify_render_clean();
            enqueue_completion(reopened_host, "alpha", kTurn2Suffix, kTurn2Full);
        }

        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                           !drv->driver_down &&
                           status && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() >= 5;
                }),
                "both queued Turn 2 and recovery Turn 3 settled cleanly");

        const auto* view = desktop.transcript(alpha_id);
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
                    turn1_replays == 0u && turn2_sends == 1u && recovery_sends == 1u &&
                    reopened_host.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "all settled prompts and replies present with zero replay");
        desktop.verify_render_clean();
    }

    // Phase 4: Final server + desktop reopen preserves all settled entries verbatim with zero replay.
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
                    (!status || !status->has_terminal_error),
                "final reopen preserved settled entry count and healthy status");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "final reopen preserved settled entry verbatim");
        }
        require(final_host.spawned_specs().empty() && final_sends == 0u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "final reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop queued prompt crash + reopen: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_queued_prompt_survives_crash_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
