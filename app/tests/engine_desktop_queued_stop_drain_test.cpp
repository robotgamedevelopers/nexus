#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: stream until stopped while Turn 2 waits in queue.";
constexpr char kTurn1Partial[] = "Turn 1 partial before stop ";

constexpr char kTurn2Prompt[] = "Turn 2: queued behind Turn 1, drains right after /stop.";
constexpr char kTurn2Partial[] = "Turn 2 drained ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 drained settled.";

constexpr char kTurn3Prompt[] = "Turn 3: clean follow-up after queued stop drain.";
constexpr char kTurn3Partial[] = "Turn 3 follow-up ";
constexpr char kTurn3Suffix[] = "done.";
constexpr char kTurn3Answer[] = "Turn 3 follow-up done.";

std::size_t outbox_row_count(store::Store& store) {
    auto tx = store.begin();
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_queued_stop_drain_and_reopen(const char* repo_root) {
    Scratch state("nexus-qstop");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    unsigned stop_requests = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qs-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find("control_request") != std::string_view::npos &&
            line.find("interrupt") != std::string_view::npos) {
            ++stop_requests;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn1Partial + R"("})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qs-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        if (line.find(kTurn3Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qs-t3"}}})",
                make_text_delta(kTurn3Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b810";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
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

        // 1. Submit Turn 1 -> observe open partial stream (open_turn == 1, sends == 1).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        require(server.drivers().session(alpha_sid)->open_turn == 1, "turn 1 is open");

        // 2. Queue Turn 2 behind open Turn 1, then submit /stop through alpha's composer.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1 &&
                           drv->queue[0].text == kTurn2Prompt;
                }),
                "turn 2 queued behind open turn 1");
        require(sends == 1u, "queued turn 2 did not dispatch while turn 1 stayed open");

        desktop.type_and_submit(alpha, "/stop");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return stop_requests == 1u && sends == 2u && drv && drv->open_turn == 2 &&
                           drv->queue.empty() && view &&
                           is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }),
                "/stop settled turn 1 and immediately drained queued turn 2 in FIFO order");
        desktop.verify_render_clean();

        // Complete drained Turn 2 cleanly.
        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 4 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Partial &&
                           view->committed_entries()[2].text == kTurn2Prompt &&
                           view->committed_entries()[3].text == kTurn2Answer;
                }),
                "drained turn 2 settled cleanly (4 committed entries)");
        require(outbox_row_count(server.store()) == 0u, "zero stuck outbox rows after queued stop drain");
        desktop.verify_render_clean();

        // 3. Submit clean follow-up Turn 3 -> streams & settles cleanly.
        desktop.type_and_submit(alpha, kTurn3Prompt);
        const auto* t3_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 3u && t3_stream &&
                    is_visible_stream_prefix(t3_stream->streaming_text(), kTurn3Partial),
                "turn 3 streamed cleanly");
        enqueue_completion(host, "alpha", kTurn3Suffix, kTurn3Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 6 &&
                           view->committed_entries()[4].text == kTurn3Prompt &&
                           view->committed_entries()[5].text == kTurn3Answer;
                }),
                "turn 3 settled cleanly (6 committed entries)");
        require(outbox_row_count(server.store()) == 0u && sends == 3u &&
                    stop_requests == 1u && host.spawned_specs().size() == 1u,
                "exact dispatch counts with clean outbox and single live driver");
        desktop.verify_render_clean();
    }

    // 4. Full server + desktop reopen: all 6 entries survive verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 6 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Partial &&
                    view->committed_entries()[2].text == kTurn2Prompt &&
                    view->committed_entries()[3].text == kTurn2Answer &&
                    view->committed_entries()[4].text == kTurn3Prompt &&
                    view->committed_entries()[5].text == kTurn3Answer,
                "reopened desktop window preserved all 3 turns verbatim");
        desktop.verify_render_clean();
        require(sends == 3u && stop_requests == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay any turn or /stop");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_queued_stop_drain_and_reopen(argv[1]);
        std::cout << "desktop /stop with queued prompt drain and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
