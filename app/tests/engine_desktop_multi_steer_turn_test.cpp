#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: handle two peer steers inside one open turn.";
constexpr char kTurn1Partial[] = "Turn 1 initial stream ";
constexpr char kTurn1Suffix[] = "and boundary settled.";
constexpr char kTurn1Full[] = "Turn 1 initial stream and boundary settled.";

constexpr char kPeer1Subject[] = "beta-steer-1";
constexpr char kPeer1Body[] = "peer-steer-one-from-beta-during-turn-1";

constexpr char kPeer2Subject[] = "gamma-steer-2";
constexpr char kPeer2Body[] = "peer-steer-two-from-gamma-during-turn-1";

constexpr char kSteerReplyPartial[] = "Handled both beta and gamma steers: ";
constexpr char kSteerReplySuffix[] = "all acknowledged.";
constexpr char kSteerReplyFull[] = "Handled both beta and gamma steers: all acknowledged.";

constexpr char kTurn2Prompt[] = "Turn 2: follow-up after dual-steer turn settled.";
constexpr char kTurn2Partial[] = "Turn 2 after dual steer ";
constexpr char kTurn2Suffix[] = "done.";
constexpr char kTurn2Full[] = "Turn 2 after dual steer done.";

std::string extract_uuid(std::string_view line) {
    const auto pos = line.find(R"("uuid":")");
    if (pos == std::string_view::npos) return {};
    const auto start = pos + 8;
    const auto end = line.find('"', start);
    if (end == std::string_view::npos) return {};
    return std::string(line.substr(start, end - start));
}

