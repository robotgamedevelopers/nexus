#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: crashes mid-stream with exit 137 while Turn 2 is queued.";
constexpr char kTurn1Partial[] = "Turn 1 partial before crash ";

constexpr char kTurn2Prompt[] = "Turn 2: queued behind Turn 1 before crash.";
constexpr char kTurn2Partial[] = "Queued Turn 2 drained after recovery ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Queued Turn 2 drained after recovery cleanly.";

constexpr char kRecoveryPrompt[] = "Turn 3: explicit recovery prompt after exit 137.";
constexpr char kRecoveryPartial[] = "Recovery prompt on fresh driver ";
constexpr char kRecoverySuffix[] = "succeeded.";
constexpr char kRecoveryFull[] = "Recovery prompt on fresh driver succeeded.";

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_queued_prompt_when_turn1_crashes_and_reopen(const char* repo_root) {
    Scratch state("nexus-qcrash");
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
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qc-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kRecoveryPrompt) != std::string_view::npos) {
            ++recovery_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qc-t3"}}})",
                make_text_delta(kRecoveryPartial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qc-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b82a";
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

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Submit Turn 1 -> observe open partial stream (open_turn == 1, sends == 1).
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

        // Phase 2: Queue human Turn 2 while Turn 1 is STILL OPEN, then crash alpha with exit 137.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "human Turn 2 queued behind open Turn 1");
        require(turn1_sends == 1u && turn2_sends == 0u && recovery_sends == 0u &&
                    host.spawned_specs().size() == 1u,
                "queued Turn 2 did not dispatch while Turn 1 open");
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
                "driver exit 137 surfaced driver_down, has_terminal_error, last_exit_status==137, and visible banner");

        // Pump extra rounds to prove zero silent replay loop into the dead driver and zero stuck outbox rows.
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* post_crash_drv = server.drivers().session(alpha_sid);
        require(post_crash_drv && post_crash_drv->open_turn == 0 && post_crash_drv->driver_down &&
                    post_crash_drv->queue.size() == 1u &&
                    turn1_sends == 1u && turn2_sends == 0u && recovery_sends == 0u &&
                    host.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "post-crash state preserved queued Turn 2 without silent replay loop or stuck outbox rows");
        desktop.verify_render_clean();

        // Phase 3: Submit explicit recovery prompt (wakes fresh driver #2) -> strict FIFO drains queued Turn 2
        // first, then recovery Turn 3, clearing driver_down and has_terminal_error cleanly.
        desktop.type_and_submit(alpha, kRecoveryPrompt);
        const auto* first_stream = wait_for_stream(desktop, alpha_id);
        require(host.spawned_specs().size() == 2u && first_stream != nullptr,
                "explicit recovery submission spawned fresh driver #2 and began streaming");
        const bool turn2_ran_first = (turn2_sends == 1u && recovery_sends == 0u);
        require(turn2_ran_first
                    ? is_visible_stream_prefix(first_stream->streaming_text(), kTurn2Partial)
                    : (recovery_sends == 1u && is_visible_stream_prefix(first_stream->streaming_text(), kRecoveryPartial)),
                "fresh driver #2 streamed active turn cleanly");
        require(desktop.pump_until([&] {
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 2 && !drv->driver_down &&
                           status && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse;
                }),
                "fresh driver #2 cleared driver_down and has_terminal_error");
        desktop.verify_render_clean();

        // Settle Turn 2 -> remaining prompt drains immediately as Turn 3 with empty queue.
        if (turn2_ran_first) {
            enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
            require(desktop.pump_until([&] {
                        (void)server.tick_bus();
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* view = desktop.transcript(alpha_id);
                        return recovery_sends == 1u && drv && drv->open_turn == 3 && drv->queue.empty() &&
                               view && is_visible_stream_prefix(view->streaming_text(), kRecoveryPartial);
                    }, 64),
                    "recovery prompt drained next in strict FIFO order on driver #2");
            desktop.verify_render_clean();
            enqueue_completion(host, "alpha", kRecoverySuffix, kRecoveryFull);
        } else {
            enqueue_completion(host, "alpha", kRecoverySuffix, kRecoveryFull);
            require(desktop.pump_until([&] {
                        (void)server.tick_bus();
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto* view = desktop.transcript(alpha_id);
                        return turn2_sends == 1u && drv && drv->open_turn == 3 && drv->queue.empty() &&
                               view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                    }, 64),
                    "queued Turn 2 drained next on driver #2");
            desktop.verify_render_clean();
            enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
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
                "all turns settled cleanly with empty queue and healthy status");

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
        require(has_text(kTurn1Prompt) && has_text(kRecoveryPrompt) && has_text(kRecoveryFull) &&
                    has_text(kTurn2Prompt) && has_text(kTurn2Full) &&
                    count_pending_outbox_rows(server.store()) == 0u &&
                    turn1_sends == 1u && recovery_sends == 1u && turn2_sends == 1u &&
                    host.spawned_specs().size() == 2u,
                "all settled prompts and replies present in transcript with zero duplicate sends");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves settled history verbatim with zero replay.
    {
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
                    (!status || !status->has_terminal_error),
                "reopen preserved settled entry count and healthy status");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "reopen preserved settled entry verbatim");
        }
        require(turn1_sends == 1u && recovery_sends == 1u && turn2_sends == 1u &&
                    host.spawned_specs().size() == 2u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen did not replay Turn 1, recovery Turn 3, or queued Turn 2");
        desktop.verify_render_clean();
    }

    std::cout << "desktop queued prompt crash recovery: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_queued_prompt_when_turn1_crashes_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
