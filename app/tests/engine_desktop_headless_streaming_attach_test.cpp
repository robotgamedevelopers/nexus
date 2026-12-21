#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kPeerBody[] = "headless-midstream-peer-prompt";
constexpr char kPeerChunk1[] = "Beta headless partial ";
constexpr char kPeerChunk2[] = "continued live after desktop attached.";
constexpr char kPeerFullAnswer[] = "Beta headless partial continued live after desktop attached.";

std::string find_ai_sid(const drivers::DriverSessionManager& drivers, std::string_view ai_name) {
    for (const auto& sid : drivers.session_ids()) {
        const auto* snap = drivers.session(sid);
        if (snap && snap->config.ai_name == ai_name) return sid;
    }
    return {};
}

void test_headless_midstream_attach_and_reopen(const char* repo_root) {
    Scratch state("nexus-hlstream");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned beta_peer_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta" && line.find(kPeerBody) != std::string_view::npos) {
            ++beta_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"hls-1"}}})",
                make_text_delta(kPeerChunk1),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b812";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t beta_id = 0;
    {
        // 1. Boot UnifiedServerEngine completely headless.
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh headless server: " + opening.what);
        require(server.server_sync() == nullptr && host.spawned_specs().empty(),
                "server booted headless with zero window sync and zero spawned drivers");

        // 2. Deliver peer prompt alpha -> beta while headless and observe open partial stream (Turn 1 STILL OPEN).
        const std::string beta_sid = find_ai_sid(server.drivers(), "beta");
        require(!beta_sid.empty(), "beta primary session provisioned headless");
        require(server.drivers().start_driver(beta_sid).is_ok(), "start beta mock driver headless");

        bus::SendRequest sreq;
        sreq.from_ai = "alpha";
        sreq.to = "beta";
        sreq.subject = "headless-midstream";
        sreq.body = kPeerBody;
        require(server.bus().send(sreq).status.ok, "peer bus send alpha -> beta succeeded headless");

        for (unsigned i = 0; i < 16; ++i) {
            (void)server.tick_bus();
            server.pump_sync();
            const auto* snap = server.drivers().session(beta_sid);
            if (beta_peer_sends == 1u && snap && snap->open_turn == 1 && !snap->growing_text.empty()) {
                break;
            }
        }
        const auto* headless_snap = server.drivers().session(beta_sid);
        require(beta_peer_sends == 1u && host.spawned_specs().size() == 1u &&
                    headless_snap && headless_snap->open_turn == 1 &&
                    is_visible_stream_prefix(headless_snap->growing_text, kPeerChunk1),
                "beta is mid-stream with open_turn == 1 while completely headless");
        require(server.server_sync() == nullptr, "still headless before first desktop attach");

        // 3. Attach Desktop for the first time MID-STREAM -> select beta -> verify Pulse + live open stream.
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();
        const auto beta = desktop.tab("beta");
        beta_id = beta.session_id;
        require(std::to_string(beta_id) == beta_sid, "desktop beta tab bound to headless beta session");
        desktop.select(beta);

        const auto* stream = wait_for_stream(desktop, beta_id);
        require(stream && is_visible_stream_prefix(stream->streaming_text(), kPeerChunk1),
                "late mid-stream desktop attach immediately showed live partial stream");
        require(desktop.pump_until([&] {
                    const auto cs = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* drv = server.drivers().session(beta_sid);
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse;
                }),
                "late mid-stream desktop attach showed open_turn == 1 and CursorLook::Pulse");
        desktop.verify_render_clean();

        // 4. Emit continuation chunk + Done while attached -> settles cleanly to exact combined reply.
        enqueue_completion(host, "beta", kPeerChunk2, kPeerFullAnswer);
        require(desktop.pump_until([&] {
                    const auto cs = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text.find(kPeerBody) != std::string::npos &&
                           view->committed_entries()[1].text == kPeerFullAnswer;
                }),
                "mid-stream attached turn settled cleanly (Pulse -> Grey) with exact combined reply");
        desktop.verify_render_clean();
    }

    // 5. Full server + desktop reopen: preserves Turn 1 verbatim with zero replay.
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
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                    view->committed_entries()[0].text.find(kPeerBody) != std::string::npos &&
                    view->committed_entries()[1].text == kPeerFullAnswer,
                "reopened desktop window preserved combined headless+live Turn 1 verbatim");
        desktop.verify_render_clean();
        require(beta_peer_sends == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay peer Turn 1");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_headless_midstream_attach_and_reopen(argv[1]);
        std::cout << "desktop headless mid-stream attach and reopen: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
