// v1.0.80 Hub::apply and Hub::blankSlate give BOTH stop spellings AI scope.
// Supervisor::resetContext(false) drops all waiting work in just the cleared session.
#include "app/drivers/json.h"
#include "app/engine/engine.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace nexus::app;
namespace fs = std::filesystem;

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

void exercise(const std::string& scenario, const fs::path& dir) {
    const bool stop = scenario == "stop" || scenario == "stop-all";
    const bool steer = scenario == "clear-steer";
    fs::create_directories(dir / "nexus-config");
    std::ofstream(dir / "nexus-config/accounts.json")
        << R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":")" << (steer ? "antigravity" : "claude")
        << R"(","billing":"subscription"}]})";
    std::ofstream(dir / "nexus-config/ais.json")
        << R"({"version":2,"ais":[{"name":"fern","accounts":["fixture"],"admin":true}]})";

    bus::ManualClock clock;
    // v2's driver completes an interrupted turn upon its harness reply.
    drivers::MockProcessHost host([](std::string_view line) -> std::vector<std::string> {
        namespace proto = drivers::proto;
        // Antigravity opens its session before its first prompt (row 2.3): answered as the CLI answers it.
        drivers::JsonValue call;
        if (drivers::parse_json(std::string(line), call).is_ok() && call.get("id") != nullptr &&
            call.get_str("method") == std::string("session/new")) {
            return {R"({"jsonrpc":"2.0","id":)" + call.get("id")->dump() + R"(,"result":{"sessionId":"fixture"}})"};
        }
        if (line != proto::encode_server_message(proto::Stop{1})) return {};
        proto::Done done;
        done.turn = 1;
        done.outcome = proto::Outcome::Stopped;
        return {proto::encode_driver_message(done)};
    });
    sync::MemoryChannelPair link;
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.repo_root = NEXUS_TEST_REPO_ROOT;
    cfg.day1_bridge_nova_clis = false;
    cfg.async_jobs_manual_executor = true;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
#if defined(__linux__)
    if (steer) {
        // The mock host records the wrapped launch without executing the wall helper.
        const auto wall_exec = dir / "nexus-wall-exec";
        std::ofstream(wall_exec) << "#!/bin/sh\nexit 0\n";
        fs::permissions(wall_exec, fs::perms::owner_all);
        cfg.wall_exec_bin = wall_exec.string();
    }
#endif
    cfg.allow_window_prompt = [](const std::string& sid, const std::string& ai) {
        return sid == "42" && ai == "fern";
    };
    engine::UnifiedServerEngine server(cfg);
    const auto opened = server.open();
    require(opened.ok(), "open server " + opened.what);
    auto& manager = server.drivers();
    drivers::SessionConfig sc;
    sc.ai_name = "fern";
    sc.account = "fixture";
    sc.binary = steer ? "/bin/sh" : "/bin/mock";
    sc.include_project_tools = false;
    sc.account_home = (steer ? dir / "harness" / "antigravity" / "fern" : dir / "mock-home").string();
    sc.project_dir = (steer ? dir / "work" / "fern" : dir).string();
    fs::create_directories(sc.account_home);
    fs::create_directories(sc.project_dir);
    for (const std::string sid : {"42", "43"}) {
        sc.session_id = sid;
        sc.harness = steer && sid == "42" ? drivers::Harness::Antigravity : drivers::Harness::Mock;
        require(manager.create_or_update_session(sc).is_ok(), "create " + sid);
        const auto started = manager.start_driver(sid);
        require(started.is_ok(), "start " + sid + " " + started.message());
    }
    require(server.start_sync_channel(link.server_side()).ok(), "start sync");
    engine::UnifiedWindowEngine window(cfg);
    require(window.open(&link.window_side()).ok(), "open window");
    auto* replica = window.window_sync();
    require(replica != nullptr, "window replica");
    const auto pump = [&] {
        for (int i = 0; i < 8; ++i) {
            server.pump_sync();
            require(replica->tick().is_ok(), "window sync");
        }
    };
    pump();
    require(replica->ready(), "replica ready");
    for (const std::string sid : {"42", "43"}) {
        require(manager.submit_prompt(sid, "active").is_ok(), "submit " + sid);
        const auto* snap = manager.session(sid);
        for (int i = 0; i < 4 && snap && snap->open_turn == 0; ++i) (void)manager.poll_session(sid, 0, clock.now_ms());
        require(snap && snap->open_turn == 1, "busy " + sid);
        if (steer && sid == "42") {
            require(manager.begin_mcp_wait(sid, "fixture").is_ok(), "hold steer behind tool");
            require(manager.steer_open_turn(sid, "peer steer", false).is_ok(), "steer");
            require(snap->pending_steers.size() == 1 && snap->queue.empty(), "peer steer waiting");
        } else {
            const bool peer = !stop && sid == "42";
            require(manager.submit_prompt(sid, "waiting", nullptr, peer).is_ok(), "queue " + sid);
            require(snap->queue.size() == 1 && snap->queue.front().is_peer == peer, "queued " + sid);
        }
    }
    const std::string command = stop ? (scenario == "stop" ? "/stop" : "/stop all") : "/clear";
    require(window.submit_session_prompt("42", command).is_ok(), "send " + command);
    pump();
    clock.advance(100);
    (void)server.tick_bus();
    require(replica->pending_command_count() == 0, "command acknowledged");
    const auto* shown = manager.session("42");
    const auto* sibling = manager.session("43");
    require(shown && sibling, "both sessions still present");
    if (stop) {
        for (const auto* snap : {shown, sibling}) {
            require(snap->stopped_by_person && snap->open_turn == 0 && snap->queue.empty(),
                    command + " must stop and empty session " + snap->config.session_id);
        }
    } else {
        require(sibling->open_turn && sibling->queue.size() == 1, "sibling still busy");
        require(!shown->open_turn && shown->transcript.empty(), "shown conversation cleared");
        require(shown->pending_steers.empty() && shown->queue.empty(),
                steer ? "/clear requeued old peer steer" : "/clear retained old peer prompt");
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        const auto dir = fs::absolute("slash-fixture");
        require(fs::create_directory(dir), "fixture directory already in use");
        try {
            exercise(argv[1], dir);
        } catch (...) {
            fs::remove_all(dir);
            throw;
        }
        fs::remove_all(dir);
    } catch (const std::exception& e) {
        std::cerr << argv[1] << ": " << e.what() << '\n';
        return 1;
    }
    return 0;
}
