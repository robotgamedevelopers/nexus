#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: open turn receiving both a peer steer and a queued human Turn 2.";
constexpr char kTurn1Partial[] = "Turn 1 initial stream ";
constexpr char kTurn1Suffix[] = "and boundary settled.";
constexpr char kTurn1Full[] = "Turn 1 initial stream and boundary settled.";

constexpr char kPeerSubject[] = "steer-with-queued-turn2";
constexpr char kPeerBody[] = "peer-steer-arriving-alongside-queued-human-turn-2";
constexpr char kPeerReplyPartial[] = "Handled peer steer before queued Turn 2: ";
constexpr char kPeerReplySuffix[] = "acknowledged.";
constexpr char kPeerReplyFull[] = "Handled peer steer before queued Turn 2: acknowledged.";

constexpr char kTurn2Prompt[] = "Turn 2: queued via desktop composer while Turn 1 and peer steer were in flight.";
constexpr char kTurn2Partial[] = "Queued Turn 2 drained ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Queued Turn 2 drained cleanly.";

std::string extract_uuid(std::string_view line) {
    const auto pos = line.find(R"("uuid":")");
    if (pos == std::string_view::npos) return {};
    const auto start = pos + 8;
    const auto end = line.find('"', start);
    if (end == std::string_view::npos) return {};
    return std::string(line.substr(start, end - start));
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

void test_steer_with_queued_human_prompt_and_reopen(const char* repo_root) {
    Scratch state("nexus-steer-q");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_turn1_sends = 0;
    unsigned alpha_peer_steers = 0;
    unsigned alpha_turn2_sends = 0;
    unsigned beta_sends = 0;
    std::string peer_steer_uuid;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sq-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_steers;
            peer_steer_uuid = extract_uuid(line);
            return {};
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sq-t2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b829";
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

        // Phase 1: Submit Turn 1 on alpha -> observe open partial stream (open_turn == 1, Pulse).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse;
                }),
                "turn 1 is open with CursorLook::Pulse");
        desktop.verify_render_clean();

        // Phase 2: While Turn 1 is open, send BOTH peer steer (beta -> alpha) AND human Turn 2 via composer.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        require(server.bus().send(sreq).status.ok, "peer steer beta -> alpha sent");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return alpha_peer_steers == 1u;
                }),
                "peer steer reached alpha's live driver");
        require(!peer_steer_uuid.empty(), "peer steer carried Claude command uuid");

        // Now queue human Turn 2 via alpha's desktop composer while Turn 1 + steer are in flight.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "human Turn 2 queued cleanly behind open Turn 1 alongside active peer steer");
        require(alpha_turn1_sends == 1u && alpha_peer_steers == 1u && alpha_turn2_sends == 0u &&
                    beta_sends == 0u && host.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "queued Turn 2 not prematurely dispatched and peer steer preserved queue");
        desktop.verify_render_clean();

        // Phase 3: Complete Turn 1 via pre-steer boundary -> command_lifecycle steer ack -> steered reply -> result.
        // Verify queued human Turn 2 drains immediately as Turn 2 (open_turn == 2, queue.empty()).
        enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Full);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 2 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kTurn1Full;
                }),
                "pre-steer boundary kept Turn 1 open and preserved queued Turn 2");
        require(alpha_turn2_sends == 0u, "queued Turn 2 waited until steered Turn 1 finished");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sq-steer"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kPeerReplyPartial));
        const auto* steer_stream = wait_for_stream(desktop, alpha_id);
        require(steer_stream && is_visible_stream_prefix(steer_stream->streaming_text(), kPeerReplyPartial) &&
                    alpha_turn2_sends == 0u,
                "steered peer reply streaming prefix visible while Turn 2 remains queued");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer_steer_uuid + R"("})");
        enqueue_completion(host, "alpha", kPeerReplySuffix, kPeerReplyFull);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return alpha_turn2_sends == 1u && drv && drv->open_turn == 2 && drv->queue.empty() &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                           view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial) &&
                           nexus::app::test::spoken(*view).size() == 4 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kTurn1Full &&
                           nexus::app::test::spoken(*view)[2].text == kPeerReplyFull &&
                           nexus::app::test::spoken(*view)[3].text == kTurn2Prompt;
                }, 64),
                "queued human Turn 2 drained immediately on Turn 1 settlement and began streaming");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 && drv->queue.empty() &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 5 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kTurn1Full &&
                           nexus::app::test::spoken(*view)[2].text == kPeerReplyFull &&
                           nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                           nexus::app::test::spoken(*view)[4].text == kTurn2Full;
                }),
                "queued Turn 2 settled cleanly in exact order after steered Turn 1");
        const auto* beta_view = desktop.transcript(beta_id);
        require((!beta_view || (nexus::app::test::spoken(*beta_view).empty() && beta_view->streaming_text().empty())) &&
                    count_pending_outbox_rows(server.store()) == 0u && beta_sends == 0u,
                "zero cross-session bleed onto beta and zero stuck outbox rows");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves all 5 entries verbatim with zero replay.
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
                    nexus::app::test::spoken(*view).size() == 5 &&
                    nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                    nexus::app::test::spoken(*view)[1].text == kTurn1Full &&
                    nexus::app::test::spoken(*view)[2].text == kPeerReplyFull &&
                    nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                    nexus::app::test::spoken(*view)[4].text == kTurn2Full &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || !status->has_terminal_error),
                "reopen preserved settled history verbatim");
        const auto* beta_view = desktop.transcript(beta_id);
        require(!beta_view || (nexus::app::test::spoken(*beta_view).empty() && beta_view->streaming_text().empty()),
                "reopen kept beta clean with zero bleed");
        require(alpha_turn1_sends == 1u && alpha_peer_steers == 1u && alpha_turn2_sends == 1u &&
                    beta_sends == 0u && host.spawned_specs().size() == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen did not replay Turn 1, peer steer, or queued Turn 2");
        desktop.verify_render_clean();
    }

    std::cout << "desktop steer + queued prompt: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_steer_with_queued_human_prompt_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
