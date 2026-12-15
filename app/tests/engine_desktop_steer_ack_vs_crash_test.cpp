#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kTurn1Prompt[] = "Alpha, start turn one for acknowledged steer before stop.";
constexpr char kTurn1Partial[] = "Turn one pre-stop ";

constexpr char kPeer1Subject[] = "ack-steer-1";
constexpr char kPeer1Body[] = "beta-steer-one-acked-before-stop";

constexpr char kTurn2Prompt[] = "Alpha, start turn two for unconfirmed steer before crash.";
constexpr char kTurn2Partial[] = "Turn two pre-crash ";

constexpr char kPeer2Subject[] = "unconfirmed-steer-2";
constexpr char kPeer2Body[] = "beta-steer-two-unconfirmed-crash";

constexpr char kTurn3Prompt[] = "Alpha, recover on turn three after crash.";
constexpr char kTurn3Partial[] = "Recovered on ";
constexpr char kTurn3Tail[] = "turn three.";
constexpr char kTurn3Answer[] = "Recovered on turn three.";

std::string extract_uuid(std::string_view line) {
    const auto pos = line.find(R"("uuid":")");
    if (pos == std::string_view::npos) return {};
    const auto start = pos + 8;
    const auto end = line.find('"', start);
    if (end == std::string_view::npos) return {};
    return std::string(line.substr(start, end - start));
}

