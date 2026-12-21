#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kPeerBody[] = "headless-peer-ping-before-any-window";
constexpr char kPeerAnswer[] = "Beta answered peer ping while completely headless.";

constexpr char kHumanPrompt[] = "Human follow-up after late desktop attach.";
constexpr char kHumanPartial[] = "Beta human follow-up ";
constexpr char kHumanSuffix[] = "settled.";
constexpr char kHumanAnswer[] = "Beta human follow-up settled.";

std::string find_ai_sid(const drivers::DriverSessionManager& drivers, std::string_view ai_name) {
    for (const auto& sid : drivers.session_ids()) {
        const auto* snap = drivers.session(sid);
        if (snap && snap->config.ai_name == ai_name) return sid;
    }
    return {};
}

void test_headless_peer_turn_then_late_desktop_attach(const char* repo_root) {
    Scratch state("nexus-headless");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned beta_peer_sends = 0;
    unsigned beta_human_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "beta") return {};
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++beta_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"hl-peer"}}})",
                make_text_delta(kPeerAnswer),
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kPeerAnswer + R"("})",
            };
        }
        if (line.find(kHumanPrompt) != std::string_view::npos) {
            ++beta_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"hl-human"}}})",
                make_text_delta(kHumanPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b811";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t beta_id = 0;
    {
        // 1. Boot UnifiedServerEngine BEFORE attaching any desktop window.
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh headless server: " + opening.what);
        require(server.server_sync() == nullptr && host.spawned_specs().empty(),
                "server booted headless with zero window sync and zero spawned drivers");

        // 2. Start beta driver & send peer bus message alpha -> beta while completely headless.
        const std::string beta_sid = find_ai_sid(server.drivers(), "beta");
        require(!beta_sid.empty(), "beta primary session provisioned headless");
        require(server.drivers().start_driver(beta_sid).is_ok(), "start beta mock driver headless");

        bus::SendRequest sreq;
        sreq.from_ai = "alpha";
        sreq.to = "beta";
        sreq.subject = "headless-check";
        sreq.body = kPeerBody;
        const auto receipt = server.bus().send(sreq);
        require(receipt.status.ok, "peer bus send alpha -> beta succeeded headless");

        for (unsigned i = 0; i < 16; ++i) {
            (void)server.tick_bus();
            server.pump_sync();
            const auto* snap = server.drivers().session(beta_sid);
            if (beta_peer_sends == 1u && snap && snap->open_turn == 0 && snap->transcript.size() == 2) {
                break;
            }
        }
        const auto* headless_snap = server.drivers().session(beta_sid);
        require(beta_peer_sends == 1u && host.spawned_specs().size() == 1u &&
                    headless_snap && headless_snap->open_turn == 0 &&
                    headless_snap->transcript.size() == 2 &&
                    headless_snap->transcript[0].text.find(kPeerBody) != std::string::npos &&
                    headless_snap->transcript[1].text == kPeerAnswer,
                "beta completed peer bus Turn 1 completely while headless");
        require(server.server_sync() == nullptr, "still zero desktop window attached after headless turn");

        // 3. Attach Desktop for the FIRST time -> select beta -> initial snapshot catches up Turn 1.
        Desktop desktop(server, config);
        const auto beta = desktop.tab("beta");
        beta_id = beta.session_id;
        require(std::to_string(beta_id) == beta_sid,
                "desktop beta tab bound to exact headless beta session_id");
        desktop.select(beta);
        require(desktop.shell().focused_composer_session() == beta_id,
                "selecting beta auto-focused beta composer");

        const auto* filtered = desktop.transcript(beta_id);
        require(filtered && filtered->committed_entries().size() == 1 &&
                    filtered->committed_entries()[0].text == kPeerAnswer,
                "default view receives the answer without the hidden envelope");
        desktop.shell().set_hide_mode(false);
        desktop.pump();
        const auto* view = desktop.transcript(beta_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                    view->committed_entries()[0].text.find(kPeerBody) != std::string::npos &&
                    view->committed_entries()[1].text == kPeerAnswer,
                "showing bus traffic restores both entries from the headless turn");
        desktop.verify_render_clean();

        // 4. Submit human follow-up Turn 2 on beta -> streams & settles cleanly (4 entries total).
        desktop.type_and_submit(beta, kHumanPrompt);
        const auto* t2_stream = wait_for_stream(desktop, beta_id);
        require(beta_human_sends == 1u && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kHumanPartial),
                "human follow-up Turn 2 streamed cleanly on beta");
        enqueue_completion(host, "beta", kHumanSuffix, kHumanAnswer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(beta_id);
                    const auto* drv = server.drivers().session(beta_sid);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           v && v->streaming_text().empty() && v->committed_entries().size() == 4 &&
                           v->committed_entries()[2].text == kHumanPrompt &&
                           v->committed_entries()[3].text == kHumanAnswer;
                }),
                "human follow-up Turn 2 settled cleanly (4 entries total)");
        desktop.verify_render_clean();
    }

    // 5. Full server + desktop reopen: all 4 entries persist verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto beta = desktop.tab("beta");
        require(beta.session_id == beta_id, "reopened roster retained beta session identity");
        desktop.select(beta);

        const auto* view = desktop.transcript(beta_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                    view->committed_entries()[0].text.find(kPeerBody) != std::string::npos &&
                    view->committed_entries()[1].text == kPeerAnswer &&
                    view->committed_entries()[2].text == kHumanPrompt &&
                    view->committed_entries()[3].text == kHumanAnswer,
                "reopened desktop window preserved headless peer Turn 1 and human Turn 2 verbatim");
        desktop.verify_render_clean();
        require(beta_peer_sends == 1u && beta_human_sends == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay peer Turn 1 or human Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_headless_peer_turn_then_late_desktop_attach(argv[1]);
        std::cout << "desktop headless peer turn and late attach: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