void test_dual_peer_steers_in_one_open_turn(const char* repo_root) {
    Scratch state("nexus-multisteer");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_human_sends = 0;
    unsigned alpha_peer1_steers = 0;
    unsigned alpha_peer2_steers = 0;
    unsigned beta_sends = 0;
    unsigned gamma_sends = 0;
    std::string peer1_uuid;
    std::string peer2_uuid;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat == "gamma") {
            ++gamma_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeer1Body) != std::string_view::npos) {
            ++alpha_peer1_steers;
            peer1_uuid = extract_uuid(line);
            return {};
        }
        if (line.find(kPeer2Body) != std::string_view::npos) {
            ++alpha_peer2_steers;
            peer2_uuid = extract_uuid(line);
            return {};
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-t2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b828";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        gamma_id = gamma.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
                    alpha_id != beta_id && alpha_id != gamma_id && beta_id != gamma_id,
                "alpha, beta, and gamma have distinct primary sessions");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Submit Turn 1 on alpha -> observe open partial stream (open_turn == 1, Pulse).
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

        // Phase 2: Send peer steer 1 (beta -> alpha) AND peer steer 2 (gamma -> alpha) while Turn 1 is open.
        bus::SendRequest sreq1;
        sreq1.from_ai = "beta";
        sreq1.to = "alpha";
        sreq1.subject = kPeer1Subject;
        sreq1.body = kPeer1Body;
        require(server.bus().send(sreq1).status.ok, "peer steer 1 beta -> alpha sent");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return alpha_peer1_steers == 1u;
                }),
                "peer steer 1 reached alpha's live driver");

        const auto* first = server.drivers().session(alpha_sid);
        require(first && first->in_flight_steers.size() == 1u && first->delivered_steers.empty(),
                "first steer awaits acknowledgment");
        const auto first_id = first->in_flight_steers.front();

        bus::SendRequest sreq2;
        sreq2.from_ai = "gamma";
        sreq2.to = "alpha";
        sreq2.subject = kPeer2Subject;
        sreq2.body = kPeer2Body;
        require(server.bus().send(sreq2).status.ok, "peer steer 2 gamma -> alpha sent");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return alpha_peer2_steers == 1u;
                }),
                "peer steer 2 reached alpha's live driver");

        require(!peer1_uuid.empty() && !peer2_uuid.empty() && peer1_uuid != peer2_uuid &&
                    alpha_human_sends == 1u && alpha_peer1_steers == 1u && alpha_peer2_steers == 1u &&
                    beta_sends == 0u && gamma_sends == 0u && host.spawned_specs().size() == 1u &&
                    server.drivers().session(alpha_sid)->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "both peer steers delivered with distinct uuids while turn 1 stayed open");
        desktop.verify_render_clean();

        const auto* both = server.drivers().session(alpha_sid);
        require(both && both->in_flight_steers.size() == 2u && both->delivered_steers.empty(),
                "both steers await acknowledgment");
        const auto& pending = both->in_flight_steers;
        const auto second_id = pending.front() == first_id ? pending.back() : pending.front();
        require(second_id != first_id && (pending.front() == first_id || pending.back() == first_id),
                "second steer has its own delivery ID");

        // Pre-steer boundary result closes initial stream leg while keeping open_turn == 1 for the 2 steers.
        enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Full);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 2 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kTurn1Full;
                }),
                "pre-steer boundary kept turn 1 open awaiting both steer acks");
        desktop.verify_render_clean();

        // Acknowledge steer 1 + steer 2 via command_lifecycle and emit combined steered reply -> Turn 1 settles.
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer1_uuid + R"("})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 &&
                           drv->delivered_steers == std::vector<std::uint64_t>{first_id} &&
                           drv->in_flight_steers == std::vector<std::uint64_t>{second_id};
                }),
                "first acknowledgment leaves only the second steer pending");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer2_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-steers"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kSteerReplyPartial));
        const auto* steer_stream = wait_for_stream(desktop, alpha_id);
        require(steer_stream && is_visible_stream_prefix(steer_stream->streaming_text(), kSteerReplyPartial),
                "dual-steer reply streaming prefix visible");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer1_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer2_uuid + R"("})");
        enqueue_completion(host, "alpha", kSteerReplySuffix, kSteerReplyFull);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 3 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kTurn1Full &&
                           nexus::app::test::spoken(*view)[2].text == kSteerReplyFull;
                }),
                "Turn 1 settled cleanly after both peer steers acked and completed");
        desktop.verify_render_clean();

        const auto* settled = server.drivers().session(alpha_sid);
        require(settled && settled->in_flight_steers.empty() &&
                    settled->delivered_steers == std::vector<std::uint64_t>{first_id, second_id},
                "started and completed events confirm each steer exactly once");

        // Phase 3: Submit follow-up Turn 2 on alpha -> streams & settles cleanly with zero bleed onto beta/gamma.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_human_sends == 2u && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "turn 2 streamed cleanly after dual-steer turn");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           nexus::app::test::spoken(*view).size() == 5 &&
                           nexus::app::test::spoken(*view)[0].text == kTurn1Prompt &&
                           nexus::app::test::spoken(*view)[1].text == kTurn1Full &&
                           nexus::app::test::spoken(*view)[2].text == kSteerReplyFull &&
                           nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                           nexus::app::test::spoken(*view)[4].text == kTurn2Full;
                }),
                "turn 2 settled cleanly after dual-steer turn");
        const auto* beta_view = desktop.transcript(beta_id);
        const auto* gamma_view = desktop.transcript(gamma_id);
        require((!beta_view || (nexus::app::test::spoken(*beta_view).empty() && beta_view->streaming_text().empty())) &&
                    (!gamma_view || (nexus::app::test::spoken(*gamma_view).empty() && gamma_view->streaming_text().empty())) &&
                    beta_sends == 0u && gamma_sends == 0u,
                "zero cross-session bleed onto beta or gamma");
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
        const auto gamma = desktop.tab("gamma");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id && gamma.session_id == gamma_id,
                "reopen kept alpha, beta, and gamma session identities");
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
                    nexus::app::test::spoken(*view)[2].text == kSteerReplyFull &&
                    nexus::app::test::spoken(*view)[3].text == kTurn2Prompt &&
                    nexus::app::test::spoken(*view)[4].text == kTurn2Full &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || !status->has_terminal_error),
                "reopen preserved settled history verbatim");
        const auto* beta_view = desktop.transcript(beta_id);
        const auto* gamma_view = desktop.transcript(gamma_id);
        require((!beta_view || (nexus::app::test::spoken(*beta_view).empty() && beta_view->streaming_text().empty())) &&
                    (!gamma_view || (nexus::app::test::spoken(*gamma_view).empty() && gamma_view->streaming_text().empty())),
                "reopen kept beta and gamma clean with zero bleed");
        require(alpha_human_sends == 2u && alpha_peer1_steers == 1u && alpha_peer2_steers == 1u &&
                    beta_sends == 0u && gamma_sends == 0u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1, dual steers, or Turn 2");
        desktop.verify_render_clean();
    }

    std::cout << "desktop multi-steer turn: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_dual_peer_steers_in_one_open_turn(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
