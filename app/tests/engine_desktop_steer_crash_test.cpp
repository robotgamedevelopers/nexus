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

constexpr char kTurn1Prompt[] = "Alpha, begin turn one before peer steer.";
constexpr char kTurn1Partial[] = "Alpha turn one ";

constexpr char kPeerSubject[] = "midturn-steer";
constexpr char kPeerBody[] = "beta-peer-steer-before-crash";

constexpr char kTurn2Prompt[] = "Alpha, recover cleanly after steer crash.";
constexpr char kTurn2Partial[] = "Recovered cleanly ";
constexpr char kTurn2Tail[] = "after steer crash.";
constexpr char kTurn2Answer[] = "Recovered cleanly after steer crash.";

void test_desktop_steer_crash(const char* repo_root) {
    Scratch state("nexus-steer-crash");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned steer_sends = 0;
    unsigned turn2_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-m1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++steer_sends;
            // Deliberately emit no ack/output: the driver will crash with exit 137 before acking steer.
            return {};
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-m2"}}})",
                make_text_delta(kTurn2Partial),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b803";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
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

        // 1. Submit Turn 1 on alpha and verify open partial stream + Pulse cursor.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streamed visible partial text");
        const auto* drv1 = server.drivers().session(alpha_sid);
        require(drv1 && drv1->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "turn 1 open_turn == 1 with Pulse cursor");
        desktop.verify_render_clean();

        // 2. Send peer bus message beta -> alpha while Turn 1 is open (steered mid-turn),
        //    then crash alpha's driver with exit 137 before any steer ack arrives.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        require(server.bus().send(sreq).status.ok, "peer bus send beta -> alpha succeeded");

        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return steer_sends == 1u;
                }),
                "peer message steered mid-turn to alpha's open driver");

        const auto* pending = server.drivers().session(alpha_sid);
        require(pending && pending->in_flight_steers.size() == 1u && pending->delivered_steers.empty(),
                "peer steer awaits driver acknowledgment");
        host.inject_exit("alpha", 137);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_down &&
                           drv->last_turn_errored && drv->last_exit_status == 137 &&
                           st && st->driver_down && st->has_terminal_error &&
                           st->last_exit_status == 137;
                }),
                "mid-steer exit 137 closed turn 1 and surfaced driver_down + terminal error");
        const auto* crashed = server.drivers().session(alpha_sid);
        require(crashed && crashed->delivered_steers.empty(),
                "driver exit without acknowledgment did not confirm the peer steer");
        require(desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Red,
                "alpha cursor transitioned to Red after exit 137");
        const auto banner = desktop.shell().active_session_status_banner();
        require(banner.has_value() && banner->active && !banner->summary.empty(),
                "visible SessionStatusBanner surfaced after steer crash");
        desktop.verify_render_clean();

        // Pump again to confirm zero silent replay after crash.
        (void)server.tick_bus();
        desktop.pump();
        require(turn1_sends == 1u && steer_sends == 1u && host.spawned_specs().size() == 1u,
                "steer crash did not silently replay Turn 1 or respawn driver");

        // 3. Submit recovery Turn 2 (spawns fresh driver #2) -> streams & settles cleanly.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return turn2_sends == 1u && host.spawned_specs().size() == 2u &&
                           v && is_visible_stream_prefix(v->streaming_text(), kTurn2Partial);
                }),
                "recovery Turn 2 spawned driver #2 and streamed partial reply");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* v = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->driver_alive && !drv->driver_down &&
                           !drv->last_turn_errored &&
                           st && st->driver_alive && !st->driver_down && !st->has_terminal_error &&
                           v && v->streaming_text().empty() &&
                           v->committed_entries().size() >= 2 &&
                           v->committed_entries().back().kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries().back().closed &&
                           v->committed_entries().back().text == kTurn2Answer;
                }),
                "recovery Turn 2 settled cleanly and cleared driver_down + terminal error");
        const auto cleared_banner = desktop.shell().active_session_status_banner();
        require(!cleared_banner.has_value() || !cleared_banner->active,
                "recovery Turn 2 cleared active error banner");
        desktop.verify_render_clean();

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present after recovery");
        settled_entries = view->committed_entries();
        require(settled_entries.size() >= 2 &&
                    settled_entries[settled_entries.size() - 2].kind == window::TranscriptEntryKind::Person &&
                    settled_entries[settled_entries.size() - 2].text == kTurn2Prompt &&
                    settled_entries.back().kind == window::TranscriptEntryKind::Ai &&
                    settled_entries.back().closed &&
                    settled_entries.back().text == kTurn2Answer,
                "settled transcript ends with recovery Turn 2 prompt and answer");
    }

    // 4. Full server + desktop reopen -> settled history persists verbatim with zero replay.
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
        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_entries.size(),
                "reopened alpha transcript preserved exact entry count");
        for (std::size_t i = 0; i < settled_entries.size(); ++i) {
            require(view->committed_entries()[i].kind == settled_entries[i].kind &&
                        view->committed_entries()[i].closed == settled_entries[i].closed &&
                        view->committed_entries()[i].text == settled_entries[i].text,
                    "reopened alpha transcript entry matched verbatim");
        }
        require(turn1_sends == 1u && steer_sends == 1u && turn2_sends == 1u &&
                    host.spawned_specs().size() == 2u,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_steer_crash_test <repo-root>");
        }
        test_desktop_steer_crash(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_steer_crash_test: PASS\n";
    return 0;
}
