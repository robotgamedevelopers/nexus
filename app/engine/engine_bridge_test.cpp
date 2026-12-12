// Red-first / regression tests for handle_rpc op "nova.cli.bridge" (PR #1249 follow-up):
//   1. Non-capable caller MUST be refused (fail closed without spawning).
//   2. Hanging bridged tool (stays up after stdout goes quiet) MUST be killed at deadline.
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failed = 0;

void check_impl(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "engine_bridge_test.cpp:%d: FAILED: %s\n", line, expr);
    }
}

#define CHECK(c) check_impl((c), #c, __LINE__)

// Fleet grants for the Starlark identity tests: only rowan is admin, emma may add machines, bob has nothing.
class FleetCaps final : public nexus::app::jobs::CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        if (principal == "rowan") return capability == "admin";
        if (principal == "emma") return capability == "registry.machine.add";
        return false;
    }
};

class BridgeCaps final : public nexus::app::jobs::CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        return principal == "admin-ai" && capability == "nova.cli.bridge";
    }
};

}  // namespace

int main() {
#if defined(_WIN32)
    std::printf("app_engine_bridge_test: skipped on Windows\n");
    return 0;
#else
    const fs::path root = fs::temp_directory_path() / ("nexus-engine-bridge-test-" + std::to_string(::getpid()));
    const fs::path state_dir = root / "state";
    const fs::path bin_dir = root / "bin";
    fs::remove_all(root);
    fs::create_directories(state_dir);
    fs::create_directories(bin_dir);

    // Fake nova-bus script that emits one line, closes stdout/stderr, then hangs for 10s.
    const fs::path fake_tool = bin_dir / "nova-bus";
    {
        std::ofstream out(fake_tool);
        out << "#!/bin/sh\n"
            << "echo quiet-now\n"
            << "exec 1>&- 2>&-\n"
            << "sleep 10\n";
    }
    ::chmod(fake_tool.c_str(), 0755);

    // 1. Default EngineConfig (bridge_caps == nullptr): MUST fail closed without spawning!
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s1").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_deadline_ms = 500;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        const auto t0 = std::chrono::steady_clock::now();
        const std::string resp = eng.handle_rpc(
            "untrusted-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(resp.find("\"ok\":false") != std::string::npos);
        CHECK(resp.find("capability") != std::string::npos);
        CHECK(ms < 1500);
        eng.close();
    }

    // 2. With BridgeCaps: untrusted-ai refused, admin-ai allowed & hanging tool killed at deadline.
    {
        BridgeCaps caps;
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s2").string();
        cfg.day1_bridge_nova_clis = true;
        cfg.nova_bin_dir = bin_dir.string();
        cfg.bridge_caps = &caps;
        cfg.bridge_deadline_ms = 500;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        const std::string denied = eng.handle_rpc(
            "untrusted-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        CHECK(denied.find("\"ok\":false") != std::string::npos);
        CHECK(denied.find("capability") != std::string::npos);

        const auto t0 = std::chrono::steady_clock::now();
        const std::string hung = eng.handle_rpc(
            "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-bus","args":["who"]})");
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(hung.find("\"ok\":false") != std::string::npos);
        CHECK(hung.find("\"timed_out\":true") != std::string::npos);
        CHECK(ms < 2500);

        // 3. Leader exits immediately after spawning a sleeping grandchild in the same process group:
        //    bridge MUST kill the whole process group on exit so the grandchild does not survive!
        const fs::path gc_pid_file = root / "grandchild.pid";
        const fs::path fake_gc_tool = bin_dir / "nova-cairn";
        {
            std::ofstream out(fake_gc_tool);
            out << "#!/bin/sh\n"
                << "sleep 30 </dev/null >/dev/null 2>&1 &\n"
                << "echo $! > \"" << gc_pid_file.string() << "\"\n"
                << "exit 0\n";
        }
        ::chmod(fake_gc_tool.c_str(), 0755);

        const std::string gc_resp = eng.handle_rpc(
            "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-cairn","args":[]})");
        CHECK(gc_resp.find("\"bridged_tool\":\"nova-cairn\"") != std::string::npos);

        pid_t gc_pid = 0;
        {
            std::ifstream in(gc_pid_file);
            long long raw_pid = 0;
            if (in >> raw_pid) gc_pid = static_cast<pid_t>(raw_pid);
        }
        CHECK(gc_pid > 1);
        bool gc_dead = false;
        for (int i = 0; i < 40; ++i) {
            if (::kill(gc_pid, 0) != 0 && errno == ESRCH) {
                gc_dead = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!gc_dead && gc_pid > 1) {
            (void)::kill(gc_pid, SIGKILL);
        }
        CHECK(gc_dead);
        eng.close();
    }

    // 4. Starlark host capabilities take identity from the transport (the caller handle_rpc was given),
    //    never from a payload field (audit r2, identity: host_has_grant / host_store_commit / bus_send /
    //    jobs_reserve_* trusted the payload actor or hard-coded "rowan").
    {
        // A private copy of the game tree plus one probe module that calls the raw host capabilities.
        const fs::path repo = root / "repo";
        for (const char* sub : {"prelude", "policy", "tools", "fleet", "sprint", "views"}) {
            const fs::path from = fs::path(NEXUS_BRIDGE_REPO_ROOT) / "game" / sub;
            const fs::path to = repo / "game" / sub;
            fs::create_directories(to);
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(from, ec)) {
                if (e.path().extension() == ".star") fs::copy_file(e.path(), to / e.path().filename(), ec);
            }
        }
        {
            std::ofstream out(repo / "game" / "tools" / "identity_probe.star");
            out << "def has(actor, grant):\n"
                   "    return host_has_grant(actor, grant)\n"
                   "def commit(actor, name):\n"
                   "    return host_store_commit([{\"op\": \"add\", \"kind\": \"machine\", \"name\": name, "
                   "\"after\": {\"user\": \"probe\"}}], actor, \"probe\", False)\n"
                   "def send(to):\n"
                   "    return bus_send(to, \"probe.kind\", {\"x\": 1})\n"
                   "def claim(seat, card):\n"
                   "    return jobs_reserve_claim(seat, card)\n"
                   "def release(seat):\n"
                   "    return jobs_reserve_release(seat)\n"
                   "def reserves():\n"
                   "    return jobs_active_reserves()\n"
                   "def cas(expected, writes):\n"
                   "    return store_cas_tx(expected, writes)\n"
                   "def vcas(expected, writes):\n"
                   "    return store_cas_tx(expected, writes)\n"
                   "def test_probe():\n"
                   "    return \"test-reached\"\n"
                   "def _private_probe():\n"
                   "    return \"private-reached\"\n";
        }

        FleetCaps fleet_caps;
        nexus::app::bus::ManualClock clock(1800000000000ULL);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = (state_dir / "s4").string();
        cfg.repo_root = repo.string();
        cfg.bridge_caps = &fleet_caps;
        cfg.clock_override = &clock;
        // The probe module is a test fixture, so it is exported for RPC here by name. Production exports only
        // the engine's own list. test_probe and _private_probe are listed too, and must stay unreachable.
        for (const char* fn : {"has", "commit", "send", "claim", "release", "reserves", "cas", "vcas", "test_probe",
                               "_private_probe"}) {
            cfg.starlark_rpc_exports_extra.emplace_back("game/tools/identity_probe.star", fn);
        }
        // vcas is the same raw write, run as if a sprint verb made it: it reaches the per-field rules
        // sprint_store_cas_tx applies to a caller without sprint.coordinate under a verb.
        cfg.starlark_sprint_verbs_extra.emplace_back("game/tools/identity_probe.star", "vcas");
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        { auto st = eng.bus().add_ai("bob"); (void)st; }

        auto call = [&](const std::string& caller, const std::string& mod, const std::string& fn,
                        const std::string& args) {
            return eng.handle_rpc(caller, R"({"op":"starlark.call","module":")" + mod + R"(","fn":")" + fn +
                                              R"(","args":)" + args + "}");
        };
        const std::string probe = "game/tools/identity_probe.star";
        const std::string records = "game/fleet/records.star";
        auto history_count = [&]() { return eng.store().list("fleet_history").size(); };
        auto ok = [](const std::string& r) { return r.find("\"ok\":true") != std::string::npos; };

        // 4a. bob (non-admin) names rowan (admin) as the actor of a records.star write: forbidden, nothing written.
        const std::string forged = call("bob", records, "api_write",
            R"([{"actor":"rowan","kind":"machine","op":"add","name":"forged-box","reason":"forge","fields":{"user":"x"}}])");
        CHECK(forged.find("forbidden") != std::string::npos);
        CHECK(history_count() == 0);
        CHECK(!eng.store().get("fleet_machine", "forged-box").has_value());

        // 4b. bob as himself has no grant either.
        CHECK(call("bob", records, "api_write",
            R"([{"actor":"bob","kind":"machine","op":"add","name":"bob-box","reason":"x","fields":{"user":"x"}}])")
                  .find("forbidden") != std::string::npos);
        CHECK(history_count() == 0);

        // 4c. emma, granted registry.machine.add, writes as herself: the history row names emma.
        CHECK(ok(call("emma", records, "api_write",
            R"([{"actor":"emma","kind":"machine","op":"add","name":"emma-box","reason":"real","fields":{"user":"x"}}])")));
        CHECK(history_count() == 1);
        {
            const auto rows = eng.store().list("fleet_history");
            CHECK(!rows.empty() && std::string(rows.back().value.begin(), rows.back().value.end())
                                           .find("\"actor\":\"emma\"") != std::string::npos);
        }
        // 4d. emma naming rowan as actor is refused too (the payload actor is not the caller).
        CHECK(call("emma", records, "api_write",
            R"([{"actor":"rowan","kind":"machine","op":"add","name":"emma-box2","reason":"x","fields":{"user":"x"}}])")
                  .find("forbidden") != std::string::npos);
        CHECK(history_count() == 1);

        // 4e. host_has_grant answers for the bound caller only.
        CHECK(call("bob", probe, "has", R"(["rowan","admin"])").find("\"result\":false") != std::string::npos);
        CHECK(call("bob", probe, "has", R"(["bob","admin"])").find("\"result\":false") != std::string::npos);
        CHECK(call("rowan", probe, "has", R"(["rowan","admin"])").find("\"result\":true") != std::string::npos);
        CHECK(eng.handle_rpc("bob", R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"game/tools/identity_probe.star","fn":"has","args":["rowan","admin"]}}})")
                  .find("\"result\":false") != std::string::npos);

        // 4f. host_store_commit refuses a payload actor that is not the caller, and stamps the caller.
        CHECK(!ok(call("bob", probe, "commit", R"(["rowan","probe-forged"])")));
        CHECK(history_count() == 1);
        CHECK(!eng.store().get("fleet_machine", "probe-forged").has_value());
        CHECK(ok(call("bob", probe, "commit", R"(["","probe-own"])")));
        CHECK(history_count() == 2);
        {
            const auto rows = eng.store().list("fleet_history");
            CHECK(!rows.empty() && std::string(rows.back().value.begin(), rows.back().value.end())
                                           .find("\"actor\":\"bob\"") != std::string::npos);
        }

        // 4g. bus_send from Starlark is sent from the caller, never from the admin.
        CHECK(ok(call("bob", probe, "send", R"(["emma"])")));
        {
            bool from_bob = false;
            bool from_other = false;
            for (const auto& m : eng.bus().snapshot().messages) {
                if (m.subject != "probe.kind") continue;
                if (m.from_ai == "bob") from_bob = true;
                else from_other = true;
            }
            CHECK(from_bob);
            CHECK(!from_other);
        }

        // 4h. reserve claim/release name the caller's own seat; another seat's needs admin (the dealer).
        CHECK(!ok(call("bob", probe, "claim", R"(["rowan","card-x"])")));
        CHECK(ok(call("bob", probe, "claim", R"(["bob","card-b"])")));
        CHECK(ok(call("rowan", probe, "claim", R"(["emma","card-e"])")));
        CHECK(!ok(call("bob", probe, "release", R"(["emma"])")));
        {
            const std::string r = call("rowan", probe, "reserves", "[]");
            CHECK(r.find("card-x") == std::string::npos);
            CHECK(r.find("card-b") != std::string::npos);
            CHECK(r.find("card-e") != std::string::npos);
        }

        // 4i. No bound caller (an evaluation outside handle_rpc, or an empty transport caller): every
        //     identity-bearing capability fails closed.
        {
            const auto h = eng.starlark().call(probe, "has", R"(["rowan","admin"])");
            CHECK(!h.ok || h.result_json == "false");
            CHECK(!eng.starlark().call(probe, "commit", R"(["rowan","unbound"])").ok);
            CHECK(!eng.starlark().call(probe, "send", R"(["emma"])").ok);
            CHECK(!eng.starlark().call(probe, "claim", R"(["rowan","card-u"])").ok);
            CHECK(!eng.store().get("fleet_machine", "unbound").has_value());
            CHECK(call("", probe, "has", R"(["rowan","admin"])").find("\"result\":true") == std::string::npos);
            CHECK(!ok(call("", probe, "commit", R"(["rowan","unbound2"])")));
            CHECK(!eng.store().get("fleet_machine", "unbound2").has_value());
        }

        // 5. The sprint verbs act for the bound caller (audit r2, identity, review of #1781): the seat a verb
        //    acts as is the transport caller, never a request argument; coordinator verbs need a grant; and
        //    sprint_store_cas_tx ties every write to the caller's own seat or grant.
        {
            const std::string verbs = "game/sprint/mcp_verbs.star";
            const std::string machine = "game/sprint/card_machine.star";
            auto sprint_rec = [&](const std::string& key) -> std::string {
                const auto r = eng.store().get("sprint", key);
                return r ? std::string(r->value.begin(), r->value.end()) : std::string();
            };
            // A verb that ran and succeeded; anything else (refused by the engine, or a verb-level failure).
            auto verb_ok = [](const std::string& r) {
                return r.rfind(R"({"ok":true,"result":{)", 0) == 0 && r.find(R"("ok":false)") == std::string::npos;
            };
            auto engine_refused = [](const std::string& r) { return r.rfind(R"({"ok":false)", 0) == 0; };
            const std::string sha(40, 'a');

            // 5a. rowan (admin) sets the sprint's commit identity: allowlisted verbs still work.
            CHECK(verb_ok(call("rowan", verbs, "dispatch",
                R"(["identity",{"name":"Rowan","email":"rowan@example.invalid","reason":"init"}])")));
            CHECK(sprint_rec("sprint/meta").find("rowan@example.invalid") != std::string::npos);

            // 5b. bob (no grants) cannot set it: with no caller argument, naming himself, naming rowan, over
            //     the JSON-RPC path, or by calling the card machine directly.
            CHECK(!verb_ok(call("bob", verbs, "dispatch",
                R"(["identity",{"name":"Mallory","email":"m@example.invalid","reason":"x"}])")));
            CHECK(!verb_ok(call("bob", verbs, "dispatch",
                R"(["identity",{"name":"Mallory","email":"m@example.invalid","reason":"x"},"bob"])")));
            CHECK(!verb_ok(call("bob", verbs, "dispatch",
                R"(["identity",{"name":"Mallory","email":"m@example.invalid","reason":"x"},"rowan"])")));
            CHECK(eng.handle_rpc("bob", R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"game/sprint/mcp_verbs.star","fn":"dispatch","args":["identity",{"name":"Mallory","email":"m@example.invalid","reason":"x"},"rowan"]}}})")
                      .find("m@example.invalid") == std::string::npos);
            CHECK(engine_refused(call("bob", machine, "set_identity", R"(["Mallory","m@example.invalid","x"])")));
            CHECK(sprint_rec("sprint/meta").find("m@example.invalid") == std::string::npos);
            CHECK(sprint_rec("sprint/meta").find("rowan@example.invalid") != std::string::npos);

            // 5c. rowan hooks as coordinator (admin holds every grant).
            CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["hook",{"role":"coordinator","session":"s-rowan"}])")));
            const std::string rowan_row = sprint_rec("sprint/row/rowan");
            CHECK(rowan_row.find("s-rowan") != std::string::npos);

            // 5d. A forged caller argument is refused, and nothing is written for the seat it named.
            CHECK(engine_refused(call("bob", verbs, "dispatch", R"(["hook",{"role":"worker","session":"s-forged"},"rowan"])")));
            CHECK(engine_refused(call("bob", verbs, "dispatch", R"(["unhook",{},"rowan"])")));
            CHECK(engine_refused(call("bob", verbs, "verb_next", R"(["rowan"])")));
            CHECK(sprint_rec("sprint/row/rowan") == rowan_row);
            // ... and so is calling the card machine directly with rowan's seat.
            CHECK(engine_refused(call("bob", machine, "hook_seat", R"(["rowan","worker","s-forged"])")));
            CHECK(engine_refused(call("bob", machine, "unhook_seat", R"(["rowan"])")));
            CHECK(sprint_rec("sprint/row/rowan") == rowan_row);
            // ... and a rehook of another seat.
            CHECK(!verb_ok(call("bob", verbs, "dispatch", R"(["rehook",{"seat":"rowan","session":"s-stolen"}])")));
            CHECK(sprint_rec("sprint/row/rowan") == rowan_row);

            // 5e. With no caller argument, bob's verbs act for bob: he hooks his own seat as a worker.
            CHECK(verb_ok(call("bob", verbs, "dispatch", R"(["hook",{"role":"worker","session":"s-bob"}])")));
            CHECK(sprint_rec("sprint/row/bob").find("s-bob") != std::string::npos);
            CHECK(sprint_rec("sprint/row/rowan") == rowan_row);
            // Naming himself is accepted too.
            {
                const std::string n = call("bob", verbs, "dispatch", R"(["next",{},"bob"])");
                CHECK(verb_ok(n));
                CHECK(n.find("--as rowan") == std::string::npos);
                const std::string n2 = call("bob", verbs, "verb_next", "[]");
                CHECK(n2.find("\"ok\":true") != std::string::npos);
                CHECK(n2.find("--as rowan") == std::string::npos);
            }

            // 5f. Coordinator work needs a grant: bob cannot become coordinator or add streams and cards.
            CHECK(!verb_ok(call("carol", verbs, "dispatch", R"(["hook",{"role":"coordinator","session":"s-carol","take_over":true}])")));
            CHECK(sprint_rec("sprint/row/carol").empty());
            CHECK(sprint_rec("sprint/row/rowan") == rowan_row);
            CHECK(!verb_ok(call("bob", verbs, "dispatch",
                R"(["stream add",{"stream":"s1","repo":"o/r","base_sha":")" + sha + R"("}])")));
            CHECK(sprint_rec("sprint/stream/s1").empty());
            CHECK(verb_ok(call("rowan", verbs, "dispatch",
                R"(["stream add",{"stream":"s1","repo":"o/r","base_sha":")" + sha + R"("}])")));
            CHECK(!sprint_rec("sprint/stream/s1").empty());
            CHECK(!verb_ok(call("bob", verbs, "dispatch",
                R"(["add",{"stream":"s1","card":"c-bob","paths":["a/"],"done_when":["true"]}])")));
            CHECK(sprint_rec("sprint/card/c-bob").empty());
            CHECK(verb_ok(call("rowan", verbs, "dispatch",
                R"(["add",{"stream":"s1","card":"c1","paths":["a/"],"done_when":["true"]}])")));
            CHECK(!sprint_rec("sprint/card/c1").empty());

            // 5g. The dealer (run_tick) is the coordinator's: bob cannot run it; rowan can.
            CHECK(engine_refused(call("bob", "game/sprint/run.star", "run_tick", "[1000]")));
            CHECK(call("rowan", "game/sprint/run.star", "run_tick", "[1000]").find("\"ok\":true") != std::string::npos);

            // 5h. Read-only verbs still answer.
            CHECK(call("bob", verbs, "verb_show", R"(["c1"])").find("\"ok\":true") != std::string::npos);
            CHECK(call("bob", verbs, "verb_queue", "[]").find("\"ok\":true") != std::string::npos);

            // 5i. sprint_store_cas_tx: a caller writes only its own seat's row unless it holds the grant;
            //     the sprint's meta and streams are the coordinator's.
            {
                const std::string meta_before = sprint_rec("sprint/meta");
                const std::string rowan_now = sprint_rec("sprint/row/rowan");
                const std::string probe_meta = call("bob", probe, "cas", R"([{},{"sprint/meta":{"identity":{"name":"M","email":"m@example.invalid"}}}])");
                CHECK(!verb_ok(probe_meta));
                CHECK(sprint_rec("sprint/meta") == meta_before);
                CHECK(!verb_ok(call("bob", probe, "cas", R"([{},{"sprint/row/rowan":{"name":"rowan","role":"none"}}])")));
                CHECK(sprint_rec("sprint/row/rowan") == rowan_now);
                CHECK(!verb_ok(call("bob", probe, "cas", R"([{},{"sprint/stream/s2":{"name":"s2"}}])")));
                CHECK(sprint_rec("sprint/stream/s2").empty());
                // bob's own row is his to write.
                {
                    const auto bob_rec = eng.store().get("sprint", "sprint/row/bob");
                    CHECK(bob_rec.has_value());
                    if (bob_rec) {
                        const std::string row(bob_rec->value.begin(), bob_rec->value.end());
                        CHECK(verb_ok(call("bob", probe, "cas",
                            R"([{"sprint/row/bob":)" + std::to_string(bob_rec->version) +
                                R"(},{"sprint/row/bob":)" + row + "}]")));
                    }
                }
                // A seat's hold is the coordinator's. rowan holds bob; bob unhooks and hooks again asking for
                // held:false, and stays held. Nor may bob lift it by writing his own row.
                {
                    auto row_held = [&]() { return sprint_rec("sprint/row/bob").find("\"held\":true") != std::string::npos; };
                    CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["hold",{"kind":"row","target":"bob","reason":"pause"}])")));
                    CHECK(row_held());
                    CHECK(verb_ok(call("bob", verbs, "dispatch", R"(["unhook",{}])")));
                    CHECK(verb_ok(call("bob", verbs, "dispatch", R"(["hook",{"role":"worker","session":"s-bob-2","held":false}])")));
                    CHECK(sprint_rec("sprint/row/bob").find("s-bob-2") != std::string::npos);
                    CHECK(row_held());
                    const std::string shown = call("bob", verbs, "dispatch", R"(["show",{"target":"bob"}])");
                    CHECK(shown.find("\"held\":true") != std::string::npos);
                    CHECK(shown.find("\"held\":false") == std::string::npos);
                    const auto bob_rec = eng.store().get("sprint", "sprint/row/bob");
                    CHECK(bob_rec.has_value());
                    if (bob_rec) {
                        std::string row(bob_rec->value.begin(), bob_rec->value.end());
                        const auto at = row.find("\"held\":true");
                        CHECK(at != std::string::npos);
                        if (at != std::string::npos) row.replace(at, 11, "\"held\":false");
                        CHECK(!verb_ok(call("bob", probe, "cas",
                            R"([{"sprint/row/bob":)" + std::to_string(bob_rec->version) +
                                R"(},{"sprint/row/bob":)" + row + "}]")));
                        CHECK(!verb_ok(call("bob", probe, "cas",
                            R"([{"sprint/row/bob":)" + std::to_string(bob_rec->version) + R"(},{"sprint/row/bob":null}])")));
                    }
                    CHECK(row_held());
                    // The coordinator's unhold lifts it; bob cannot then hold himself by a row write either.
                    CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["unhold",{"kind":"row","target":"bob","reason":"resume"}])")));
                    CHECK(!row_held());
                    const auto bob2 = eng.store().get("sprint", "sprint/row/bob");
                    if (bob2) {
                        std::string row(bob2->value.begin(), bob2->value.end());
                        const auto at = row.find("\"held\":false");
                        CHECK(at != std::string::npos);
                        if (at != std::string::npos) row.replace(at, 12, "\"held\":true");
                        CHECK(!verb_ok(call("bob", probe, "cas",
                            R"([{"sprint/row/bob":)" + std::to_string(bob2->version) +
                                R"(},{"sprint/row/bob":)" + row + "}]")));
                    }
                    CHECK(!row_held());
                }
                // Card, consumer and judge records are the verbs' (re-review of #1781, HIGH): a seat without
                // sprint.coordinate writes them only through a sprint verb, and then only the fields its own
                // open consumer lets it move. Deals, holds, ownership, roles and review and gate results stay
                // the coordinator's.
                {
                    namespace jl = nexus::starlark::detail;
                    auto rec = [&](const std::string& key) -> std::pair<jl::JsonValue, std::uint64_t> {
                        const auto r = eng.store().get("sprint", key);
                        jl::JsonValue v;
                        std::string err;
                        if (r) (void)jl::parse_json(std::string(r->value.begin(), r->value.end()), v, err);
                        return {v, r ? r->version : 0};
                    };
                    auto with = [](jl::JsonValue v, std::initializer_list<std::pair<const char*, jl::JsonValue>> kv) {
                        if (auto* o = std::get_if<jl::JsonObject>(&v.data)) {
                            for (const auto& [k, x] : kv) (*o)[k] = x;
                        }
                        return v;
                    };
                    auto str = [](const jl::JsonValue& v, const char* k) -> std::string {
                        const auto* o = v.as_object();
                        if (o == nullptr) return "";
                        const auto it = o->find(k);
                        return (it != o->end() && it->second.as_string()) ? *it->second.as_string() : "";
                    };
                    auto S = [](const char* x) { return jl::JsonValue(std::string(x)); };
                    auto B = [](bool x) { return jl::JsonValue(x); };
                    // One write as JSON args: [{key: version...}, {key: value...}].
                    auto tx = [&](std::initializer_list<std::tuple<std::string, std::uint64_t, jl::JsonValue>> ws) {
                        jl::JsonObject exp, wr;
                        for (const auto& [k, ver, v] : ws) {
                            exp[k] = jl::JsonValue(static_cast<int64_t>(ver));
                            wr[k] = v;
                        }
                        jl::JsonArray a{jl::JsonValue(std::move(exp)), jl::JsonValue(std::move(wr))};
                        return jl::json_dump(jl::JsonValue(std::move(a)));
                    };
                    // bob's open consumer, if any: its key.
                    auto bob_open = [&]() -> std::string {
                        for (const auto& r : eng.store().list("sprint", "sprint/consumer/")) {
                            jl::JsonValue v;
                            std::string err;
                            if (!jl::parse_json(std::string(r.value.begin(), r.value.end()), v, err)) continue;
                            const std::string st = str(v, "state");
                            if (str(v, "seat") == "bob" && (st == "dealt" || st == "taken")) return r.key;
                        }
                        return "";
                    };

                    // (a) The verbs still work under the rules: the dealer gives bob a card; he takes it.
                    CHECK(call("rowan", "game/sprint/run.star", "run_tick", "[2000]").find("\"ok\":true") != std::string::npos);
                    const std::string ck = bob_open();
                    CHECK(!ck.empty());
                    if (!ck.empty()) {
                        auto [cv, cver] = rec(ck);
                        const std::string card_key = "sprint/card/" + str(cv, "card_id");
                        std::string gen = "0";
                        if (const auto* co = cv.as_object(); co != nullptr && co->count("gen") != 0) {
                            gen = jl::json_dump(co->at("gen"));
                        }
                        CHECK(verb_ok(call("bob", verbs, "dispatch",
                            R"(["take",{"consumer":")" + ck.substr(16) + R"(","gen":)" + gen + "}]")));
                        std::tie(cv, cver) = rec(ck);
                        CHECK(str(cv, "state") == "taken");

                        // (b) Forged review and gate results, even beside closing his own consumer under a verb.
                        auto [card, card_ver] = rec(card_key);
                        const std::string before_card = jl::json_dump(card);
                        const auto closed = with(cv, {{"state", S("returned")}});
                        const auto queued = with(card, {{"state", S("queued")}, {"owner_seat", S("")}});
                        for (const auto& forged : {with(queued, {{"gate_ok", B(true)}}), with(queued, {{"ci_ok", B(true)}}),
                                                   with(queued, {{"read_ok", B(true)}}),
                                                   with(card, {{"state", S("ready_to_land")}}),
                                                   with(card, {{"state", S("landed")}}),
                                                   with(queued, {{"owner_seat", S("carol")}})}) {
                            CHECK(!verb_ok(call("bob", probe, "vcas", tx({{ck, cver, closed}, {card_key, card_ver, forged}}))));
                            CHECK(!verb_ok(call("bob", probe, "cas", tx({{ck, cver, closed}, {card_key, card_ver, forged}}))));
                        }
                        // A review result by hand: read_ok and its count, with no read of his own.
                        CHECK(!verb_ok(call("bob", probe, "vcas",
                            tx({{card_key, card_ver, with(card, {{"read_ok", B(true)}, {"read_ok_count", jl::JsonValue(int64_t{1})}})}}))));
                        CHECK(jl::json_dump(rec(card_key).first) == before_card);
                        CHECK(str(rec(ck).first, "state") == "taken");
                        // The same close, with no forged field, is what release does: allowed under a verb only.
                        CHECK(!verb_ok(call("bob", probe, "cas", tx({{ck, cver, closed}, {card_key, card_ver, queued}}))));
                        CHECK(verb_ok(call("bob", probe, "vcas", tx({{ck, cver, closed}, {card_key, card_ver, queued}}))));
                        CHECK(str(rec(card_key).first, "state") == "queued");
                    }

                    // (c) The c1 attack: rowan holds card c1 and holds bob. Held bob can neither lift c1's hold nor
                    //     deal c1 to himself, raw or under a verb.
                    CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["hold",{"kind":"card","target":"c1","reason":"stop"}])")));
                    CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["hold",{"kind":"row","target":"bob","reason":"stop"}])")));
                    auto [c1, c1_ver] = rec("sprint/card/c1");
                    CHECK(str(c1, "state") == "held");
                    const std::string c1_before = jl::json_dump(c1);
                    auto [brow, brow_ver] = rec("sprint/row/bob");
                    const std::string cons_key = "sprint/consumer/c1.w99";
                    jl::JsonObject cons{{"id", S("c1.w99")}, {"card_id", S("c1")}, {"kind", S("work")}, {"seat", S("bob")},
                                        {"state", S("taken")}, {"gen", jl::JsonValue(int64_t{99})},
                                        {"attempt", jl::JsonValue(int64_t{1})}};
                    jl::JsonArray hand{S("c1.w99")};
                    for (const char* how : {"cas", "vcas"}) {
                        CHECK(!verb_ok(call("bob", probe, how, tx({{"sprint/card/c1", c1_ver, with(c1, {{"state", S("queued")}})}}))));
                        CHECK(!verb_ok(call("bob", probe, how,
                            tx({{"sprint/card/c1", c1_ver, with(c1, {{"state", S("working")}, {"owner_seat", S("bob")}})},
                                {cons_key, 0, jl::JsonValue(cons)},
                                {"sprint/row/bob", brow_ver, with(brow, {{"hand", jl::JsonValue(hand)}})}}))));
                        CHECK(!verb_ok(call("bob", probe, how, tx({{cons_key, 0, jl::JsonValue(cons)}}))));
                        CHECK(!verb_ok(call("bob", probe, how,
                            tx({{"sprint/judge/j-forged", 0, jl::JsonValue(jl::JsonObject{{"card_id", S("c1")}, {"choice", S("drop")}})}}))));
                    }
                    CHECK(jl::json_dump(rec("sprint/card/c1").first) == c1_before);
                    CHECK(rec(cons_key).second == 0);
                    CHECK(rec("sprint/judge/j-forged").second == 0);
                    CHECK(bob_open().empty());

                    // (d) MED: a seat cannot make itself coordinator, held or not.
                    std::tie(brow, brow_ver) = rec("sprint/row/bob");
                    CHECK(!verb_ok(call("bob", probe, "cas", tx({{"sprint/row/bob", brow_ver, with(brow, {{"role", S("coordinator")}})}}))));
                    CHECK(str(rec("sprint/row/bob").first, "role") == "worker");
                    CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["unhold",{"kind":"row","target":"bob","reason":"go"}])")));
                    std::tie(brow, brow_ver) = rec("sprint/row/bob");
                    CHECK(!verb_ok(call("bob", probe, "cas", tx({{"sprint/row/bob", brow_ver, with(brow, {{"role", S("coordinator")}})}}))));
                    CHECK(!verb_ok(call("bob", probe, "vcas", tx({{"sprint/row/bob", brow_ver, with(brow, {{"role", S("coordinator")}})}}))));
                    CHECK(str(rec("sprint/row/bob").first, "role") == "worker");
                    // ... nor retire or un-retire itself, nor deal itself a card by its hand.
                    CHECK(!verb_ok(call("bob", probe, "cas", tx({{"sprint/row/bob", brow_ver, with(brow, {{"retired", B(true)}})}}))));
                    CHECK(!verb_ok(call("bob", probe, "cas", tx({{"sprint/row/bob", brow_ver, with(brow, {{"hand", jl::JsonValue(hand)}})}}))));
                    CHECK(verb_ok(call("rowan", verbs, "dispatch", R"(["unhold",{"kind":"card","target":"c1","reason":"go"}])")));
                }
                // No bound caller: the write is refused.
                CHECK(!eng.starlark().call(probe, "cas", R"([{},{"sprint/card/unbound":{"id":"unbound"}}])").ok);
                CHECK(sprint_rec("sprint/card/unbound").empty());
            }

            // 5j. Only the exported list is callable over RPC: test_* and private helpers never are, even
            //     when a module's name is listed.
            {
                const std::string t1 = call("rowan", verbs, "test_mcp_verbs_end_to_end", "[]");
                CHECK(engine_refused(t1));
                CHECK(!sprint_rec("sprint/stream/s1").empty());
                CHECK(engine_refused(call("rowan", verbs, "_cap_lines", R"([["x"]])")));
                CHECK(call("rowan", probe, "test_probe", "[]").find("test-reached") == std::string::npos);
                CHECK(call("rowan", probe, "_private_probe", "[]").find("private-reached") == std::string::npos);
                CHECK(eng.handle_rpc("rowan", R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"game/tools/identity_probe.star","fn":"test_probe","args":[]}}})")
                          .find("test-reached") == std::string::npos);
                CHECK(engine_refused(call("rowan", "game/fleet/records.star", "test_records", "[]")));
                CHECK(engine_refused(call("rowan", "game/fleet/guards.star", "walk_seed_guard", R"(["p",[]])")));
            }
        }
        eng.close();
    }

    fs::remove_all(root);
    std::printf("app_engine_bridge_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
#endif
}
