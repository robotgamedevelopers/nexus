#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: run a tool call before taking peer mail.";
constexpr char kPreToolText[] = "Running tool check ";
constexpr char kPostToolPartial[] = "Tool check finished: ";
constexpr char kPostToolSuffix[] = "all clear.";
constexpr char kPostToolFull[] = "Tool check finished: all clear.";

constexpr char kPeer1Subject[] = "mid-tool-ping";
constexpr char kPeer1Body[] = "peer-bus-message-arrived-during-tool-call";
constexpr char kPeer1ReplyPartial[] = "Acknowledged mid-tool peer ping: ";
constexpr char kPeer1ReplySuffix[] = "received.";
constexpr char kPeer1ReplyFull[] = "Acknowledged mid-tool peer ping: received.";

constexpr char kPeer2Subject[] = "post-tool-followup";
constexpr char kPeer2Body[] = "peer-bus-followup-after-turn-one";
constexpr char kPeer2Partial[] = "Alpha answered follow-up peer mail: ";
constexpr char kPeer2Suffix[] = "done.";
constexpr char kPeer2Full[] = "Alpha answered follow-up peer mail: done.";

void test_peer_during_tool_call(const char* repo_root) {
    Scratch state("nexus-peer-tc");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_human_sends = 0;
    unsigned alpha_peer1_steers = 0;
    unsigned alpha_peer2_sends = 0;
    unsigned beta_sends = 0;
    std::string peer1_steer_uuid;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ptc-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        if (line.find(kPeer1Body) != std::string_view::npos) {
            // Delivered mid-turn via steer_open_turn(..., person=false) while ToolCall is in flight.
            ++alpha_peer1_steers;
            const auto pos = line.find(R"("uuid":")");
            if (pos != std::string_view::npos) {
                const auto start = pos + 8;
                const auto end = line.find('"', start);
                if (end != std::string_view::npos) {
                    peer1_steer_uuid.assign(line.substr(start, end - start));
                }
            }
            return {};
        }
        if (line.find(kPeer2Body) != std::string_view::npos) {
            ++alpha_peer2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ptc-m4"}}})",
                make_text_delta(kPeer2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b824";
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
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Submit Turn 1 on alpha -> pre-tool streaming text -> emit ToolCall.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* pre_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_human_sends == 1u && alpha_peer1_steers == 0u && pre_stream &&
                    is_visible_stream_prefix(pre_stream->streaming_text(), kPreToolText),
                "turn 1 displayed pre-tool streaming prefix");
        require(server.drivers().session(alpha_sid)->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "turn 1 is open with Pulse cursor");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"ptc-tool","content":[{"type":"tool_use","id":"toolu_ptc_1","name":"Bash","input":{"command":"git status"}}]}})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 1 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 3 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kPreToolText &&
                           view->committed_entries()[1].closed &&
                           view->committed_entries()[2].kind == window::TranscriptEntryKind::Tool &&
                           view->committed_entries()[2].text == "Bash: git status";
                }),
                "ToolCall sealed pre-tool text while keeping turn 1 open");
        desktop.verify_render_clean();

        // Phase 2: Send peer bus message beta -> alpha while alpha's ToolCall is IN FLIGHT.
        // BusEngine delivers it via steer_open_turn(person=false) without interrupting ToolCall.
        bus::SendRequest sreq1;
        sreq1.from_ai = "beta";
        sreq1.to = "alpha";
        sreq1.subject = kPeer1Subject;
        sreq1.body = kPeer1Body;
        const auto receipt1 = server.bus().send(sreq1);
        require(receipt1.status.ok, "peer bus send beta -> alpha succeeded mid-tool-call");

        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return alpha_peer1_steers == 1u;
                }),
                "mid-tool-call peer message steered cleanly to alpha's open turn");
        desktop.pump(2);

        const auto* mid_drv = server.drivers().session(alpha_sid);
        const auto* mid_view = desktop.transcript(alpha_id);
        const auto* mid_status = desktop.shell().session_status_for(alpha_id);
        require(mid_drv && mid_drv->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                    alpha_human_sends == 1u && alpha_peer1_steers == 1u &&
                    alpha_peer2_sends == 0u && beta_sends == 0u &&
                    host.spawned_specs().size() == 1u &&
                    mid_view && mid_view->streaming_text().empty() &&
                    mid_view->committed_entries().size() == 3 &&
                    (!mid_status || (!mid_status->has_terminal_error && !mid_status->driver_down)),
                "peer bus steer did not corrupt, interrupt, or re-spawn alpha's in-flight ToolCall");
        desktop.verify_render_clean();

        // Phase 3: Finish ToolResult + post-tool reply, then complete the steered peer reply -> Turn 1 settles.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_ptc_1","is_error":false,"content":"clean"}]}})");
        desktop.pump(2);
        require(server.drivers().session(alpha_sid)->open_turn == 1 && alpha_peer1_steers == 1u,
                "turn 1 still open after ToolResult with zero duplicate peer delivery");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ptc-m2"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kPostToolPartial));
        const auto* post_stream = wait_for_stream(desktop, alpha_id);
        require(post_stream && is_visible_stream_prefix(post_stream->streaming_text(), kPostToolPartial),
                "post-tool streaming prefix visible before Turn 1 completes");
        desktop.verify_render_clean();

        // First result closes the tool-call leg; Claude holds open_turn == 1 while awaiting the steered peer reply.
        enqueue_completion(host, "alpha", kPostToolSuffix, kPostToolFull);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 1 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 4 &&
                           view->committed_entries()[3].text == kPostToolFull;
                }),
                "tool-call leg settled while turn stayed open for steered peer reply");
        desktop.verify_render_clean();

        // Now emit Claude's command_lifecycle ack + reply to the steered peer message -> settles Turn 1 cleanly.
        require(!peer1_steer_uuid.empty(), "mid-tool-call peer steer carried a Claude command uuid");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer1_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ptc-m3"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kPeer1ReplyPartial));
        const auto* steer_stream = wait_for_stream(desktop, alpha_id);
        require(steer_stream && is_visible_stream_prefix(steer_stream->streaming_text(), kPeer1ReplyPartial),
                "steered peer reply streaming prefix visible");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer1_steer_uuid + R"("})");
        enqueue_completion(host, "alpha", kPeer1ReplySuffix, kPeer1ReplyFull);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 5 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kPreToolText &&
                           view->committed_entries()[1].closed &&
                           view->committed_entries()[2].kind == window::TranscriptEntryKind::Tool &&
                           view->committed_entries()[2].text == "Bash: git status" &&
                           view->committed_entries()[3].text == kPostToolFull &&
                           view->committed_entries()[4].text == kPeer1ReplyFull;
                }),
                "Turn 1 settled cleanly after tool-call leg and steered peer reply");
        desktop.verify_render_clean();

        // Send a follow-up peer bus message beta -> alpha now that alpha is idle -> Turn 2.
        bus::SendRequest sreq2;
        sreq2.from_ai = "beta";
        sreq2.to = "alpha";
        sreq2.subject = kPeer2Subject;
        sreq2.body = kPeer2Body;
        const auto receipt2 = server.bus().send(sreq2);
        require(receipt2.status.ok, "follow-up peer bus send beta -> alpha succeeded");

        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return alpha_peer2_sends == 1u && drv && drv->open_turn == 2 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                           view && is_visible_stream_prefix(view->streaming_text(), kPeer2Partial);
                }, 64),
                "follow-up peer bus message opened Turn 2 cleanly on alpha");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kPeer2Suffix, kPeer2Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 7 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kPreToolText &&
                           view->committed_entries()[1].closed &&
                           view->committed_entries()[2].kind == window::TranscriptEntryKind::Tool &&
                           view->committed_entries()[2].text == "Bash: git status" &&
                           view->committed_entries()[3].text == kPostToolFull &&
                           view->committed_entries()[4].text == kPeer1ReplyFull &&
                           view->committed_entries()[5].text.find(kPeer2Body) != std::string::npos &&
                           view->committed_entries()[6].text == kPeer2Full;
                }, 64),
                "peer Turn 2 settled cleanly in exact order after Turn 1");
        const auto* beta_view = desktop.transcript(beta_id);
        require((!beta_view || (beta_view->committed_entries().empty() && beta_view->streaming_text().empty())) &&
                    beta_sends == 0u,
                "zero cross-session bleed onto beta");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves both Turn 1 and peer Turn 2 verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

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
                    view->committed_entries().size() == 7 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kPreToolText &&
                    view->committed_entries()[1].closed &&
                    view->committed_entries()[2].kind == window::TranscriptEntryKind::Tool &&
                    view->committed_entries()[2].text == "Bash: git status" &&
                    view->committed_entries()[3].text == kPostToolFull &&
                    view->committed_entries()[4].text == kPeer1ReplyFull &&
                    view->committed_entries()[5].text.find(kPeer2Body) != std::string::npos &&
                    view->committed_entries()[6].text == kPeer2Full &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || !status->has_terminal_error),
                "reopen preserved Turn 1 and peer Turn 2 verbatim");
        const auto* beta_view = desktop.transcript(beta_id);
        require(!beta_view || (beta_view->committed_entries().empty() && beta_view->streaming_text().empty()),
                "reopen kept beta clean with zero bleed");
        require(alpha_human_sends == 1u && alpha_peer1_steers == 1u && alpha_peer2_sends == 1u &&
                    beta_sends == 0u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1, mid-tool steer, or peer Turn 2");
        desktop.verify_render_clean();
    }

    std::cout << "desktop peer during tool-call: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_peer_during_tool_call(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
