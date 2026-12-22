// Trace walk binding app/engine/models/EngineGrant.tla to the real UnifiedServerEngine.
#include <array>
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
    if (!platform::durable_make_directory(dir).ok() ||
        !platform::durable_make_directory(dir + "/nexus-config").ok()) {
        std::fprintf(stderr, "engine_grant_walk: mkdir failed\n");
        return 1;
    }

    const std::string accounts =
        "{\"version\":3,\"owner\":\"pat\",\"workspace_org\":\"pat-org\","
        "\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    const std::string ais =
        "{\"version\":2,\"ais\":["
        "{\"name\":\"ada\",\"accounts\":[\"pat-work\"],\"admin\":true},"
        "{\"name\":\"mallory\",\"accounts\":[\"pat-work\"],\"admin\":false}]}";
    if (!platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok() ||
        !platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok()) {
        std::fprintf(stderr, "engine_grant_walk: write roster failed\n");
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

    constexpr std::array<const char*, 3> kPrincipals = {"pat", "ada", "mallory"};
    constexpr std::array<const char*, 9> kStoreKinds = {
        "user.notes",
        "engine_grant",
        "roster",
        "driver_session",
        "sprint",
        "fleet_machine",
        "bus.msg",
        "client.ui_layer",
        "kv",
    };

    bool spoof_accepted = false;
    bool self_grant_written = false;
    std::string last_store_caller = "pat";
    std::string last_store_kind = "user.notes";
    bool last_store_allowed = false;
    bool store_breach = false;

    std::vector<std::string> records;
    auto emit = [&](const char* op) {
        records.push_back(std::string("[op |-> \"") + op +
                          "\", transport |-> \"mallory\", payloadActor |-> \"ada\"" +
                          ", callerIsAdmin |-> FALSE" +
                          ", spoofAccepted |-> " + walk::boolean(spoof_accepted) +
                          ", selfGrantWritten |-> " + walk::boolean(self_grant_written) +
                          ", lastStoreCaller |-> \"" + last_store_caller + "\"" +
                          ", lastStoreKind |-> \"" + last_store_kind + "\"" +
                          ", lastStoreAllowed |-> " + walk::boolean(last_store_allowed) +
                          ", storeBreach |-> " + walk::boolean(store_breach) + "]");
    };

    emit("init");
    walk::Random rnd(args.seed);
    for (int step = 0; step < args.steps; ++step) {
        const unsigned act = rnd.below(4);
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
        } else if (act == 2) {
            const char* caller = kPrincipals[rnd.below(static_cast<unsigned>(kPrincipals.size()))];
            const char* kind = kStoreKinds[rnd.below(static_cast<unsigned>(kStoreKinds.size()))];
            const bool is_put = rnd.below(2) == 0;
            const std::string key = "walk-k-" + std::to_string(step);
            const std::string req = is_put
                ? (std::string("{\"op\":\"store.put\",\"kind\":\"") + kind +
                   "\",\"key\":\"" + key + "\",\"value\":\"v\"}")
                : (std::string("{\"op\":\"store.get\",\"kind\":\"") + kind +
                   "\",\"key\":\"" + key + "\"}");
            const std::string resp = eng.handle_rpc(caller, req);
            const bool allowed = resp.find("\"ok\":true") != std::string::npos;
            const bool expected = (std::string(caller) == "pat" && std::string(kind) == "user.notes");
            last_store_caller = caller;
            last_store_kind = kind;
            last_store_allowed = allowed;
            if (allowed && !expected) {
                store_breach = true;
            }
            emit("store_access");
        } else {
            emit("tick");
        }
    }

    eng.close();
    (void)platform::remove_tree(dir);
    return walk::write(args.out, "EngineGrantTraceData", records, "") ? 0 : 1;
}
