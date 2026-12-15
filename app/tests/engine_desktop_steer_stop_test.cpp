#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: stream until mid-turn peer steer and /stop.";
constexpr char kTurn1Partial[] = "Turn 1 partial before steer and stop ";

constexpr char kPeerSubject[] = "mid-turn-steer";
constexpr char kPeerBody[] = "peer-bus-steer-before-user-stop";

constexpr char kTurn2Prompt[] = "Turn 2: continue cleanly after steer + /stop.";
constexpr char kTurn2Partial[] = "Turn 2 after steer and stop ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 after steer and stop settled.";

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    require(tx != nullptr, "begin_read on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_steer_stop_interaction_and_reopen(const char* repo_root) {
    Scratch state("nexus-steer-stop");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_human_sends = 0;
    unsigned alpha_peer_steers = 0;
    unsigned stop_requests = 0;
    unsigned beta_sends = 0;
    std::string peer_steer_uuid;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ss-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_steers;
            const auto pos = line.find(R"("uuid":")");
            if (pos != std::string_view::npos) {
                const auto start = pos + 8;
                const auto end = line.find('"', start);
                if (end != std::string_view::npos) {
                    peer_steer_uuid.assign(line.substr(start, end - start));
                }
            }
            return {};
        }
        if (line.find("control_request") != std::string_view::npos &&
            line.find("interrupt") != std::string_view::npos) {
            ++stop_requests;
            std::vector<std::string> out;
            if (!peer_steer_uuid.empty()) {
                out.push_back(std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                              peer_steer_uuid + R"("})");
            }
            out.push_back(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
            out.push_back(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
            out.push_back(std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                          kTurn1Partial + R"("})");
            return out;
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ss-t2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b825";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Submit Turn 1 on alpha and observe open partial stream (open_turn == 1, CursorLook::Pulse).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_human_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse;
                }),
                "turn 1 is open with CursorLook::Pulse");
        desktop.verify_render_clean();

        // Phase 2: Send peer bus message beta -> alpha while Turn 1 is open, then submit /stop via composer.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        const auto receipt = server.bus().send(sreq);
        require(receipt.status.ok, "peer bus send beta -> alpha succeeded while turn 1 open");

        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return alpha_peer_steers == 1u;
                }),
                "peer bus message steered mid-turn to alpha");
        require(!peer_steer_uuid.empty() && server.drivers().session(alpha_sid)->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "turn 1 stayed open with Pulse after mid-turn peer steer");
        desktop.verify_render_clean();

        const auto* pending = server.drivers().session(alpha_sid);
        require(pending && pending->in_flight_steers.size() == 1u && pending->delivered_steers.empty(),
                "peer steer awaits driver acknowledgment");
        const auto steer_id = pending->in_flight_steers.front();
        desktop.type_and_submit(alpha, "/stop");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return stop_requests == 1u && drv && drv->open_turn == 0 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Partial;
                }),
                "/stop after mid-turn peer steer sent interrupt, settled turn 1, and returned alpha to Grey/Idle");
        const auto* stopped = server.drivers().session(alpha_sid);
        require(stopped && stopped->in_flight_steers.empty() && stopped->delivered_steers.size() == 1u &&
                    stopped->delivered_steers.front() == steer_id,
                "interrupt-time acknowledgment delivered the original steer exactly once");
        const auto* post_stop_status = desktop.shell().session_status_for(alpha_id);
        require(count_pending_outbox_rows(server.store()) == 0u &&
                    alpha_human_sends == 1u && alpha_peer_steers == 1u &&
                    stop_requests == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == 1u &&
                    (!post_stop_status || (!post_stop_status->has_terminal_error && !post_stop_status->driver_down)),
                "post-stop state has zero stuck outbox rows, zero errors, and zero duplicate sends");
        desktop.verify_render_clean();

        // Phase 3: Immediately submit human Turn 2 on alpha -> streams & settles cleanly.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_human_sends == 2u && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "turn 2 streamed cleanly after peer steer + /stop");
        require(server.drivers().session(alpha_sid)->open_turn == 2 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "turn 2 is open with CursorLook::Pulse");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 4 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Partial &&
                           view->committed_entries()[2].text == kTurn2Prompt &&
                           view->committed_entries()[3].text == kTurn2Answer;
                }),
                "turn 2 settled cleanly after steer + /stop");
        const auto* beta_view = desktop.transcript(beta_id);
        require((!beta_view || (beta_view->committed_entries().empty() && beta_view->streaming_text().empty())) &&
                    count_pending_outbox_rows(server.store()) == 0u && beta_sends == 0u,
                "zero cross-session bleed onto beta and zero stuck outbox rows");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves settled history verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopen kept alpha and beta session identities");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* view = desktop.transcript(alpha_id);
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == 4 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Partial &&
                    view->committed_entries()[2].text == kTurn2Prompt &&
                    view->committed_entries()[3].text == kTurn2Answer &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || !status->has_terminal_error),
                "reopen preserved settled history verbatim");
        const auto* beta_view = desktop.transcript(beta_id);
        require(!beta_view || (beta_view->committed_entries().empty() && beta_view->streaming_text().empty()),
                "reopen kept beta clean with zero bleed");
        require(alpha_human_sends == 2u && alpha_peer_steers == 1u && stop_requests == 1u &&
                    beta_sends == 0u && host.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen did not replay Turn 1, peer steer, /stop, or Turn 2");
        desktop.verify_render_clean();
    }

    std::cout << "desktop steer + /stop: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_steer_stop_interaction_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
