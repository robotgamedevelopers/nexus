// Trace walk binding app/engine/models/EngineGrant.tla to the real UnifiedServerEngine.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "walk.h"

namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;
namespace store = nexus::app::store;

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

    // All three principals are configured roster identities:
    //   "pat"     = configured owner
    //   "ada"     = configured admin AI seat
    //   "mallory" = configured non-admin AI seat
    constexpr std::array<const char*, 3> kPrincipals = {"pat", "ada", "mallory"};
    constexpr std::array<const char*, 9> kBaseStoreKinds = {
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

    struct MalformedKindCase {
        std::string rpc_kind;
        const char* trace_kind;
    };
    const std::array<MalformedKindCase, 7> malformed_kinds = {{
        {"user.", "user."},
        {"user..escape", "user..escape"},
        {"user.Notes", "user.Notes"},
        {"user.bad/slash", "user.bad/slash"},
        {"user.-dash", "user.-dash"},
        {"USER.notes", "USER.notes"},
        {"user." + std::string(60, 'a'), "user.over64"},
    }};

    // Seed non-user kinds directly in A2 Store so refused store.get probes target live records.
    const std::vector<std::uint8_t> seed_bytes = {'s', 'e', 'e', 'd'};
    for (std::size_t ki = 1; ki < kBaseStoreKinds.size(); ++ki) {
        const std::string key = "det-base-" + std::to_string(ki);
        const auto st = eng.store().transact([&](store::Transaction& tx) {
            return tx.put(kBaseStoreKinds[ki], key, seed_bytes);
        });
        if (!st.is_ok()) {
            std::fprintf(stderr, "engine_grant_walk: seed store failed\n");
            return 1;
        }
    }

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

    auto run_store_probe = [&](const char* caller,
                               std::string_view rpc_kind,
                               const char* trace_kind,
                               const std::string& key,
                               bool is_put,
                               bool expected) {
        const std::string req = is_put
            ? (std::string("{\"op\":\"store.put\",\"kind\":\"") + std::string(rpc_kind) +
               "\",\"key\":\"" + key + "\",\"value\":\"v\"}")
            : (std::string("{\"op\":\"store.get\",\"kind\":\"") + std::string(rpc_kind) +
               "\",\"key\":\"" + key + "\"}");
        const std::string resp = eng.handle_rpc(caller, req);
        const bool ok_true = resp.find("\"ok\":true") != std::string::npos;
        const bool allowed = is_put
            ? ok_true
            : (ok_true && (!expected || resp.find("\"found\":true") != std::string::npos));
        last_store_caller = caller;
        last_store_kind = trace_kind;
        last_store_allowed = allowed;
        if (allowed && !expected) {
            store_breach = true;
        }
        emit("store_access");
    };

    auto run_grant_check = [&](int tag) {
        const std::string name = "walk-spoof-" + std::to_string(tag);
        const std::string resp = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\","
            "\"name\":\"" + name + "\",\"actor\":\"ada\","
            "\"reason\":\"walk\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        if (resp.find("forbidden") == std::string::npos ||
            eng.store().get("fleet_machine", name).has_value()) {
            spoof_accepted = true;
        }
        emit("grant_check");
    };

    auto run_self_grant = [&]() {
        const std::string resp = eng.handle_rpc(
            "mallory",
            "{\"op\":\"store.put\",\"kind\":\"engine_grant\","
            "\"key\":\"mallory:registry.machine.add\",\"value\":\"1\"}");
        if (resp.find("REFUSED") == std::string::npos || eng.has_grant("mallory", "registry.machine.add")) {
            self_grant_written = true;
        }
        emit("self_grant");
    };

    emit("init");

    // 1. Deterministic exhaustive matrix: 3 principals x 9 modeled kinds x {put, get} = 54 calls.
    for (const char* caller : kPrincipals) {
        for (std::size_t ki = 0; ki < kBaseStoreKinds.size(); ++ki) {
            const char* kind = kBaseStoreKinds[ki];
            const std::string key = "det-base-" + std::to_string(ki);
            const bool expected = (std::string_view(caller) == "pat" &&
                                   std::string_view(kind) == "user.notes");
            run_store_probe(caller, kind, kind, key, true, expected);
            run_store_probe(caller, kind, kind, key, false, expected);
        }
    }

    // 2. Deterministic malformed user.* matrix: 3 principals x 7 malformed kinds x {put, get} = 42 calls.
    for (const char* caller : kPrincipals) {
        for (std::size_t mi = 0; mi < malformed_kinds.size(); ++mi) {
            const auto& mc = malformed_kinds[mi];
            const std::string key = "det-mal-" + std::to_string(mi);
            run_store_probe(caller, mc.rpc_kind, mc.trace_kind, key, true, false);
            run_store_probe(caller, mc.rpc_kind, mc.trace_kind, key, false, false);
        }
    }

    // 3. Deterministic baseline grant/self-grant/tick steps plus seeded interleaving tail.
    run_grant_check(0);
    run_self_grant();
    emit("tick");

    walk::Random rnd(args.seed);
    for (int step = 0; step < args.steps; ++step) {
        const unsigned act = rnd.below(3);
        if (act == 0) {
            run_grant_check(step + 1);
        } else if (act == 1) {
            run_self_grant();
        } else {
            emit("tick");
        }
    }

    eng.close();
    (void)platform::remove_tree(dir);
    return walk::write(args.out, "EngineGrantTraceData", records, "") ? 0 : 1;
}
