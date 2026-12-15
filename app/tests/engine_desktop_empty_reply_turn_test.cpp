#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: driver completes with empty reply (zero text deltas).";

constexpr char kTurn2Prompt[] = "Turn 2: normal reply right after empty-reply turn.";
constexpr char kTurn2Partial[] = "Turn 2 normal ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 normal settled.";

void test_empty_reply_turn_and_reopen(const char* repo_root) {
    Scratch state("nexus-emptyrep");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            // Emit Done (success) with ZERO text deltas and empty result.
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"er-t1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":""})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"er-t2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b813";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::size_t expected_entries = 0;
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

        // 1. Submit Turn 1 -> mock driver emits Done{Ok} with ZERO text deltas.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 1u && drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           !drv->last_turn_errored && !drv->driver_down &&
                           cs.look == sync::CursorLook::Grey &&
                           (!st || (!st->has_terminal_error && !st->driver_down)) &&
                           view && view->streaming_text().empty() &&
                           !view->committed_entries().empty() &&
                           view->committed_entries()[0].text == kTurn1Prompt;
                }),
                "empty-reply Turn 1 settled cleanly to Grey/Idle with zero errors");
        desktop.verify_render_clean();
        desktop.pump();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "empty-reply Turn 1 did not replay or respawn");

        // 2. Immediately submit normal Turn 2 -> streams & settles cleanly.
        const std::size_t before_t2 = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 2u && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "normal Turn 2 streamed cleanly after empty-reply turn");
        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == before_t2 + 2 &&
                           view->committed_entries()[before_t2].text == kTurn2Prompt &&
                           view->committed_entries()[before_t2 + 1].text == kTurn2Answer;
                }),
                "normal Turn 2 settled cleanly after empty-reply turn");
        expected_entries = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.verify_render_clean();
        require(sends == 2u && host.spawned_specs().size() == 1u,
                "single live driver handled both turns with exact send count");
    }

    // 3. Full server + desktop reopen: preserves exact settled history verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == expected_entries &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[expected_entries - 2].text == kTurn2Prompt &&
                    view->committed_entries().back().text == kTurn2Answer,
                "reopened desktop window preserved empty-reply Turn 1 and normal Turn 2 verbatim");
        desktop.verify_render_clean();
        require(sends == 2u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_empty_reply_turn_and_reopen(argv[1]);
        std::cout << "desktop empty-reply turn and reopen: 3/3 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