void test_desktop_steer_ack_vs_crash(const char* repo_root) {
    Scratch state("nexus-steer-ack-crash");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned turn3_sends = 0;
    unsigned steer1_sends = 0;
    unsigned steer2_sends = 0;
    unsigned stop_requests = 0;
    std::string peer1_uuid;
    std::string peer2_uuid;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sac-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeer1Body) != std::string_view::npos) {
            ++steer1_sends;
            peer1_uuid = extract_uuid(line);
            return {};
        }
        if (line.find("control_request") != std::string_view::npos &&
            line.find("interrupt") != std::string_view::npos) {
            ++stop_requests;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                    kTurn1Partial + R"("})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sac-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        if (line.find(kPeer2Body) != std::string_view::npos) {
            ++steer2_sends;
            peer2_uuid = extract_uuid(line);
            // Deliberately emit no ack: driver crashes before confirming steer 2.
            return {};
        }
        if (line.find(kTurn3Prompt) != std::string_view::npos) {
            ++turn3_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sac-t3"}}})",
                make_text_delta(kTurn3Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b805";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t steer1_id = 0;
    std::uint64_t steer2_id = 0;
    std::vector<window::TranscriptEntry> settled_entries;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha primary session provisioned");

        // === Case A: Acknowledged peer steer before /stop ===
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streamed partial text");

        bus::SendRequest sreq1;
        sreq1.from_ai = "beta";
        sreq1.to = "alpha";
        sreq1.subject = kPeer1Subject;
        sreq1.body = kPeer1Body;
        require(server.bus().send(sreq1).status.ok, "peer steer 1 beta -> alpha queued");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return steer1_sends == 1u && !peer1_uuid.empty();
                }),
                "peer steer 1 delivered mid-turn to alpha");

        const auto* pending1 = server.drivers().session(alpha_sid);
        require(pending1 && pending1->in_flight_steers.size() == 1u &&
                    pending1->delivered_steers.empty(),
                "steer 1 awaits driver acknowledgment in in_flight_steers");
        steer1_id = pending1->in_flight_steers.front();

        // Acknowledge steer 1 via command_lifecycle started/completed BEFORE /stop.
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer1_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer1_uuid + R"("})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->in_flight_steers.empty() &&
                           drv->delivered_steers.size() == 1u &&
                           drv->delivered_steers.front() == steer1_id;
                }),
                "command_lifecycle ack moved steer 1 from in_flight_steers to delivered_steers");

        desktop.type_and_submit(alpha, "/stop");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* v = desktop.transcript(alpha_id);
                    return stop_requests == 1u && drv && drv->open_turn == 0 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           v && v->streaming_text().empty() && v->committed_entries().size() >= 2;
                }),
                "/stop settled turn 1 cleanly after acknowledged steer 1");
        const auto* post_stop = server.drivers().session(alpha_sid);
        require(post_stop && post_stop->in_flight_steers.empty() &&
                    post_stop->delivered_steers.size() == 1u &&
                    post_stop->delivered_steers.front() == steer1_id &&
                    steer1_sends == 1u,
                "post-stop state retained steer 1 as delivered exactly once without redelivery");
        desktop.verify_render_clean();

        // === Case B: Unconfirmed peer steer on exit 137 crash ===
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return turn2_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kTurn2Partial);
                }),
                "turn 2 streamed partial text on live driver #1");

        bus::SendRequest sreq2;
        sreq2.from_ai = "beta";
        sreq2.to = "alpha";
        sreq2.subject = kPeer2Subject;
        sreq2.body = kPeer2Body;
        require(server.bus().send(sreq2).status.ok, "peer steer 2 beta -> alpha queued");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return steer2_sends == 1u && !peer2_uuid.empty();
                }),
                "peer steer 2 delivered mid-turn to alpha");

        const auto* pending2 = server.drivers().session(alpha_sid);
        require(pending2 && pending2->in_flight_steers.size() == 1u &&
                    pending2->delivered_steers.empty(),
                "steer 2 sits unconfirmed in in_flight_steers for turn 2");
        steer2_id = pending2->in_flight_steers.front();
        require(steer2_id != steer1_id, "steer 2 has distinct id from steer 1");

        // Crash alpha with exit 137 BEFORE any command_lifecycle ack for steer 2.
        host.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_turn_errored && drv->last_exit_status == 137 &&
                           st && st->driver_down && st->has_terminal_error &&
                           st->last_exit_status == 137;
                }),
                "exit 137 closed turn 2 and surfaced driver_down + terminal error");
        const auto* crashed = server.drivers().session(alpha_sid);
        require(crashed && crashed->delivered_steers.empty(),
                "crash without ack did NOT confirm steer 2 into delivered_steers");
        require(desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Red,
                "alpha cursor transitioned to Red on exit 137");
        const auto banner = desktop.shell().active_session_status_banner();
        require(banner.has_value() && banner->active && !banner->summary.empty(),
                "visible error banner surfaced after unconfirmed-steer crash");
        require(host.spawned_specs().size() == 1u, "crash did not silently respawn driver");
        desktop.verify_render_clean();

        // === Case C: Recovery Turn 3 clears error banner and settles cleanly ===
        desktop.type_and_submit(alpha, kTurn3Prompt);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return turn3_sends == 1u && host.spawned_specs().size() == 2u &&
                           v && is_visible_stream_prefix(v->streaming_text(), kTurn3Partial);
                }),
                "recovery Turn 3 spawned driver #2 and streamed partial reply");
        enqueue_completion(host, "alpha", kTurn3Tail, kTurn3Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* v = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_alive && !drv->driver_down &&
                           !drv->last_turn_errored &&
                           st && st->driver_alive && !st->driver_down && !st->has_terminal_error &&
                           v && v->streaming_text().empty() && !v->committed_entries().empty() &&
                           v->committed_entries().back().kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries().back().closed &&
                           v->committed_entries().back().text == kTurn3Answer;
                }),
                "recovery Turn 3 settled cleanly and cleared error state");
        const auto cleared_banner = desktop.shell().active_session_status_banner();
        require(!cleared_banner.has_value() || !cleared_banner->active,
                "recovery Turn 3 cleared active error banner");
        const auto* recovered = server.drivers().session(alpha_sid);
        require(recovered && recovered->in_flight_steers.empty() &&
                    recovered->delivered_steers.empty(),
                "post-recovery turn 3 has clean steer state");
        desktop.verify_render_clean();

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present after recovery");
        settled_entries = view->committed_entries();
    }

    // === Full server + desktop reopen ===
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        (void)server.tick_bus();
        desktop.pump();
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "reopened roster retained alpha session identity");
        const auto* reopened_drv = server.drivers().session(std::to_string(alpha_id));
        require(reopened_drv && reopened_drv->in_flight_steers.empty() &&
                    reopened_drv->delivered_steers.empty(),
                "reopened driver_session preserved clean steer state");
        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_entries.size(),
                "reopened transcript preserved exact entry count");
        for (std::size_t i = 0; i < settled_entries.size(); ++i) {
            require(view->committed_entries()[i].kind == settled_entries[i].kind &&
                        view->committed_entries()[i].closed == settled_entries[i].closed &&
                        view->committed_entries()[i].text == settled_entries[i].text,
                    "reopened transcript entry matched verbatim");
        }
        require(turn1_sends == 1u && turn2_sends == 1u && turn3_sends == 1u &&
                    steer1_sends == 1u && steer2_sends == 1u &&
                    host.spawned_specs().size() == 2u,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_steer_ack_vs_crash_test <repo-root>");
        }
        test_desktop_steer_ack_vs_crash(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_steer_ack_vs_crash_test: PASS\n";
    return 0;
}
