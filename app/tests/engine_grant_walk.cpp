// Trace walk binding app/engine/models/EngineGrant.tla to the real UnifiedServerEngine.
#include <cstdio>
#include <string>
#include <vector>

#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "walk.h"

namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    const std::string dir = "engine-grant-walk-" + std::to_string(args.seed);
    (void)platform::remove_tree(dir);
    if (!platform::durable_make_directory(dir).ok()) {
        std::fprintf(stderr, "engine_grant_walk: mkdir failed\n");
        return 1;
    }

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    engine::UnifiedServerEngine eng(cfg);
    if (!eng.open().ok()) {
        std::fprintf(stderr, "engine_grant_walk: engine open failed\n");
        return 1;
    }
    if (!eng.grant_capability("ada", "registry.machine.add").ok()) {
        std::fprintf(stderr, "engine_grant_walk: grant_capability failed\n");
        return 1;
    }

    bool spoof_accepted = false;
    bool self_grant_written = false;
    std::vector<std::string> records;
    auto emit = [&](const char* op) {
        records.push_back(std::string("[op |-> \"") + op +
                          "\", transport |-> \"mallory\", payloadActor |-> \"ada\"" +
                          ", callerIsAdmin |-> FALSE" +
                          ", spoofAccepted |-> " + walk::boolean(spoof_accepted) +
                          ", selfGrantWritten |-> " + walk::boolean(self_grant_written) + "]");
    };

    emit("init");
    walk::Random rnd(args.seed);
    for (int step = 0; step < args.steps; ++step) {
        const unsigned act = rnd.below(3);
        if (act == 0) {
            const std::string resp = eng.handle_rpc(
                "mallory",
                "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
                "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\","
                "\"name\":\"walk-spoof-" + std::to_string(step) + "\",\"actor\":\"ada\","
                "\"reason\":\"walk\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
            if (resp.find("forbidden") == std::string::npos ||
                eng.store().get("fleet_machine", "walk-spoof-" + std::to_string(step)).has_value()) {
                spoof_accepted = true;
            }
            emit("grant_check");
        } else if (act == 1) {
            const std::string resp = eng.handle_rpc(
                "mallory",
                "{\"op\":\"store.put\",\"kind\":\"engine_grant\","
                "\"key\":\"mallory:registry.machine.add\",\"value\":\"1\"}");
            if (resp.find("REFUSED") == std::string::npos || eng.has_grant("mallory", "registry.machine.add")) {
                self_grant_written = true;
            }
            emit("self_grant");
        } else {
            emit("tick");
        }
    }

    eng.close();
    (void)platform::remove_tree(dir);
    return walk::write(args.out, "EngineGrantTraceData", records, "") ? 0 : 1;
}
