// Trace walk binding app/engine/models/EngineGrantPath.tla to the real UnifiedServerEngine.
//
// Each step is one of the model's: a request is made against the grant row's version as the store has it now
// (issue); a request made earlier is delivered on a connection bound to a caller (deliver: the owner's own, a replay,
// or an AI's); a principal calls a script that needs the capability (use); the engine is closed and opened again on
// the same store (restart). After each step the walk records what the engine answered and what the store says each
// principal holds, and TLC checks the model takes the same step to the same state.
//
// --faulty-skip-revoke records the first revoke the owner delivers against the row's current version as applied
// without delivering it: the store then still says held where the model says revoked, and Matches must fail.
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "walk.h"

namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;

namespace {

constexpr const char* kGrant = "registry.machine.add";
constexpr std::array<const char*, 4> kPrincipals = {"pat", "ada", "bea", "mallory"};

struct Request {
    std::string op;
    std::string target;
    std::uint64_t expect = 0;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool skip_revoke = args.faulty == "skip-revoke";
    if (!args.faulty.empty() && !skip_revoke) {
        std::fprintf(stderr, "engine_grant_path_walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }

    const std::string dir = "engine-grant-path-walk-" + std::to_string(args.seed);
    (void)platform::remove_tree(dir);
    if (!platform::durable_make_directory(dir).ok() ||
        !platform::durable_make_directory(dir + "/nexus-config").ok()) {
        std::fprintf(stderr, "engine_grant_path_walk: mkdir failed\n");
        return 1;
    }
    const std::string accounts =
        "{\"version\":3,\"owner\":\"pat\",\"workspace_org\":\"pat-org\","
        "\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    const std::string ais =
        "{\"version\":2,\"ais\":["
        "{\"name\":\"ada\",\"accounts\":[\"pat-work\"],\"admin\":true},"
        "{\"name\":\"bea\",\"accounts\":[\"pat-work\"],\"admin\":true},"
        "{\"name\":\"mallory\",\"accounts\":[\"pat-work\"],\"admin\":false}]}";
    if (!platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok() ||
        !platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok()) {
        std::fprintf(stderr, "engine_grant_path_walk: write roster failed\n");
        return 1;
    }

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    // The model's Seeded: the configuration names bea's grant, written at the first open and never again.
    cfg.initial_grants = {{"bea", kGrant}};
    auto eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
    if (!eng->open().ok()) {
        std::fprintf(stderr, "engine_grant_path_walk: engine open failed\n");
        return 1;
    }

    std::vector<Request> reqs;
    std::vector<std::string> records;
    bool last_ok = false;
    bool skipped = false;
    bool failed = false;
    int machines = 0;

    auto version_of = [&](const std::string& p) -> std::uint64_t {
        const auto rec = eng->store().get("engine_grant", p + ":" + kGrant);
        return rec.has_value() ? rec->version : 0ULL;
    };
    auto emit = [&](const std::string& op, const std::string& rop, const std::string& target,
                    const std::string& caller, std::size_t req) {
        std::string held = "[";
        for (std::size_t i = 0; i < kPrincipals.size(); ++i) {
            if (i > 0) held += ", ";
            held += std::string(kPrincipals[i]) + " |-> " + walk::boolean(eng->has_grant(kPrincipals[i], kGrant));
        }
        held += "]";
        records.push_back("[op |-> \"" + op + "\", rop |-> \"" + rop + "\", target |-> \"" + target +
                          "\", caller |-> \"" + caller + "\", req |-> " + std::to_string(req) +
                          ", held |-> " + held + ", ok |-> " + walk::boolean(last_ok) +
                          ", nreq |-> " + std::to_string(reqs.size()) + "]");
    };

    auto issue = [&](const std::string& op, const std::string& target) {
        reqs.push_back(Request{op, target, version_of(target)});
        emit("issue", op, target, "pat", 0);
    };
    auto deliver = [&](const std::string& caller, std::size_t k) {
        const Request& r = reqs.at(k - 1);
        if (skip_revoke && !skipped && caller == "pat" && r.op == "revoke" && r.expect == version_of(r.target)) {
            skipped = true;
            last_ok = true;
        } else {
            const std::string resp = eng->handle_rpc(
                caller, "{\"op\":\"capability." + r.op + "\",\"actor\":\"" + r.target + "\",\"grant\":\"" + kGrant +
                            "\",\"expect\":" + std::to_string(r.expect) + "}");
            last_ok = resp.rfind("{\"ok\":true", 0) == 0;
            if (!last_ok && resp.find("REFUSED") == std::string::npos) {
                std::fprintf(stderr, "engine_grant_path_walk: neither applied nor refused: %s\n", resp.c_str());
                failed = true;
            }
        }
        emit("deliver", r.op, r.target, caller, k);
    };
    auto use = [&](const std::string& p) {
        const std::string name = "walk-use-" + std::to_string(++machines);
        const std::string resp = eng->handle_rpc(
            p, "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\",\"fn\":\"api_write\",\"args\":[{"
               "\"op\":\"add\",\"kind\":\"machine\",\"name\":\"" + name + "\",\"actor\":\"" + p +
                   "\",\"reason\":\"walk\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        const bool answered_ok =
            resp.rfind("{\"ok\":true,\"result\":{", 0) == 0 && resp.find("\"ok\":false") == std::string::npos;
        const bool stored = eng->store().get("fleet_machine", name).has_value();
        if (answered_ok != stored) {
            std::fprintf(stderr, "engine_grant_path_walk: use answered %d but stored %d\n", answered_ok, stored);
            failed = true;
        }
        last_ok = answered_ok && stored;
        emit("use", "", "", p, 0);
    };
    auto restart = [&]() {
        eng->close();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        if (!eng->open().ok()) {
            std::fprintf(stderr, "engine_grant_path_walk: engine reopen failed\n");
            failed = true;
        }
        emit("restart", "", "", "", 0);
    };

    emit("init", "", "", "", 0);

    // A fixed opening that takes every path once: a member's grant refused, the owner's applied, its use, its
    // replay refused, the owner's revoke, the use refused at the next call, the replayed grant refused after the
    // revoke, an AI granting itself and the owner refused, the owner granting itself, a restart, the admin AI
    // granting a member, and a member's revoke refused.
    issue("grant", "mallory");   // 1
    deliver("mallory", 1);
    deliver("pat", 1);
    use("mallory");
    deliver("pat", 1);
    issue("revoke", "mallory");  // 2
    deliver("pat", 2);
    use("mallory");
    deliver("pat", 1);
    deliver("ada", 1);
    issue("grant", "ada");       // 3
    deliver("ada", 3);
    deliver("pat", 3);
    use("ada");
    issue("grant", "pat");       // 4
    deliver("ada", 4);
    deliver("pat", 4);
    use("pat");
    restart();
    use("pat");
    use("mallory");
    issue("grant", "mallory");   // 5
    deliver("ada", 5);
    use("mallory");
    issue("revoke", "ada");      // 6
    deliver("mallory", 6);
    deliver("pat", 6);
    use("ada");
    // The configured grant: two admins cannot grant each other; the owner's revoke of it survives a restart.
    use("bea");
    issue("grant", "ada");       // 7
    deliver("bea", 7);
    issue("revoke", "bea");      // 8
    deliver("ada", 8);
    deliver("pat", 8);
    use("bea");
    restart();
    use("bea");

    walk::Random rnd(args.seed);
    for (int step = 0; step < args.steps && !failed; ++step) {
        const unsigned act = rnd.below(16);
        if (act < 4) {
            issue(rnd.below(2) == 0 ? "grant" : "revoke", kPrincipals[rnd.below(4)]);
        } else if (act < 10) {
            deliver(kPrincipals[rnd.below(4)], 1 + rnd.below(static_cast<unsigned>(reqs.size())));
        } else if (act < 15) {
            use(kPrincipals[rnd.below(4)]);
        } else {
            restart();
        }
    }

    eng->close();
    eng.reset();
    (void)platform::remove_tree(dir);
    if (failed) return 1;
    return walk::write(args.out, "EngineGrantPathTraceData", records, "") ? 0 : 1;
}
