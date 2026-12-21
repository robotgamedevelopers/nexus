#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: crashes exit 137 before scheduled wake becomes due.";
constexpr char kTurn1Partial[] = "Turn 1 partial before crash ";

constexpr char kWakeSubject[] = "deferred-crash-wake";
constexpr char kWakeBody[] = "scheduled-wake-due-while-alpha-was-crashed";
constexpr char kWakePartial[] = "Alpha answered deferred wake after recovery ";
constexpr char kWakeSuffix[] = "cleanly.";
constexpr char kWakeFull[] = "Alpha answered deferred wake after recovery cleanly.";

constexpr char kRecoveryPrompt[] = "Turn 2: explicit recovery prompt after exit 137.";
constexpr char kRecoveryFull[] = "Alpha recovered on fresh driver #2.";

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_scheduled_wake_while_crashed_and_reopen(const char* repo_root) {
    Scratch state("nexus-wcrash");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned recovery_sends = 0;
    unsigned scheduled_wake_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wc-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kRecoveryPrompt) != std::string_view::npos) {
            ++recovery_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wc-t2"}}})",
                make_text_delta(kRecoveryFull),
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                    kRecoveryFull + R"("})",
            };
        }
        if (line.find(kWakeBody) != std::string_view::npos) {
            ++scheduled_wake_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wc-wake"}}})",
                make_text_delta(kWakePartial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b835";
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
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Schedule one-shot wake targeting alpha (in = "120s").
        bus::ScheduleRequest wreq;
        wreq.author_ai = "alpha";
        wreq.to = "alpha";
        wreq.subject = kWakeSubject;
        wreq.body = kWakeBody;
        wreq.in = "120s";
        wreq.key = "crash-deferred-wake";
        const auto sres = server.bus().schedule(wreq);
        require(sres.status.ok && !sres.id.empty(), "scheduled one-shot 120s wake for alpha");

        // Phase 2: Submit Turn 1 and inject driver crash (exit 137) -> driver_down + error banner.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        desktop.verify_render_clean();

        host.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_exit_status && *drv->last_exit_status == 137 &&
                           status && status->driver_down && status->has_terminal_error &&
                           status->last_exit_status && *status->last_exit_status == 137 &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "exit 137 placed alpha in driver_down + has_terminal_error with active banner");
        require(host.spawned_specs().size() == 1u, "only 1 driver spawn before wake deadline");
        desktop.verify_render_clean();

        // Phase 3: Advance ManualClock +150s (past 120s wake deadline) + tick bus 6x.
        // Crashed driver MUST NOT auto-respawn or crash-loop; wake waits durably for explicit recovery.
        clock.advance(150'000ULL);
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* crashed_drv = server.drivers().session(alpha_sid);
        const auto* crashed_status = desktop.shell().session_status_for(alpha_id);
        require(scheduled_wake_sends == 0u && turn1_sends == 1u && recovery_sends == 0u &&
                    host.spawned_specs().size() == 1u &&
                    crashed_drv && crashed_drv->open_turn == 0 && crashed_drv->driver_down &&
                    crashed_status && crashed_status->driver_down && crashed_status->has_terminal_error &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "scheduled wake did not crash-loop or auto-respawn crashed driver");
        desktop.verify_render_clean();

        // Phase 4 (live): Submit explicit human recovery Turn 2 -> spawns fresh driver #2, settles Turn 2,
        // and immediately delivers the deferred scheduled wake cleanly as Turn 3!
        desktop.type_and_submit(alpha, kRecoveryPrompt);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return host.spawned_specs().size() == 2u &&
                           recovery_sends == 1u && scheduled_wake_sends == 1u &&
                           drv && drv->open_turn == 3 && !drv->driver_down &&
                           status && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kWakePartial);
                }, 64),
                "explicit recovery Turn 2 spawned driver #2, settled, and delivered deferred scheduled wake");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kWakeSuffix, kWakeFull);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 && !drv->driver_down &&
                           status && !status->driver_down && !status->has_terminal_error &&
                           (!banner.has_value() || !banner->active) &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "deferred scheduled wake settled cleanly and cleared error banner");

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present");
        for (const auto& e : view->committed_entries()) settled_texts.push_back(e.text);
        auto has_substr = [&](std::string_view needle) {
            for (const auto& s : settled_texts) if (s.find(needle) != std::string::npos) return true;
            return false;
        };
        require(has_substr(kTurn1Prompt) && has_substr(kRecoveryPrompt) && has_substr(kRecoveryFull) &&
                    has_substr(kWakeBody) && has_substr(kWakeFull) &&
                    turn1_sends == 1u && recovery_sends == 1u && scheduled_wake_sends == 1u &&
                    host.spawned_specs().size() == 2u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "transcript contains Turn 1, recovery Turn 2, and deferred wake Turn 3 with zero replay");
        desktop.verify_render_clean();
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
                    (!status || !status->has_terminal_error),
                "reopen preserved settled entries and healthy status");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "reopen preserved entry verbatim");
        }
        require(turn1_sends == 1u && recovery_sends == 1u && scheduled_wake_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop wake while crashed: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_scheduled_wake_while_crashed_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
