#include "starlark.h"
#include "json_lite.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#if !defined(_WIN32)
#include <pthread.h>
#endif
#include <cstdint>
#include <cstring>
#include <vector>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    // base empty: the system temp directory; otherwise the directory to make it in.
    explicit ScopedUniqueTempDir(const char* prefix, std::filesystem::path base = {}) {
        std::error_code ec;
        if (base.empty()) {
            base = std::filesystem::temp_directory_path(ec);
        }
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};
}  // namespace


namespace {

using namespace nexus::starlark;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

std::vector<ModuleSource> load_s1_prelude_modules() {
    std::filesystem::path pdir(NEXUS_S1_PRELUDE_DIR);
    CHECK(std::filesystem::exists(pdir) && std::filesystem::is_directory(pdir));
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(pdir)) {
        if (e.is_regular_file() && e.path().extension() == ".star") {
            files.push_back(e.path());
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<ModuleSource> out;
    for (const auto& p : files) {
        std::ifstream ifs(p, std::ios::binary);
        CHECK(ifs.is_open());
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        out.push_back(ModuleSource{p.filename().string(), std::move(content)});
    }
    CHECK(out.size() == 6);
    return out;
}

std::vector<ModuleSource> with_user_module(std::string name, std::string src) {
    auto mods = load_s1_prelude_modules();
    mods.push_back(ModuleSource{std::move(name), std::move(src)});
    return mods;
}

void test_s1_prelude_load_and_self_tests() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);

    auto res = host.load_from_directory(NEXUS_S1_PRELUDE_DIR);
    CHECK(res.ok);
    CHECK(res.generation == 1);
    CHECK(res.module_count == 6);
    CHECK(res.test_count >= 5);
    CHECK(host.has_live());
    CHECK(host.live_generation() == 1);

    // Production host state must remain completely untouched by inline self-tests.
    CHECK(cap_host.audit_count() == 0);
    CHECK(cap_host.trace_records().empty());
    CHECK(cap_host.jobs().empty());

    auto clamp_res = host.call("prelude.star", "clamp", "[150, 0, 100]");
    CHECK(clamp_res.ok);
    CHECK(clamp_res.result_json == "100");

    auto ok_res = host.call("prelude.star", "is_ok", "[{\"ok\": true, \"value\": 7}]");
    CHECK(ok_res.ok);
    CHECK(ok_res.result_json == "true");

    // Repeated unchanged directory reload should be a fast no-op at generation 1.
    bool changed = true;
    auto noop = host.reload_if_changed(NEXUS_S1_PRELUDE_DIR, {}, &changed);
    CHECK(noop.ok);
    CHECK(!changed);
    CHECK(noop.generation == 1);

    std::printf("[PASS] test_s1_prelude_load_and_self_tests (tests=%zu, %llu us)\n",
                res.test_count, static_cast<unsigned long long>(res.compile_duration_us));
}

void test_reload_failure_rollback_exact_location() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);

    const std::string v1_src = R"(
load("schema.star", "define_schema", "field_spec")
load("testing.star", "assert_eq")

SCHEMAS = {
    "policy.rule": define_schema("policy.rule", {
        "name": field_spec("str", required = True),
        "limit": field_spec("int", required = True),
    }, version = 1),
}

PINS = {
    "policy.mode": {"type": "str", "value": "strict", "immutable": True},
}

def eval_limit(x):
    return x * 2

def test_v1_rule():
    assert_eq(eval_limit(10), 20)
)";

    auto r1 = host.load_modules(with_user_module("policy.star", v1_src));
    CHECK(r1.ok);
    CHECK(r1.generation == 1);

    auto c1 = host.call("policy.star", "eval_limit", "[10]");
    CHECK(c1.ok);
    CHECK(c1.result_json == "20");

    // A) Syntax error on line 3 must refuse reload with file:line:col and keep v1 live.
    const std::string syntax_err_src =
        "load(\"testing.star\", \"assert_eq\")\n"
        "def eval_limit(x):\n"
        "    return (x + )\n";
    auto r_syn = host.load_modules(with_user_module("policy.star", syntax_err_src));
    CHECK(!r_syn.ok);
    CHECK(r_syn.error.find("policy.star:3:") != std::string::npos);
    CHECK(host.live_generation() == 1);
    CHECK(host.call("policy.star", "eval_limit", "[10]").result_json == "20");

    // B) Cyclic load must fail cleanly and preserve v1.
    auto mods_cycle = with_user_module("a.star", "load(\"b.star\", \"B_VAL\")\nA_VAL = 1\n");
    mods_cycle.push_back(ModuleSource{"b.star", "load(\"a.star\", \"A_VAL\")\nB_VAL = 2\n"});
    auto r_cycle = host.load_modules(mods_cycle);
    CHECK(!r_cycle.ok);
    CHECK(r_cycle.error.find("cyclic load detected") != std::string::npos);
    CHECK(host.live_generation() == 1);

    // C) Effectful capability at module top-level load is strictly forbidden.
    const std::string side_effect_toplevel = R"(
store.txn([{"op": "set", "key": "bad", "value": 1}])
def eval_limit(x):
    return x
)";
    auto r_eff = host.load_modules(with_user_module("policy.star", side_effect_toplevel));
    CHECK(!r_eff.ok);
    CHECK(r_eff.error.find("forbidden during module top-level load") != std::string::npos);
    CHECK(host.live_generation() == 1);

    // D) Failing test_* function must block activation with exact file:line:col and keep v1 live.
    const std::string failing_test_src = R"(
load("schema.star", "define_schema", "field_spec")
load("testing.star", "assert_eq")

SCHEMAS = {
    "policy.rule": define_schema("policy.rule", {
        "name": field_spec("str", required = True),
        "limit": field_spec("int", required = True),
    }, version = 1),
}

PINS = {
    "policy.mode": {"type": "str", "value": "strict", "immutable": True},
}

def eval_limit(x):
    return x * 99

def test_broken():
    assert_eq(eval_limit(2), 5)
)";
    auto r_badtest = host.load_modules(with_user_module("policy.star", failing_test_src));
    CHECK(!r_badtest.ok);
    CHECK(r_badtest.error.find("policy.star:20:") != std::string::npos);
    CHECK(host.live_generation() == 1);
    auto still_v1 = host.call("policy.star", "eval_limit", "[10]");
    CHECK(still_v1.ok);
    CHECK(still_v1.result_json == "20");

    // E) Non-additive schema change (removing field `limit`) must be refused.
    const std::string breaking_schema_src = R"(
load("schema.star", "define_schema", "field_spec")

SCHEMAS = {
    "policy.rule": define_schema("policy.rule", {
        "name": field_spec("str", required = True),
    }, version = 2),
}

PINS = {
    "policy.mode": {"type": "str", "value": "strict", "immutable": True},
}

def eval_limit(x):
    return x * 3
)";
    auto r_schema = host.load_modules(with_user_module("policy.star", breaking_schema_src));
    CHECK(!r_schema.ok);
    CHECK(r_schema.error.find("removed field 'limit'") != std::string::npos);
    CHECK(host.live_generation() == 1);

    // E2) Modifying immutable pin must be refused.
    const std::string bad_pin_src = R"(
load("schema.star", "define_schema", "field_spec")

SCHEMAS = {
    "policy.rule": define_schema("policy.rule", {
        "name": field_spec("str", required = True),
        "limit": field_spec("int", required = True),
    }, version = 1),
}

PINS = {
    "policy.mode": {"type": "str", "value": "permissive", "immutable": True},
}

def eval_limit(x):
    return x * 3
)";
    auto r_pin = host.load_modules(with_user_module("policy.star", bad_pin_src));
    CHECK(!r_pin.ok);
    CHECK(r_pin.error.find("immutable pin 'policy.mode'") != std::string::npos);
    CHECK(host.live_generation() == 1);

    // F) Additive schema update + valid tests succeeds and bumps generation to 2.
    const std::string v2_src = R"(
load("schema.star", "define_schema", "field_spec")
load("testing.star", "assert_eq")

SCHEMAS = {
    "policy.rule": define_schema("policy.rule", {
        "name": field_spec("str", required = True),
        "limit": field_spec("int", required = True),
        "reason": field_spec("str", required = False, default = "ok"),
    }, version = 2),
}

PINS = {
    "policy.mode": {"type": "str", "value": "strict", "immutable": True},
}

def eval_limit(x):
    return x * 3

def test_v2_rule():
    assert_eq(eval_limit(10), 30)
)";
    auto r2 = host.load_modules(with_user_module("policy.star", v2_src));
    CHECK(r2.ok);
    CHECK(r2.generation == 2);
    auto c2 = host.call("policy.star", "eval_limit", "[10]");
    CHECK(c2.ok);
    CHECK(c2.result_json == "30");

    std::printf("[PASS] test_reload_failure_rollback_exact_location\n");
}

// A host with no limit of wall time (kNoDeadline) never calls a slow evaluation wrong, a call's or a load's, and keeps every
// other bound; one with a limit refuses the same evaluation by name. The capability takes the time: 20 ms against 1.
void test_no_deadline_is_not_an_error() {
    const std::string src = "def waits():\n    store_get(\"k\")\n    return \"done\"\n"
                            "def spins(n):\n    x = 0\n    for i in range(n):\n        x += i\n    return x\n";
    const auto slow = [](const std::string&, const std::string&, std::string& out, bool& handled) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        out = "null";
        handled = true;
        return true;
    };
    EvalLimits bounded;
    bounded.max_duration_ms = 1;
    EvalLimits patient;
    patient.max_duration_ms = nexus::starlark::kNoDeadline;
    for (const bool limited : {true, false}) {
        CapabilityHost caps;
        caps.set_custom_dispatcher(slow);
        StarlarkHost host(caps, limited ? bounded : patient);
        EvalLimits load;   // the load is not what is tested in the limited host
        CHECK(host.load_modules(with_user_module("slow.star", src), load).ok);
        const auto called = host.call("slow.star", "waits", "[]");
        CHECK(called.ok == !limited);
        if (limited) CHECK(called.error.find("wall-clock deadline exceeded") != std::string::npos);
        const auto spun = host.call("slow.star", "spins", "[10000000]");
        CHECK(!spun.ok);
        if (!limited) CHECK(spun.error.find("deadline") == std::string::npos);
    }
    std::printf("[PASS] test_no_deadline_is_not_an_error\n");
}

// A few lines that use one list twice, thirty times over, hold thirty lists and are a billion as JSON. Refused by name on
// every way out of a script, and what is large but honest is not.
void test_shared_values_as_json_are_bounded() {
    const std::string src = "def _doubled(x, n):\n    for _ in range(n):\n        x = [x, x]\n    return x\n"
                            "def result():\n    return _doubled([1], 30)\n"
                            "def as_dict():\n    return {\"a\": {\"b\": _doubled({\"k\": \"v\"}, 30)}}\n"
                            "def in_struct():\n    x = struct(v = 1)\n    for _ in range(30):\n        x = struct(a = x, b = x)\n"
                            "    return x\n"
                            "def encoded():\n    return len(json.encode(_doubled([1], 30)))\n"
                            "def to_host():\n    return trace_emit(\"kind\", {\"v\": _doubled([1], 30)})\n"
                            "def honest():\n    return [\"x\" * 100 for _ in range(20000)]\n";
    CapabilityHost caps;
    StarlarkHost host(caps);
    CHECK(host.load_modules(with_user_module("wide.star", src)).ok);
    EvalLimits limits;
    limits.max_duration_ms = nexus::starlark::kNoDeadline;
    for (const char* fn : {"result", "as_dict", "in_struct", "encoded", "to_host"}) {
        const auto r = host.call("wide.star", fn, "[]", limits);
        if (r.ok || r.error.find("too large as JSON") == std::string::npos) {
            std::fprintf(stderr, "%s: ok=%d %s\n", fn, r.ok ? 1 : 0, r.error.substr(0, 300).c_str());
        }
        CHECK(!r.ok && r.error.find("too large as JSON") != std::string::npos);
    }
    const auto honest = host.call("wide.star", "honest", "[]", limits);
    CHECK(honest.ok && honest.result_json.size() > 2000000);
    std::printf("[PASS] test_shared_values_as_json_are_bounded\n");
}

void test_step_deadline_heap_recursion_bounds() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);

    const std::string src = R"(
def loop_stmt(n):
    acc = 0
    for i in range(n):
        acc += i
    return acc

def loop_compr(n):
    return len([i * 2 for i in range(n)])

def recurse(n):
    if n <= 0:
        return 0
    return 1 + recurse(n - 1)

def blow_heap():
    return ["A" * 16384 for _ in range(256)]
)";
    auto load = host.load_modules(with_user_module("bounds.star", src));
    CHECK(load.ok);

    // 1. Exact deterministic statement step budget.
    EvalLimits step_cap{};
    step_cap.max_steps = 15;
    step_cap.max_duration_ms = 1000;
    auto r_step = host.call("bounds.star", "loop_stmt", "[100000]", step_cap);
    CHECK(!r_step.ok);
    CHECK(r_step.error.find("step budget exceeded") != std::string::npos);
    CHECK(r_step.stats.steps == 16);

    // 2. Single-statement giant comprehension caught quickly via ticks/deadline.
    EvalLimits compr_cap{};
    compr_cap.max_steps = 20;
    compr_cap.max_ticks = 2000;
    compr_cap.max_duration_ms = 50;
    auto r_compr = host.call("bounds.star", "loop_compr", "[5000000]", compr_cap);
    CHECK(!r_compr.ok);

    // 3. Callstack depth limit.
    EvalLimits depth_cap{};
    depth_cap.max_steps = 100000;
    depth_cap.max_duration_ms = 1000;
    depth_cap.max_callstack_depth = 12;
    auto r_rec = host.call("bounds.star", "recurse", "[100]", depth_cap);
    CHECK(!r_rec.ok);
    CHECK(r_rec.error.find("stack") != std::string::npos ||
          r_rec.error.find("Stack") != std::string::npos);

    // 4. Heap memory cap.
    EvalLimits heap_cap{};
    heap_cap.max_steps = 100000;
    heap_cap.max_duration_ms = 1000;
    heap_cap.max_heap_bytes = 64 * 1024;
    auto r_heap = host.call("bounds.star", "blow_heap", "[]", heap_cap);
    CHECK(!r_heap.ok);
    CHECK(r_heap.error.find("Heap") != std::string::npos ||
          r_heap.error.find("heap") != std::string::npos);

    std::printf("[PASS] test_step_deadline_heap_recursion_bounds\n");
}

void test_capability_isolation_and_secret_ref_safety() {
    CapabilityHost cap_host{CapabilityHost::InMemory{}};
    const std::string raw_secret = "SECRET_BYTES_DO_NOT_EXPOSE_987654";
    cap_host.register_secret("wire_psk", "wire", raw_secret);
    cap_host.set_pin_value("max_peers", "32");

    StarlarkHost host(cap_host);

    const std::string src = R"(
load("testing.star", "assert_eq", "assert_fails", "assert_true")

def use_secret_and_dispatch():
    ref = vault.secret_ref("wire_psk")
    s = str(ref)
    r = repr(ref)
    jres = job.request("wire_rekey", {"target": "peer-a", "token": ref, "peers": config.pin("max_peers")})
    txn_ok = store.txn([
        {"op": "set", "key": "peer/a/state", "value": "armed"},
        {"op": "cas", "key": "peer/a/state", "expected": "armed", "value": "ready"},
    ])
    val = store.get("peer/a/state")
    return {"str": s, "repr": r, "handle": ref.handle, "scope": ref.scope, "job": jres, "txn": txn_ok, "val": val}

def leak_attempt_return():
    return vault.secret_ref("wire_psk")

def leak_attempt_json():
    ref = vault.secret_ref("wire_psk")
    return json.encode(ref)

def forged_secret_handle():
    return job.request("wire_rekey", {"token": {"$secret_ref": "sec_forged_123"}})

def denied_store_prefix():
    return store.get("__internal/root_key")

def bad_cas_rollback():
    store.txn([{"op": "set", "key": "txn/a", "value": 1}])
    return store.txn([
        {"op": "set", "key": "txn/a", "value": 2},
        {"op": "cas", "key": "txn/b", "expected": 999, "value": 3},
    ])

def test_secret_isolation_in_sandbox():
    ref = vault.secret_ref("wire_psk")
    assert_eq(ref.scope, "wire")
    assert_fails(lambda: json.encode(ref), "serialize")
    assert_fails(lambda: store.get("__internal/k"), "denied")
)";
    auto r = host.load_modules(with_user_module("cap.star", src));
    CHECK(r.ok);

    // Ambient IO/filesystem/eval symbols must not exist.
    const std::string ambient_src = "def f():\n    return open('/etc/passwd')\n";
    auto r_amb = host.load_modules(with_user_module("amb.star", ambient_src));
    CHECK(!r_amb.ok);
    CHECK(r_amb.error.find("open") != std::string::npos);

    auto res = host.call("cap.star", "use_secret_and_dispatch", "[]");
    CHECK(res.ok);
    CHECK(res.result_json.find(raw_secret) == std::string::npos);
    CHECK(res.result_json.find("SecretRef(sec_") != std::string::npos);
    CHECK(res.result_json.find("\"val\":\"ready\"") != std::string::npos);

    auto jobs = cap_host.jobs();
    CHECK(jobs.size() == 1);
    CHECK(jobs[0].kind == "wire_rekey");
    CHECK(jobs[0].payload_json.find(raw_secret) == std::string::npos);
    CHECK(jobs[0].payload_json.find("\"$secret_ref\":\"sec_") != std::string::npos);

    // Extract opaque handle and verify C++-only resolution recovers raw_secret.
    size_t pos = jobs[0].payload_json.find("sec_");
    CHECK(pos != std::string::npos);
    size_t end = jobs[0].payload_json.find('"', pos);
    std::string handle = jobs[0].payload_json.substr(pos, end - pos);
    auto resolved = cap_host.resolve_secret_for_host_only(handle);
    CHECK(resolved.has_value());
    CHECK(*resolved == raw_secret);

    // Direct return of SecretRef or json.encode(SecretRef) must be blocked.
    auto r_ret = host.call("cap.star", "leak_attempt_return", "[]");
    CHECK(!r_ret.ok);
    CHECK(r_ret.error.find("opaque") != std::string::npos);

    auto r_json = host.call("cap.star", "leak_attempt_json", "[]");
    CHECK(!r_json.ok);

    // Forged SecretRef handle & denied key prefix must be refused and audited.
    auto r_forged = host.call("cap.star", "forged_secret_handle", "[]");
    CHECK(!r_forged.ok);
    CHECK(r_forged.error.find("unknown SecretRef handle") != std::string::npos);

    auto r_denied = host.call("cap.star", "denied_store_prefix", "[]");
    CHECK(!r_denied.ok);
    CHECK(r_denied.error.find("denied") != std::string::npos);

    // Failed CAS must leave prior store state rolled back cleanly.
    auto r_cas = host.call("cap.star", "bad_cas_rollback", "[]");
    CHECK(!r_cas.ok);
    auto txn_a = cap_host.get_store_value("txn/a");
    CHECK(txn_a.has_value() && *txn_a == "1");
    CHECK(!cap_host.get_store_value("txn/b").has_value());

    // Audit log recorded allowed and refused calls.
    auto audits = cap_host.audit_log();
    bool saw_denied = false;
    bool saw_allowed = false;
    for (const auto& a : audits) {
        if (!a.allowed) saw_denied = true;
        if (a.allowed) saw_allowed = true;
    }
    CHECK(saw_allowed && saw_denied);

    std::printf("[PASS] test_capability_isolation_and_secret_ref_safety (audits=%zu)\n", audits.size());
}

void test_trace_emission_ndjson_and_tla() {
    CapabilityHost cap_host;
    std::vector<TraceRecord> streamed;
    cap_host.set_trace_sink([&](const TraceRecord& r) { streamed.push_back(r); });

    StarlarkHost host(cap_host);
    const std::string src = R"(
load("trace.star", "emit_transition")

def emit_demo():
    trace.emit("begin_reload", {"b": 2})
    emit_transition("activate", {"generation": 2, "has_live": True})
    return True
)";
    CHECK(host.load_modules(with_user_module("tr.star", src)).ok);
    auto r = host.call("tr.star", "emit_demo", "[]");
    CHECK(r.ok);
    CHECK(streamed.size() == 2);

    std::string ndjson = cap_host.trace_ndjson();
    CHECK(ndjson.find("\"action\":\"begin_reload\"") != std::string::npos);
    CHECK(ndjson.find("\"action\":\"activate\"") != std::string::npos);
    CHECK(streamed[0].to_tla_record().find("op |-> \"begin_reload\"") != std::string::npos);

    std::printf("[PASS] test_trace_emission_ndjson_and_tla\n");
}

void test_concurrent_readers_during_live_reload() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);

    const std::string v1 = R"(
load("testing.star", "assert_eq")
def eval_route(x):
    return {"ver": 1, "out": x + 1}
def test_v1():
    assert_eq(eval_route(4)["out"], 5)
)";
    const std::string v2 = R"(
load("testing.star", "assert_eq")
def eval_route(x):
    return {"ver": 2, "out": x + 2}
def test_v2():
    assert_eq(eval_route(4)["out"], 6)
)";
    const std::string broken = R"(
load("testing.star", "assert_eq")
def eval_route(x):
    return {"ver": 999, "out": -1}
def test_fail():
    assert_eq(1, 2)
)";

    CHECK(host.load_modules(with_user_module("route.star", v1)).ok);

    std::atomic<bool> stop{false};
    std::atomic<bool> saw_bad{false};
    std::atomic<uint64_t> reads{0};

    std::vector<std::thread> readers;
    for (int t = 0; t < 6; ++t) {
        readers.emplace_back([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                auto r = host.call("route.star", "eval_route", "[10]");
                if (!r.ok) {
                    saw_bad.store(true);
                    return;
                }
                const bool is_v1 = (r.result_json == "{\"out\":11,\"ver\":1}") ||
                                   (r.result_json == "{\"ver\":1,\"out\":11}");
                const bool is_v2 = (r.result_json == "{\"out\":12,\"ver\":2}") ||
                                   (r.result_json == "{\"ver\":2,\"out\":12}");
                if (!is_v1 && !is_v2) {
                    saw_bad.store(true);
                    return;
                }
                reads.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (int i = 0; i < 16; ++i) {
        CHECK(host.load_modules(with_user_module("route.star", (i % 2 == 0) ? v2 : v1)).ok);
        CHECK(!host.load_modules(with_user_module("route.star", broken)).ok);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    stop.store(true);
    for (auto& th : readers) {
        th.join();
    }

    CHECK(!saw_bad.load());
    CHECK(reads.load() > 100);
    std::printf("[PASS] test_concurrent_readers_during_live_reload (reads=%llu)\n",
                static_cast<unsigned long long>(reads.load()));
}

// The S1 prelude and five user modules, each with one self-test; `ver` makes each bundle's sources its own.
std::vector<ModuleSource> make_reload_bundle(const std::vector<ModuleSource>& base, int ver) {
    std::vector<ModuleSource> mods = base;
    for (int i = 0; i < 5; ++i) {
        std::string src =
            "load(\"testing.star\", \"assert_eq\")\n"
            "load(\"schema.star\", \"define_schema\", \"field_spec\", \"validate_record\")\n"
            "RULE_" + std::to_string(i) + " = define_schema(\"m" + std::to_string(i) +
            ".card\", {\"id\": field_spec(\"str\"), \"prio\": field_spec(\"int\", False, " +
            std::to_string(ver) + ")}, version = 1)\n"
            "def score_" + std::to_string(i) + "(n):\n"
            "    return n * " + std::to_string(i + ver) + "\n"
            "def test_mod_" + std::to_string(i) + "():\n"
            "    res = validate_record(RULE_" + std::to_string(i) + ", {\"id\": \"c1\"})\n"
            "    assert_eq(res[\"ok\"], True)\n"
            "    assert_eq(score_" + std::to_string(i) + "(3), " +
            std::to_string(3 * (i + ver)) + ")\n";
        mods.push_back(ModuleSource{"mod_" + std::to_string(i) + ".star", std::move(src)});
    }
    return mods;
}

// The reload's work, counted with no clock (a13_starlark_unit, every pull request): ten reloads of new bundles are
// each one compile and one new generation, each compiles exactly the prelude's six modules and the five user modules,
// and each runs exactly the self-tests the first load ran (the prelude's and the five user modules' one each). A
// reload that compiled a module twice, ran the self-tests twice or skipped them, or did not publish, fails here on any
// runner, however loaded; a self-test that runs away is stopped by the evaluator's step cap. The 100 ms wall-clock
// budget is test_reload_benchmark_under_100ms, run alone by a13_starlark_reload_bench in the nightly.
void test_reload_work_counts() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);
    const auto base = load_s1_prelude_modules();

    auto first = host.load_modules(make_reload_bundle(base, 1));
    CHECK(first.ok);
    CHECK(first.module_count == base.size() + 5u);
    const size_t prelude_tests = [&] {
        CapabilityHost c;
        StarlarkHost h(c);
        auto r = h.load_modules(base);
        CHECK(r.ok);
        return r.test_count;
    }();
    CHECK(first.test_count == prelude_tests + 5u);
    const uint64_t gen0 = host.live_generation();
    CHECK(first.generation == gen0);
    for (int i = 0; i < 10; ++i) {
        auto r = host.load_modules(make_reload_bundle(base, 2 + i));
        CHECK(r.ok);
        CHECK(r.generation == gen0 + static_cast<uint64_t>(i) + 1u);
        CHECK(host.live_generation() == r.generation);
        CHECK(r.module_count == first.module_count);
        CHECK(r.test_count == first.test_count);
    }
    std::printf("[PASS] test_reload_work_counts (10 reloads: %zu modules and %zu self-tests each, one generation each)\n",
                first.module_count, first.test_count);
}

void test_reload_benchmark_under_100ms() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);

    auto base = load_s1_prelude_modules();
    auto make_bundle = [&](int ver) { return make_reload_bundle(base, ver); };

    // Warmup
    CHECK(host.load_modules(make_bundle(1)).ok);

    // The budget: the slowest of ten reloads is under 100 ms, so one slow reload in ten (a hitch a person would see)
    // fails it. A shared CI runner can take a time slice from any reload, and one lost slice costs more than the
    // budget's margin, so the whole ten-reload measurement is repeated up to kReps times and it passes as soon as one
    // repetition's slowest reload is under the budget. A real regression slows every repetition, so it still fails,
    // and the failure prints every reload of every repetition. Every reload is warm (the warmup above), as before;
    // each loads a bundle no earlier reload loaded.
    constexpr int kIters = 10;
    constexpr int kReps = 5;
    constexpr double kBudgetMs = 100.0;
    double each_ms[kReps][kIters] = {};
    double min_ms = 1e9, avg_ms = 0.0, max_ms = 0.0;
    int ran = 0;
    bool within = false;
    for (int rep = 0; rep < kReps && !within; ++rep) {
        double total_ms = 0.0;
        max_ms = 0.0;
        min_ms = 1e9;
        for (int i = 0; i < kIters; ++i) {
            auto r = host.load_modules(make_bundle(2 + rep * kIters + i));
            CHECK(r.ok);
            double ms = static_cast<double>(r.compile_duration_us) / 1000.0;
            each_ms[rep][i] = ms;
            total_ms += ms;
            if (ms > max_ms) max_ms = ms;
            if (ms < min_ms) min_ms = ms;
        }
        avg_ms = total_ms / static_cast<double>(kIters);
        ran = rep + 1;
        within = max_ms < kBudgetMs;
    }
    if (!within) {
        std::fprintf(stderr,
                     "test_reload_benchmark_under_100ms: in every one of %d repetitions the slowest of %d reloads was "
                     "not under the %.0f ms budget:",
                     ran, kIters, kBudgetMs);
        for (int rep = 0; rep < ran; ++rep) {
            std::fprintf(stderr, "%s #%d [", rep == 0 ? "" : ";", rep + 1);
            for (int i = 0; i < kIters; ++i) std::fprintf(stderr, "%s%.2f", i == 0 ? "" : ", ", each_ms[rep][i]);
            std::fprintf(stderr, "] ms");
        }
        std::fprintf(stderr, "\n");
    }
    CHECK(within);

    std::printf(
        "[PASS] test_reload_benchmark_under_100ms (10 modules + S1 tests: repetition %d of at most %d, min=%.2f ms, "
        "avg=%.2f ms, max=%.2f ms < 100)\n",
        ran, kReps, min_ms, avg_ms, max_ms);
}

uint32_t read_u32_le(const std::vector<uint8_t>& buf, size_t off) {
    uint32_t v = 0;
    std::memcpy(&v, buf.data() + off, sizeof(v));
    return v;
}

void test_eval_ui_arena_limits_and_security() {
    CapabilityHost cap_host;
    cap_host.register_secret("k1", "test", "TOP_SECRET_SHOULD_NOT_ESCAPE");
    StarlarkHost host(cap_host);

    const std::string src = R"(
load("ui.star", "ui")

def view(ctx):
    return ui.surface(
        id = "panel.demo",
        title = "Demo",
        watches = ["sprint/cards/"],
        commands = [ui.command("demo.act", "Act", "do_act", shortcut = "Cmd+A")],
        root = ui.column([
            ui.badge("Ready", tone = "good", action = ui.action("demo.act")),
            ui.cursor_pip(state = "pulse", label = "Emma"),
            ui.text("Viewport " + ui.viewport_class(ctx), key = "vp"),
        ]),
    )

def secret_leak(ctx):
    sref = vault.secret_ref("k1")
    return ui.surface(
        id = "panel.bad",
        root = ui.text(sref),
    )

def closure_leak(ctx):
    return ui.surface(
        id = "panel.bad_closure",
        root = ui.button("Bad", action = {"kind": "command", "target": "x", "payload": lambda: 1}),
    )

def infinite_spin(ctx):
    acc = 0
    for i in range(100000):
        acc += i
    return ui.surface(id = "panel.spin", root = ui.text(str(acc)))

def div_zero(ctx):
    x = 1 / 0
    return ui.surface(id = "panel.err", root = ui.text(str(x)))
)";

    auto r = host.load_modules(with_user_module("ui_surface_test.star", src));
    CHECK(r.ok);

    std::vector<uint8_t> arena_bytes;
    arena_bytes.reserve(64 * 1024);
    const uint8_t* stable_ptr = arena_bytes.data();

    auto ok1 = host.eval_ui("ui_surface_test.star", "view", "{\"viewport\":{\"width\":1280}}", arena_bytes);
    CHECK(ok1.ok);
    CHECK(arena_bytes.size() >= 60);
    CHECK(read_u32_le(arena_bytes, 0) == 0x4955584Eu);
    CHECK(read_u32_le(arena_bytes, 4) == 1u);
    CHECK(read_u32_le(arena_bytes, 28) == 4u); // column + badge + cursor_pip + text
    CHECK(arena_bytes.data() == stable_ptr);

    auto bad_sec = host.eval_ui("ui_surface_test.star", "secret_leak", "{}", arena_bytes);
    CHECK(!bad_sec.ok);
    CHECK(bad_sec.error.find("SecretRef") != std::string::npos);

    auto bad_cls = host.eval_ui("ui_surface_test.star", "closure_leak", "{}", arena_bytes);
    CHECK(!bad_cls.ok);
    CHECK(bad_cls.error.find("closure") != std::string::npos ||
          bad_cls.error.find("function") != std::string::npos);

    EvalLimits tight{};
    tight.max_steps = 50;
    auto bad_steps = host.eval_ui("ui_surface_test.star", "infinite_spin", "{}", arena_bytes, tight);
    CHECK(!bad_steps.ok);
    CHECK(bad_steps.error.find("step budget exceeded") != std::string::npos);

    auto bad_div = host.eval_ui("ui_surface_test.star", "div_zero", "{}", arena_bytes);
    CHECK(!bad_div.ok);
    CHECK(bad_div.err_module == "ui_surface_test.star");
    CHECK(bad_div.err_line >= 30);

    std::printf("[PASS] test_eval_ui_arena_limits_and_security\n");
}


// The modules shipped under <repo_root>/scripts, counted from the files themselves.
//
// load_game_tree loads the regular files named *.star directly inside scripts/prelude, policy,
// tools, fleet, sprint and views (not their subdirectories), test modules (*_test.star)
// included, and skips any name starting with '.' (editor and AppleDouble litter). This count
// is deliberately wider: every *.star anywhere under scripts/, skipping only dot-named files
// and directories. So the two agree exactly when no shipped module sits where the loader does
// not look; a module put in a new directory, a subdirectory or scripts/ itself makes them differ.
size_t count_shipped_star_modules(const std::filesystem::path& repo_root) {
    namespace fs = std::filesystem;
    size_t n = 0;
    std::error_code ec;
    fs::recursive_directory_iterator it(repo_root / "scripts", ec);
    CHECK(!ec);
    for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
        CHECK(!ec);
        const std::string name = it->path().filename().string();
        if (!name.empty() && name[0] == '.') {
            if (it->is_directory(ec)) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (it->is_regular_file(ec) && it->path().extension() == ".star") {
            ++n;
        }
    }
    CHECK(!ec);
    return n;
}

// True when the load succeeded and loaded every shipped module; says the two counts otherwise.
bool every_shipped_module_loaded(const ReloadResult& rep, const std::filesystem::path& repo_root) {
    const size_t shipped = count_shipped_star_modules(repo_root);
    if (rep.ok && shipped > 0 && rep.module_count == shipped) {
        return true;
    }
    std::fprintf(stderr, "module count: loaded %zu, shipped under %s/scripts %zu (load %s)\n",
                 rep.module_count, repo_root.string().c_str(), shipped, rep.ok ? "ok" : "failed");
    return false;
}

void test_full_game_s1_s9_tree_and_ui_surfaces() {
    CapabilityHost caps;
    // Explicit test-only read-only stub for empty sprint store (no silent fallback in live mode).
    caps.set_custom_dispatcher(
        [](const std::string& cap, const std::string& /*args*/, std::string& out, bool& ok) -> bool {
            if (cap == "sprint_store_get") {
                out = R"({"exists":false,"version":0,"value":null})";
                ok = true;
                return true;
            }
            if (cap == "sprint_store_prefix") {
                out = "[]";
                ok = true;
                return true;
            }
            if (cap == "host_clock_now") {
                out = "1796000000000";
                ok = true;
                return true;
            }
            return false;
        });
    StarlarkHost host(caps);
    std::filesystem::path repo_root = std::filesystem::path(NEXUS_S1_PRELUDE_DIR).parent_path().parent_path();
    ReloadResult rep = host.load_game_tree(repo_root.string());
    if (!rep.ok) {
        std::fprintf(stderr, "load_game_tree error: %s\n", rep.error.c_str());
    }
    CHECK(rep.ok);
    // Every shipped module is loaded: the expected count comes from the tree itself, so a new
    // module needs no edit here, and a .star the loader does not pick up fails this line.
    CHECK(every_shipped_module_loaded(rep, repo_root));
    CHECK(rep.test_count >= 48u);

    std::vector<uint8_t> arena_bytes;
    auto s9 = host.eval_ui("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", arena_bytes);
    if (!s9.ok) {
        std::fprintf(stderr, "dashboard eval_ui error: %s\n", s9.error.c_str());
    }
    CHECK(s9.ok);
    CHECK(arena_bytes.size() >= 60u);
    CHECK(arena_bytes[0] == 'N' && arena_bytes[1] == 'X' && arena_bytes[2] == 'U' && arena_bytes[3] == 'I');

    auto s3_fleet = host.eval_ui("scripts/views/fleet_app.star", "build_fleet_surface", "", arena_bytes);
    if (!s3_fleet.ok) {
        std::fprintf(stderr, "fleet_app eval_ui error: %s\n", s3_fleet.error.c_str());
    }
    CHECK(s3_fleet.ok);
    CHECK(arena_bytes.size() >= 60u);

    auto s3_mail = host.eval_ui("scripts/views/mail_app.star", "build_mail_surface", "", arena_bytes);
    if (!s3_mail.ok) {
        std::fprintf(stderr, "mail_app eval_ui error: %s\n", s3_mail.error.c_str());
    }
    CHECK(s3_mail.ok);
    CHECK(arena_bytes.size() >= 60u);

    // The shipped tree compiles with headroom (v1.0.80 f9d705315, #1965: v1's policy compiles stay below a quarter of
    // their heap limit, 512 KiB of 2 MiB). The engine and the window compile it with load_game_tree's default limits
    // (32 MiB of heap); here with a quarter of that. Each module compiles in a fresh heap of its own
    // (Module::with_temp_heap), so this proves the largest module, with its self-tests, stays under 8 MiB: a module
    // that eats the margin fails here by name, not in a server that then runs with no scripts. The smallest limit
    // from 128 KiB to 8 MiB (doubling) that compiles the tree is printed, as v1 prints its peak, for whoever changes
    // the tree.
    {
        const auto limits_with_heap = [](size_t heap) { return EvalLimits{2000000, 0, 5000, heap, 96}; };
        // The limit bites on this tree: in 64 KiB it does not compile, and for the heap limit, not another reason,
        // so the 8 MiB check below is not vacuous.
        const ReloadResult tiny = host.load_game_tree(repo_root.string(), limits_with_heap(64u * 1024u));
        CHECK(!tiny.ok);
        std::string tiny_error = tiny.error;
        std::transform(tiny_error.begin(), tiny_error.end(), tiny_error.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (tiny_error.find("heap") == std::string::npos || tiny_error.find("limit") == std::string::npos) {
            std::fprintf(stderr, "64 KiB compile failed for another reason: %s\n", tiny.error.c_str());
        }
        CHECK(tiny_error.find("heap") != std::string::npos && tiny_error.find("limit") != std::string::npos);
        size_t smallest_kib = 0;
        for (size_t kib : {128u, 256u, 512u, 1024u, 2048u, 4096u, 8192u}) {
            if (host.load_game_tree(repo_root.string(), limits_with_heap(kib * 1024u)).ok) {
                smallest_kib = kib;
                break;
            }
        }
        std::printf("shipped game tree: the smallest heap limit that compiles it is %zu KiB (0: none up to 8 MiB)\n",
                    smallest_kib);
        // Three compiles on the same host and eval thread, after the evaluations above: this shows the answer is the
        // same each time (repeatable), not that nothing grows across many compiles.
        for (int round = 0; round < 3; ++round) {
            const ReloadResult again = host.load_game_tree(repo_root.string(), limits_with_heap(8u * 1024u * 1024u));
            if (!again.ok) {
                std::fprintf(stderr, "round %d: the shipped tree does not compile in 8 MiB: %s\n", round,
                             again.error.c_str());
            }
            CHECK(again.ok);
            CHECK(again.module_count == rep.module_count);
        }
    }

    std::printf("[PASS] test_full_game_s1_s9_tree_and_ui_surfaces (%zu modules, %zu self-tests)\n",
                rep.module_count, rep.test_count);
}

// The derived module count, both ways, on a copy of the real tree in this test's own working
// directory: a module added where the loader looks raises both counts and still passes; a .star
// planted where the loader does not look must fail the check; a dot-named one is skipped by both.
void test_module_count_derived_from_tree_and_reversed() {
    namespace fs = std::filesystem;
    const fs::path repo_root =
        fs::path(NEXUS_S1_PRELUDE_DIR).parent_path().parent_path();
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    CHECK(!ec);
    const ScopedUniqueTempDir copy_guard("a13_module_count_tree", cwd);
    const fs::path copy = copy_guard.path;
    CHECK(!copy.empty() && fs::is_directory(copy) && copy.parent_path() == cwd);

    // Copy every .star under scripts/, keeping its path.
    size_t copied = 0;
    fs::recursive_directory_iterator it(repo_root / "scripts", ec);
    CHECK(!ec);
    for (const fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
        CHECK(!ec);
        if (!it->is_regular_file(ec) || it->path().extension() != ".star") {
            continue;
        }
        const fs::path dst = copy / it->path().lexically_relative(repo_root);
        fs::create_directories(dst.parent_path(), ec);
        CHECK(!ec);
        CHECK(fs::copy_file(it->path(), dst, ec) && !ec);
        ++copied;
    }
    CHECK(!ec);
    const size_t base = count_shipped_star_modules(copy);
    CHECK(base > 0 && copied >= base);

    const auto load_copy = [&]() {
        CapabilityHost caps;
        StarlarkHost host(caps);
        ReloadResult rep = host.load_game_tree(copy.string());
        if (!rep.ok) {
            std::fprintf(stderr, "load_game_tree (copy) error: %s\n", rep.error.c_str());
        }
        return rep;
    };
    const auto plant = [](const fs::path& p, const char* src) {
        std::error_code mk;
        fs::create_directories(p.parent_path(), mk);
        CHECK(!mk);
        std::ofstream f(p, std::ios::binary);
        f << src;
        f.close();
        CHECK(f.good() && fs::is_regular_file(p));
    };
    const auto unplant = [](const fs::path& p) {
        std::error_code rm;
        CHECK(fs::remove(p, rm) && !rm);
    };

    // The copy is the real tree: all of it loads and the counts agree.
    const ReloadResult rep0 = load_copy();
    CHECK(rep0.ok && rep0.module_count == base);
    CHECK(every_shipped_module_loaded(rep0, copy));

    // A new module where the loader looks: both counts rise by one and the check still passes,
    // which is what lets a pull request add a module without editing this test.
    const fs::path added = copy / "scripts" / "views" / "a13_planted_module.star";
    plant(added, "def planted():\n    return 1\n");
    const ReloadResult rep_added = load_copy();
    CHECK(rep_added.ok && rep_added.module_count == base + 1);
    CHECK(count_shipped_star_modules(copy) == base + 1);
    CHECK(every_shipped_module_loaded(rep_added, copy));
    unplant(added);

    // Reversed: a .star the loader skips (a subdirectory, a directory it does not read, scripts/
    // itself) is counted as shipped but not loaded, so the check must fail.
    const fs::path skipped[] = {
        copy / "scripts" / "views" / "nested" / "a13_planted_module.star",
        copy / "scripts" / "unread_dir" / "a13_planted_module.star",
        copy / "scripts" / "a13_planted_module.star",
    };
    for (const auto& p : skipped) {
        plant(p, "def planted():\n    return 1\n");
        CHECK(count_shipped_star_modules(copy) == base + 1);  // the planted file is counted
        const ReloadResult rep_skip = load_copy();
        CHECK(rep_skip.ok && rep_skip.module_count == base);  // and the loader skipped it
        std::fprintf(stderr, "(the next line is the reversed check failing, as it must)\n");
        CHECK(!every_shipped_module_loaded(rep_skip, copy));
        unplant(p);
    }

    // A dot-named file is litter to both: the loader skips it (it would not even compile) and
    // the count leaves it out, so the check passes.
    const fs::path dotted = copy / "scripts" / "views" / "._a13_planted_module.star";
    plant(dotted, "\x80\xFF def broken(:\n");
    CHECK(count_shipped_star_modules(copy) == base);
    const ReloadResult rep_dot = load_copy();
    CHECK(rep_dot.ok && rep_dot.module_count == base);
    CHECK(every_shipped_module_loaded(rep_dot, copy));
    unplant(dotted);

    std::printf("[PASS] test_module_count_derived_from_tree_and_reversed (%zu modules)\n", base);
}

void test_unhandled_capability_fails_closed_no_silent_mock() {
    const std::string probe_src = R"STAR(
def call_gate():
    return edges_run_gate("fictional-stream", "0123456789abcdef", "echo ok")

def call_merge():
    return edges_fetch_and_merge("fictional-repo", "main", "0123456789abcdef")

def call_clock():
    return host_clock_now()

def call_sprint_get():
    return store_get("sprint/meta")

def call_fault_mode():
    return host_fault_mode()

def test_unit_mock_still_works():
    r = edges_run_gate("fictional-stream", "0123456789abcdef", "echo ok")
    assert_true(r["ok"])
    assert_true(host_fault_mode() == "")
)STAR";

    const std::string regular_store_src = R"STAR(
def call_regular_store_get():
    return store_get("regular/key")
)STAR";

    // Live host with partial custom dispatcher (like app/engine/engine.cpp):
    // unhandled capabilities MUST fail closed, never silently fall back to DryRunGameState.
    CapabilityHost caps;
    caps.set_custom_dispatcher(
        [](const std::string& cap, const std::string& /*args*/, std::string& out, bool& ok) -> bool {
            if (cap == "fictional_handled_only") {
                out = "{\"ok\":true}";
                ok = true;
                return true;
            }
            return false;
        });
    StarlarkHost host(caps);
    ReloadResult rep = host.load_modules({
        ModuleSource{"probe.star", probe_src},
        ModuleSource{"previews/foo.star", regular_store_src},
        ModuleSource{"xsprint/bar.star", regular_store_src},
    });
    if (!rep.ok) {
        std::fprintf(stderr, "c4 load_modules error: %s\n", rep.error.c_str());
    }
    CHECK(rep.ok);
    CHECK(rep.test_count == 1u);

    auto g = host.call("probe.star", "call_gate", "[]");
    if (g.ok) {
        std::fprintf(stderr, "C4 FAIL: edges_run_gate silently succeeded via mock: %s\n", g.result_json.c_str());
    }
    CHECK(!g.ok);
    CHECK(g.error.find("not permitted by host policy") != std::string::npos);

    auto m = host.call("probe.star", "call_merge", "[]");
    if (m.ok) {
        std::fprintf(stderr, "C4 FAIL: edges_fetch_and_merge silently succeeded via mock: %s\n", m.result_json.c_str());
    }
    CHECK(!m.ok);
    CHECK(m.error.find("not permitted by host policy") != std::string::npos);

    auto c = host.call("probe.star", "call_clock", "[]");
    if (c.ok) {
        std::fprintf(stderr, "C4 FAIL: host_clock_now silently succeeded via mock: %s\n", c.result_json.c_str());
    }
    CHECK(!c.ok);
    CHECK(c.error.find("unknown host capability") != std::string::npos);

    auto sg = host.call("probe.star", "call_sprint_get", "[]");
    if (sg.ok) {
        std::fprintf(stderr, "C4 FAIL: store_get(sprint/meta) silently succeeded via mock: %s\n", sg.result_json.c_str());
    }
    CHECK(!sg.ok);
    CHECK(sg.error.find("unknown host capability") != std::string::npos);

    auto fm = host.call("probe.star", "call_fault_mode", "[]");
    if (fm.ok) {
        std::fprintf(stderr, "C4 FAIL: host_fault_mode silently succeeded without host: %s\n", fm.result_json.c_str());
    }
    CHECK(!fm.ok);
    CHECK(fm.error.find("unknown host capability") != std::string::npos);

    // A key outside the sprint and views routing asks the host for the plain store_get. This host has a
    // dispatcher that does not take it and no memory of its own, so the answer is the named refusal, not a
    // null read from an in-memory map. A module wrongly routed as views/ or sprint/ would instead be
    // refused as "unknown host capability 'sprint_store_get'".
    auto pv = host.call("previews/foo.star", "call_regular_store_get", "[]");
    if (pv.ok || pv.error.find("sprint_store_get") != std::string::npos) {
        std::fprintf(stderr, "C4 FAIL: previews/foo.star wrongly matched views/ segment or read a mock: %s%s\n",
                     pv.result_json.c_str(), pv.error.c_str());
    }
    CHECK(!pv.ok);
    CHECK(pv.error.find("host capability 'store_get' is not wired in this host") != std::string::npos);

    auto xs = host.call("xsprint/bar.star", "call_regular_store_get", "[]");
    if (xs.ok || xs.error.find("sprint_store_get") != std::string::npos) {
        std::fprintf(stderr, "C4 FAIL: xsprint/bar.star wrongly matched sprint/ segment or read a mock: %s%s\n",
                     xs.result_json.c_str(), xs.error.c_str());
    }
    CHECK(!xs.ok);
    CHECK(xs.error.find("host capability 'store_get' is not wired in this host") != std::string::npos);

    std::printf("[PASS] test_unhandled_capability_fails_closed_no_silent_mock\n");
}

void test_heap_limit_no_overshoot_or_oom_abort() {
    // 1. Compile-time constant-fold guard (strrep.star): compiling an uncalled def with
    //    "x" * 400000000 must NOT allocate 400 MB at compile time, and calling it must fail closed.
    const std::string c2_src = R"STAR(
def huge_oom():
    s = "x" * 1000000
    return len(s * 2000000000)

def huge_list():
    return len([0] * 50000000)

def huge_str_fold():
    return len("x" * 400000000)

def huge_imul():
    s = "x" * 1000
    s *= 1000000
    return len(s)

def math_and_syntax():
    def helper(a, *args, k=2, **kw):
        return a + len(args) * k + len(kw)
    x = 2 + 3 * 4
    y = (2 + 3) * 4
    z = -2 * 3
    w = 2 * 3
    w *= 5
    s = "a * b"
    return [x, y, z, w, helper(1, 10, 20, k=3, m=9), s]
)STAR";

    CapabilityHost caps{CapabilityHost::InMemory{}};
    StarlarkHost host(caps);
    EvalLimits lim;
    lim.max_heap_bytes = 16u * 1024u * 1024u;
    lim.max_steps = 200000u;
    lim.max_duration_ms = 5000u;

    ReloadResult rep = host.load_modules({ModuleSource{"c2.star", c2_src}}, lim);
    if (!rep.ok) {
        std::fprintf(stderr, "c2 load_modules error: %s\n", rep.error.c_str());
    }
    CHECK(rep.ok);

    // Normal math, precedence, *=, *args/**kwargs, and "*" inside string literals must be preserved.
    auto ok_res = host.call("c2.star", "math_and_syntax", "[]", lim);
    if (!ok_res.ok) {
        std::fprintf(stderr, "c2 math_and_syntax error: %s\n", ok_res.error.c_str());
    }
    CHECK(ok_res.ok);
    CHECK(ok_res.result_json == "[14,20,-6,30,8,\"a * b\"]");

    // Runtime huge list multiply: must return clean Starlark error without 50x overshoot.
    auto lr = host.call("c2.star", "huge_list", "[]", lim);
    CHECK(!lr.ok);
    CHECK(lr.error.find("heap limit") != std::string::npos);

    // Compile-time constant-fold string multiply called at runtime: must fail closed cleanly.
    auto sr = host.call("c2.star", "huge_str_fold", "[]", lim);
    CHECK(!sr.ok);
    CHECK(sr.error.find("heap limit") != std::string::npos);

    // Augmented *= multiply: must fail closed cleanly.
    auto im = host.call("c2.star", "huge_imul", "[]", lim);
    CHECK(!im.ok);
    CHECK(im.error.find("heap limit") != std::string::npos);

    // OOM multiply (2 PB String::with_capacity in unfixed starlark-rust): must return clean error, NOT abort!
    auto oom = host.call("c2.star", "huge_oom", "[]", lim);
    CHECK(!oom.ok);
    CHECK(oom.error.find("heap limit") != std::string::npos);

    // Semantic preservation tests (Johnny PR #1251 review):
    //   (a) operator precedence: unary/subscript/additive vs `*`
    //   (b) `x[f()] *= 2` evaluates `f()` EXACTLY ONCE
    //   (c) single-line `if True: x *= 2` and `if True: x[f()] *= 2` parse and run cleanly
    //   (d) `f"{'a' * 100_000_000}"` is caught by the AST-level heap guard!
    const std::string sem_src =
        "def check_semantics():\n"
        "    # (a) precedence\n"
        "    assert_true(2 * -3 == -6)\n"
        "    assert_true(2 * ~3 == -8)\n"
        "    assert_true(2 + 3 * 4 == 14)\n"
        "    assert_true((2 + 3) * 4 == 20)\n"
        "    arr = [5, 7]\n"
        "    assert_true(2 * arr[1] == 14)\n"
        "    # (b) x[f()] *= 2 evaluates f() exactly once\n"
        "    calls = [0]\n"
        "    def idx():\n"
        "        calls[0] = calls[0] + 1\n"
        "        return 0\n"
        "    xs = [3, 9]\n"
        "    xs[idx()] *= 4\n"
        "    assert_true(calls[0] == 1)\n"
        "    assert_true(xs[0] == 12)\n"
        "    # (c) single-line if with *= and indexed *=\n"
        "    v = 5\n"
        "    if True: v *= 3\n"
        "    assert_true(v == 15)\n"
        "    if True: xs[idx()] *= 2\n"
        "    assert_true(calls[0] == 2)\n"
        "    assert_true(xs[0] == 24)\n"
        "    return True\n"
        "def fstring_bomb():\n"
        "    return f\"{'a' * 100000000}\"\n"
        "def dot_imul_bomb():\n"
        "    calls = [0]\n"
        "    def get_obj():\n"
        "        calls[0] = calls[0] + 1\n"
        "        return struct(f = \"x\")\n"
        "    if True: get_obj().f *= 100000000\n"
        "    return calls[0]\n"
        "def dot_imul_eval_once():\n"
        "    def get_obj():\n"
        "        trace_emit(\"dot_call\", {})\n"
        "        return struct(f = 3)\n"
        "    get_obj().f *= 3\n";
    {
        const auto rep = host.load_modules({ModuleSource{"sem_c2.star", sem_src}}, lim);
        if (!rep.ok) {
            std::fprintf(stderr, "C2 semantic load failed: %s\n", rep.error.c_str());
        }
        CHECK(rep.ok);
        const auto ok_res = host.call("sem_c2.star", "check_semantics", "[]", lim);
        if (!ok_res.ok) {
            std::fprintf(stderr, "C2 semantic check failed: %s\n", ok_res.error.c_str());
        }
        CHECK(ok_res.ok && ok_res.result_json == "true");
        const auto fs_res = host.call("sem_c2.star", "fstring_bomb", "[]", lim);
        if (fs_res.ok) {
            std::fprintf(stderr, "C2 FAIL: fstring_bomb escaped heap guard!\n");
        }
        CHECK(!fs_res.ok && fs_res.error.find("heap limit") != std::string::npos);
        const auto dot_bomb = host.call("sem_c2.star", "dot_imul_bomb", "[]", lim);
        if (dot_bomb.ok) {
            std::fprintf(stderr, "C2 FAIL: dot_imul_bomb escaped heap guard!\n");
        }
        CHECK(!dot_bomb.ok && dot_bomb.error.find("heap limit") != std::string::npos);
        const size_t before_traces = caps.trace_records().size();
        const auto dot_once = host.call("sem_c2.star", "dot_imul_eval_once", "[]", lim);
        CHECK(!dot_once.ok);
        CHECK(caps.trace_records().size() == before_traces + 1u);
    }

    std::printf("[PASS] test_heap_limit_no_overshoot_or_oom_abort\n");
}

void test_capability_host_bounded_retention_h4() {
    CapabilityHost host{CapabilityHost::InMemory{}};
    host.register_secret("k1", "net", "super-secret-value");
    std::string out;

    // 1. Audits must stay bounded (<= 4096) under continuous live dispatch (e.g. 60fps window renders).
    for (int i = 0; i < 6000; ++i) {
        CHECK(host.dispatch("store_get", "{\"key\":\"k\"}", out));
    }
    if (host.audit_count() > 4096u) {
        std::fprintf(stderr, "H4 FAIL: audit_count grew without bound (%zu > 4096)\n", host.audit_count());
    }
    CHECK(host.audit_count() <= 4096u);
    {
        uint64_t dropped = 0;
        uint64_t first_seq = 0;
        const auto log = host.audit_log(&dropped, &first_seq);
        CHECK(log.size() == 4096u);
        CHECK(dropped == 6000u - 4096u);
        CHECK(host.dropped_audits() == 6000u - 4096u);
        CHECK(first_seq == 6000u - 4096u + 1u);
        CHECK(log.front().seq == first_seq);
        CHECK(log.back().seq == 6000u);
    }

    // 2. Traces must stay bounded (<= 4096) with strictly monotonic seq.
    for (int i = 0; i < 5000; ++i) {
        CHECK(host.dispatch("trace_emit", "{\"action\":\"tick\",\"fields\":{}}", out));
    }
    CHECK(host.trace_records().size() <= 4096u);
    CHECK(host.trace_records().back().seq == 5000u);
    CHECK(host.trace_records().front().seq == 5000u - 4096u + 1u);
    CHECK(host.dropped_traces() == 5000u - 4096u);

    // 3. Jobs must stay bounded (<= 4096) with strictly monotonic seq.
    for (int i = 0; i < 5000; ++i) {
        CHECK(host.dispatch("job_request", "{\"kind\":\"noop\",\"payload\":{}}", out));
    }
    CHECK(host.jobs().size() <= 4096u);
    CHECK(host.jobs().back().seq == 5000u);
    CHECK(host.jobs().front().seq == 5000u - 4096u + 1u);
    CHECK(host.dropped_jobs() == 5000u - 4096u);

    {
        const auto rs = host.retention_stats();
        CHECK(rs.dropped_audits == (6000u + 5000u + 5000u) - 4096u);
        CHECK(rs.dropped_traces == 5000u - 4096u);
        CHECK(rs.dropped_jobs == 5000u - 4096u);
        CHECK(rs.audit_first_retained_seq == host.audit_log().front().seq);
    }

    // 4. Secret handles must stay bounded (<= 1024), evicting oldest handles while keeping newest valid.
    std::string first_handle;
    std::string last_handle;
    for (int i = 0; i < 2000; ++i) {
        CHECK(host.dispatch("vault_secret_ref", "{\"secret_id\":\"k1\"}", out));
        const auto pos = out.find("\"handle\":\"");
        CHECK(pos != std::string::npos);
        const auto hstart = pos + 10;
        const auto hend = out.find('\"', hstart);
        CHECK(hend != std::string::npos);
        std::string h = out.substr(hstart, hend - hstart);
        if (i == 0) first_handle = h;
        last_handle = std::move(h);
    }
    CHECK(!host.resolve_secret_for_host_only(first_handle).has_value());
    const auto resolved = host.resolve_secret_for_host_only(last_handle);
    CHECK(resolved.has_value() && *resolved == "super-secret-value");

    std::printf("[PASS] test_capability_host_bounded_retention_h4\n");
}


// Audit 2026-12-22, 06 H4 (roadmap row 3.3). store_get, store_txn, job_request and trace_emit used to be
// answered from the host's own memory whenever nothing else took them: "committed" for a write that was lost
// on restart, "accepted" for a job nobody ran. Each case below fails if such an answer comes back.
void test_unbacked_capabilities_refuse_by_name() {
    struct Call {
        const char* cap;
        const char* args;
    };
    const Call kCalls[] = {
        {"store_get", R"({"key":"cards/1"})"},
        {"store_txn", R"({"ops":[{"op":"set","key":"cards/1","value":1}]})"},
        {"job_request", R"({"kind":"build","payload":{}})"},
        {"trace_emit", R"({"action":"tick","fields":{}})"},
    };
    const auto expect_refused = [&](CapabilityHost& host, const char* what) {
        for (const Call& c : kCalls) {
            std::string out = "stale";
            const bool ok = host.dispatch(c.cap, c.args, out);
            if (ok) {
                std::fprintf(stderr, "H4 FAIL (%s): %s was answered from memory: %s\n", what, c.cap, out.c_str());
            }
            CHECK(!ok);
            CHECK(out == std::string("host capability '") + c.cap + "' is not wired in this host");
        }
        // Nothing was kept, and each refusal is in the audit as a refusal.
        CHECK(!host.get_store_value("cards/1").has_value());
        CHECK(host.jobs().empty());
        CHECK(host.trace_records().empty());
        const auto log = host.audit_log();
        CHECK(log.size() == 4u);
        for (const auto& a : log) {
            CHECK(!a.allowed);
            CHECK(a.summary.find("is not wired in this host") != std::string::npos);
        }
    };

    // 1. A host nobody wired (app/application's, or one somebody forgets to give a dispatcher).
    {
        CapabilityHost host;
        CHECK(!host.serves_from_memory());
        expect_refused(host, "no dispatcher");
        // A value put there from C++ does not make the host a store for scripts.
        host.set_store_value("cards/1", "\"seeded\"");
        std::string out;
        CHECK(!host.dispatch("store_get", R"({"key":"cards/1"})", out));
        CHECK(out == "host capability 'store_get' is not wired in this host");
    }

    // 2. A host whose dispatcher takes other capabilities but declines these: the engine's two hosts.
    {
        CapabilityHost contextual;
        int contextual_seen = 0;
        contextual.set_contextual_dispatcher(
            [&](const std::string&, const std::string&, const CapabilityHost::CallContext&, std::string&,
                bool& handled) {
                ++contextual_seen;
                handled = false;
                return false;
            });
        expect_refused(contextual, "declining contextual dispatcher");
        CHECK(contextual_seen == 4);

        CapabilityHost custom;
        int custom_seen = 0;
        custom.set_custom_dispatcher([&](const std::string&, const std::string&, std::string&, bool& handled) {
            ++custom_seen;
            handled = false;
            return false;
        });
        expect_refused(custom, "declining custom dispatcher");
        CHECK(custom_seen == 4);
    }

    // 3. Backed by the dispatcher: its answer comes back as it gave it, success or failure, and the host
    //    adds no record of its own.
    {
        CapabilityHost host;
        host.set_custom_dispatcher([](const std::string& cap, const std::string&, std::string& out, bool& handled) {
            handled = true;
            if (cap == "store_txn") {
                out = "store failed: disk full";
                return false;
            }
            out = "{\"from\":\"engine\"}";
            return true;
        });
        std::string out;
        CHECK(host.dispatch("store_get", kCalls[0].args, out));
        CHECK(out == "{\"from\":\"engine\"}");
        CHECK(!host.dispatch("store_txn", kCalls[1].args, out));
        CHECK(out == "store failed: disk full");
        CHECK(host.dispatch("job_request", kCalls[2].args, out));
        CHECK(out == "{\"from\":\"engine\"}");
        CHECK(host.dispatch("trace_emit", kCalls[3].args, out));
        CHECK(out == "{\"from\":\"engine\"}");
        CHECK(!host.get_store_value("cards/1").has_value());
        CHECK(host.jobs().empty());
        CHECK(host.trace_records().empty());
    }

    // 4. A trace sink backs trace_emit and nothing else: the record reaches it; taken away, refused again.
    {
        CapabilityHost host;
        std::vector<TraceRecord> got;
        host.set_trace_sink([&](const TraceRecord& r) { got.push_back(r); });
        std::string out;
        CHECK(host.dispatch("trace_emit", R"({"action":"tick","fields":{"n":1}})", out));
        CHECK(out == "true");
        CHECK(got.size() == 1u);
        CHECK(got[0].action == "tick");
        CHECK(got[0].fields_json.find("\"n\":1") != std::string::npos);
        CHECK(!host.dispatch("store_txn", kCalls[1].args, out));
        CHECK(!host.dispatch("store_get", kCalls[0].args, out));
        CHECK(!host.dispatch("job_request", kCalls[2].args, out));
        host.set_trace_sink(nullptr);
        CHECK(!host.dispatch("trace_emit", kCalls[3].args, out));
        CHECK(out == "host capability 'trace_emit' is not wired in this host");
        CHECK(got.size() == 1u);
    }

    // 5. Refusals that come first still come first: a disabled capability and a denied key keep their own
    //    words, so "not wired" never hides a policy answer.
    {
        CapabilitySet pol;
        pol.job_request = false;
        CapabilityHost host(pol);
        std::string out;
        CHECK(!host.dispatch("job_request", kCalls[2].args, out));
        CHECK(out == "capability 'job_request' is disabled");
        CHECK(!host.dispatch("store_get", R"({"key":"__internal/root"})", out));
        CHECK(out.find("denied by host policy") != std::string::npos);
    }

    // 6. The in-memory host is a choice made at construction: it is the store, the job list and the trace.
    {
        CapabilityHost host{CapabilityHost::InMemory{}};
        CHECK(host.serves_from_memory());
        CHECK(!host.is_dry_run());
        std::string out;
        CHECK(host.dispatch("store_txn", kCalls[1].args, out));
        CHECK(out == "{\"committed\":true,\"ops\":1}");
        CHECK(host.dispatch("store_get", kCalls[0].args, out));
        CHECK(out == "1");
        CHECK(host.dispatch("job_request", kCalls[2].args, out));
        CHECK(host.jobs().size() == 1u);
        CHECK(host.dispatch("trace_emit", kCalls[3].args, out));
        CHECK(host.trace_records().size() == 1u);
    }

    // 7. Through a script. Self-tests run in the dry-run sandbox, which is in-memory, so they still pass
    //    and leave the host untouched; the same calls made live on the unwired host fail with the name.
    {
        CapabilityHost caps;
        const auto sandbox = caps.make_dry_run_sandbox();
        CHECK(sandbox->is_dry_run());
        CHECK(sandbox->serves_from_memory());

        StarlarkHost host(caps);
        const std::string src = R"(
load("testing.star", "assert_eq", "assert_true")

def test_sandbox_serves_self_tests():
    store.txn([{"op": "set", "key": "t/a", "value": 7}])
    assert_eq(store.get("t/a"), 7)
    assert_true(job.request("build", {})["accepted"])
    assert_true(trace.emit("tick", {}))

def live_txn():
    return store.txn([{"op": "set", "key": "t/a", "value": 7}])

def live_get():
    return store.get("t/a")

def live_job():
    return job.request("build", {})

def live_trace():
    return trace.emit("tick", {})
)";
        const auto rep = host.load_modules(with_user_module("unwired.star", src));
        if (!rep.ok) {
            std::fprintf(stderr, "H4 load error: %s\n", rep.error.c_str());
        }
        CHECK(rep.ok);
        CHECK(caps.audit_count() == 0u);
        const std::pair<const char*, const char*> live[] = {
            {"live_txn", "store_txn"},
            {"live_get", "store_get"},
            {"live_job", "job_request"},
            {"live_trace", "trace_emit"},
        };
        for (const auto& [fn, cap] : live) {
            const auto res = host.call("unwired.star", fn, "[]");
            if (res.ok) {
                std::fprintf(stderr, "H4 FAIL: %s reported %s on a host that kept nothing\n", fn,
                             res.result_json.c_str());
            }
            CHECK(!res.ok);
            CHECK(res.error.find(std::string("host capability '") + cap + "' is not wired in this host") !=
                  std::string::npos);
        }
        CHECK(!caps.get_store_value("t/a").has_value());
        CHECK(caps.jobs().empty());
        CHECK(caps.trace_records().empty());
    }

    std::printf("[PASS] test_unbacked_capabilities_refuse_by_name\n");
}

// Audit 2026-12-22, 06 M6 (roadmap row 3.3). bus_send's builtin answered True whatever the host said. A host
// that answers false (not sent) must reach the script as False, and a host that refuses must reach it as an error.
void test_bus_send_returns_the_host_answer() {
    CapabilityHost caps;
    std::string answer = "false";
    bool host_ok = true;
    int sends = 0;
    caps.set_custom_dispatcher([&](const std::string& cap, const std::string&, std::string& out, bool& handled) {
        if (cap != "bus_send") {
            handled = false;
            return false;
        }
        handled = true;
        ++sends;
        out = answer;
        return host_ok;
    });
    StarlarkHost host(caps);
    const std::string src = R"(
def deal():
    return bus_send("emma", "DEAL", {"consumer": "c1.w1"})
)";
    const auto rep = host.load_modules(with_user_module("dealer.star", src));
    if (!rep.ok) {
        std::fprintf(stderr, "M6 load error: %s\n", rep.error.c_str());
    }
    CHECK(rep.ok);

    auto r = host.call("dealer.star", "deal", "[]");
    if (!r.ok || r.result_json != "false") {
        std::fprintf(stderr, "M6 FAIL: bus_send reported %s%s when the host answered false\n", r.result_json.c_str(),
                     r.error.c_str());
    }
    CHECK(r.ok);
    CHECK(r.result_json == "false");

    answer = "true";
    r = host.call("dealer.star", "deal", "[]");
    CHECK(r.ok);
    CHECK(r.result_json == "true");

    answer = "bus send refused: unknown_ai: no AI named emma";
    host_ok = false;
    r = host.call("dealer.star", "deal", "[]");
    CHECK(!r.ok);
    CHECK(r.error.find("bus send refused: unknown_ai") != std::string::npos);
    CHECK(sends == 3);

    std::printf("[PASS] test_bus_send_returns_the_host_answer\n");
}

void test_custom_dispatcher_enforces_capability_policy_h2() {
    CapabilityHost host;
    int custom_calls = 0;
    host.set_custom_dispatcher([&](const std::string& cap, const std::string&, std::string& out, bool& handled) {
        ++custom_calls;
        handled = true;
        out = "{\"ok\":true,\"cap\":\"" + cap + "\"}";
        return true;
    });

    // 1. store_get = false must block BOTH store_get and sprint_store_get / host_store_get BEFORE custom_dispatcher_ runs
    {
        CapabilitySet pol;
        pol.store_get = false;
        host.set_policy(pol);
        std::string out;
        CHECK(!host.dispatch("store_get", "{\"key\":\"cards/1\"}", out));
        CHECK(!host.dispatch("sprint_store_get", "{\"key\":\"sprint/cards/1\"}", out));
        CHECK(!host.dispatch("host_store_get", "{\"key\":\"fleet/nodes/1\"}", out));
        CHECK(custom_calls == 0);
    }

    // 2. denied_key_prefixes must block __internal/ and system/ on custom store capabilities
    {
        CapabilitySet pol;
        pol.denied_key_prefixes = {"__internal/", "system/"};
        host.set_policy(pol);
        std::string out;
        CHECK(!host.dispatch("sprint_store_get", "{\"key\":\"__internal/secret\"}", out));
        CHECK(!host.dispatch("host_store_list", "{\"prefix\":\"system/\"}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[{\"key\":\"system/cfg\",\"op\":\"set\",\"value\":1}]}", out));
        CHECK(!host.dispatch("sprint_store_get", "{\"key\":\"cards/../secret\"}", out));
        CHECK(custom_calls == 0);
    }

    // 3. store_txn = false must block sprint_store_cas_tx and host_store_commit
    {
        CapabilitySet pol;
        pol.store_txn = false;
        host.set_policy(pol);
        std::string out;
        CHECK(!host.dispatch("sprint_store_cas_tx", "{\"ops\":[]}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[]}", out));
        CHECK(custom_calls == 0);
    }

    // 4. job_request policy and allowed_job_kinds must block disallowed custom job_request calls
    {
        CapabilitySet pol;
        pol.allowed_job_kinds = {"build"};
        host.set_policy(pol);
        std::string out;
        CHECK(!host.dispatch("job_request", "{\"kind\":\"deploy\",\"payload\":{}}", out));
        CHECK(custom_calls == 0);
        // Permitted job kind passes through to custom_dispatcher_
        CHECK(host.dispatch("job_request", "{\"kind\":\"build\",\"payload\":{}}", out));
        CHECK(custom_calls == 1);
    }

    // 5. Default-deny allowlist: unlisted names and test-only mutation hooks MUST be refused before custom_dispatcher_
    {
        CapabilitySet pol;
        host.set_policy(pol);
        std::string out;
        const int before = custom_calls;
        CHECK(!host.dispatch("fictional_unlisted_cap", "{}", out));
        CHECK(!host.dispatch("jobs_set_now_ms", "{\"ms\":12345}", out));
        CHECK(!host.dispatch("host_clock_set", "{\"ms\":12345}", out));
        CHECK(!host.dispatch("host_grants_set", "{\"actor\":\"emma\",\"grants\":[\"admin\"]}", out));
        CHECK(!host.dispatch("host_store_reset", "{}", out));
        CHECK(custom_calls == before);
    }

    // 6. Real-field key validation on actual engine payload shapes (kind/name, expected/writes maps)
    {
        CapabilitySet pol;
        pol.denied_key_prefixes = {"__internal/", "system/"};
        host.set_policy(pol);
        std::string out;
        const int before = custom_calls;
        CHECK(!host.dispatch("host_store_get", "{\"kind\":\"__internal\",\"name\":\"secret\"}", out));
        CHECK(!host.dispatch("host_store_get", "{\"kind\":\"cards\",\"name\":\"../escape\"}", out));
        CHECK(!host.dispatch("host_store_list", "{\"kind\":\"system\"}", out));
        CHECK(!host.dispatch("host_store_list", "{\"kind\":\"cards/..\"}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[{\"op\":\"put\",\"kind\":\"system\",\"name\":\"cfg\"}]}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[{\"op\":\"put\",\"kind\":\"cards\",\"name\":\"../x\"}]}", out));
        CHECK(!host.dispatch("sprint_store_cas_tx", "{\"expected\":{\"__internal/k\":null},\"writes\":{}}", out));
        CHECK(!host.dispatch("sprint_store_cas_tx", "{\"expected\":{},\"writes\":{\"system/k\":1}}", out));
        CHECK(!host.dispatch("sprint_store_cas_tx", "{\"expected\":{},\"writes\":{\"cards/../x\":1}}", out));
        CHECK(custom_calls == before);
    }

    // 7. Permitted custom capabilities (including valid kind/name & writes maps) pass through cleanly
    {
        CapabilitySet pol;
        host.set_policy(pol);
        std::string out;
        const int before = custom_calls;
        CHECK(host.dispatch("sprint_store_get", "{\"key\":\"sprint/cards/42\"}", out));
        CHECK(host.dispatch("host_store_get", "{\"kind\":\"cards\",\"name\":\"42\"}", out));
        CHECK(host.dispatch("host_store_list", "{\"kind\":\"cards\"}", out));
        CHECK(host.dispatch("sprint_store_cas_tx", "{\"expected\":{\"sprint/c1\":null},\"writes\":{\"sprint/c1\":1}}", out));
        CHECK(host.dispatch("bus_who", "{}", out));
        CHECK(host.dispatch("host_has_grant", "{\"actor\":\"emma\",\"grant\":\"admin\"}", out));
        CHECK(custom_calls == before + 6);
    }

    // 8. Malformed host_store_* shapes are refused loudly and audited (never skipped)
    {
        CapabilitySet pol;
        host.set_policy(pol);
        std::string out;
        const int before = custom_calls;
        CHECK(!host.dispatch("host_store_get", "{}", out));
        CHECK(!host.dispatch("host_store_get", "{\"kind\":\"cards\"}", out));
        CHECK(!host.dispatch("host_store_get", "{\"name\":\"42\"}", out));
        CHECK(!host.dispatch("host_store_get", "{\"kind\":123,\"name\":\"42\"}", out));
        CHECK(!host.dispatch("host_store_list", "{}", out));
        CHECK(!host.dispatch("host_store_list", "{\"kind\":123}", out));
        CHECK(!host.dispatch("host_store_commit", "{}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[123]}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[{\"op\":\"put\",\"kind\":\"cards\"}]}", out));
        CHECK(!host.dispatch("host_store_commit", "{\"ops\":[{\"op\":\"put\",\"name\":\"42\"}]}", out));
        CHECK(custom_calls == before);
    }

    // Audit log recorded the policy refusals with allowed == false
    const auto audits = host.audit_log();
    int refused = 0;
    for (const auto& a : audits) {
        if (!a.allowed) ++refused;
    }
    CHECK(refused >= 10);
    std::printf("[PASS] test_custom_dispatcher_enforces_capability_policy_h2\n");
}

void test_c1_stack_overflow_guards() {
    CapabilityHost caps;
    StarlarkHost host(caps);

    // 1. Compile-time vector A: 5000 chained `+` terms (e5000.star from game.md C1) must return a clean error, never abort.
    std::string e5000 = "def f():\n    x = 1";
    for (int i = 0; i < 5000; ++i) e5000 += " + 1";
    e5000 += "\n    return x\n";
    {
        const auto rep = host.load_modules({ModuleSource{"e5000.star", e5000}});
        CHECK(!rep.ok);
        CHECK(!rep.error.empty());
    }

    // 2. Compile-time vector B: 8000 nested parentheses must return a clean error, never abort.
    std::string parens = "def g():\n    return " + std::string(8000, '(') + "1" + std::string(8000, ')') + "\n";
    {
        const auto rep = host.load_modules({ModuleSource{"parens8000.star", parens}});
        CHECK(!rep.ok);
        CHECK(!rep.error.empty());
    }

    // 3. Runtime vector A: json.encode on 300-deep nested dict (d300.star from game.md C1) must return a clean error, never abort.
    const std::string d300 =
        "def h_dict():\n"
        "    a = {}\n"
        "    for i in range(300):\n"
        "        a = {\"k\": a}\n"
        "    return json.encode(a)\n"
        "def h_list():\n"
        "    a = []\n"
        "    for i in range(300):\n"
        "        a = [a]\n"
        "    return json.encode(a)\n"
        "def h_ok():\n"
        "    return json.decode(json.encode({\"a\": [1, 2, True, None]}))\n"
        "def h_rec(n):\n"
        "    return h_rec(n + 1)\n";
    {
        const auto rep = host.load_modules({ModuleSource{"d300.star", d300}});
        CHECK(rep.ok);
        const auto r_ok = host.call("d300.star", "h_ok", "[]");
        CHECK(r_ok.ok);
        const auto r_dict = host.call("d300.star", "h_dict", "[]");
        CHECK(!r_dict.ok && !r_dict.error.empty());
        const auto r_list = host.call("d300.star", "h_list", "[]");
        CHECK(!r_list.ok && !r_list.error.empty());
        const auto r_rec = host.call("d300.star", "h_rec", "[0]");
        CHECK(!r_rec.ok && !r_rec.error.empty());
    }

    // 4. Compile-time vector C: 5000 backslash-continued `+ 1` lines & parenthesized chain must not bypass op limit.
    std::string e5000_bs = "def f_bs():\n    x = 1";
    for (int i = 0; i < 5000; ++i) e5000_bs += " \\\n + 1";
    e5000_bs += "\n    return x\n";
    {
        const auto rep = host.load_modules({ModuleSource{"e5000_bs.star", e5000_bs}});
        CHECK(!rep.ok && !rep.error.empty());
    }
    std::string e5000_paren = "def f_p():\n    x = (1)";
    for (int i = 0; i < 5000; ++i) e5000_paren += " + (1)";
    e5000_paren += "\n    return x\n";
    {
        const auto rep = host.load_modules({ModuleSource{"e5000_paren.star", e5000_paren}});
        CHECK(!rep.ok && !rep.error.empty());
    }

    // 5. Runtime vector B: json.decode on 10,000-deep JSON must fail cleanly BEFORE serde_json overflows.
    // 6. Runtime vector C: json.encode on 100-deep nested struct must NOT bypass depth limit via to_json().
    // 7. Runtime vector D: 10,000-deep nested list with str(), repr(), and == must never overflow the stack.
    const std::string deep_rt =
        "def h_decode_deep():\n"
        "    s = \"[\" * 10000 + \"]\" * 10000\n"
        "    return json.decode(s)\n"
        "def h_struct_deep():\n"
        "    a = struct(v=1)\n"
        "    for i in range(100):\n"
        "        a = struct(k=a)\n"
        "    return json.encode(a)\n"
        "def h_deep_str():\n"
        "    x = []\n"
        "    for _ in range(10000):\n"
        "        x = [x]\n"
        "    return len(str(x))\n"
        "def h_deep_repr():\n"
        "    x = []\n"
        "    for _ in range(10000):\n"
        "        x = [x]\n"
        "    return len(repr(x))\n"
        "def h_deep_eq():\n"
        "    x = []\n"
        "    y = []\n"
        "    for _ in range(10000):\n"
        "        x = [x]\n"
        "        y = [y]\n"
        "    return x == y\n";
    {
        const auto rep = host.load_modules({ModuleSource{"deep_rt.star", deep_rt}});
        CHECK(rep.ok);
        const auto r_dec = host.call("deep_rt.star", "h_decode_deep", "[]");
        CHECK(!r_dec.ok && r_dec.error.find("depth") != std::string::npos);
        const auto r_st = host.call("deep_rt.star", "h_struct_deep", "[]");
        CHECK(!r_st.ok && r_st.error.find("depth") != std::string::npos);
        // str, repr, == on 10,000-deep list must fail cleanly (bounded depth, never abort on 1MB stack):
        const auto r_str = host.call("deep_rt.star", "h_deep_str", "[]");
        CHECK(!r_str.ok && r_str.error.find("depth") != std::string::npos);
        const auto r_repr = host.call("deep_rt.star", "h_deep_repr", "[]");
        CHECK(!r_repr.ok && r_repr.error.find("depth") != std::string::npos);
        const auto r_eq = host.call("deep_rt.star", "h_deep_eq", "[]");
        CHECK(!r_eq.ok && r_eq.error.find("recursion") != std::string::npos);
    }

    // 7. f-string `{...}` 5,000-term `+` chain must be refused before parser:
    {
        std::string fstr_src = "def h_fstr():\n    return f\"{1";
        for (int i = 0; i < 5000; ++i) fstr_src += " + 1";
        fstr_src += "}\"\n";
        const auto rep = host.load_modules({ModuleSource{"fstr_chain.star", fstr_src}});
        CHECK(!rep.ok && rep.error.find("operator chain exceeds limit") != std::string::npos);
    }

    // 8. json.encode supports enum, set, namespace and explicitly refuses >64-bit ints:
    {
        const std::string enc_src =
            "Color = enum(\"red\", \"blue\")\n"
            "def h_enum():\n"
            "    return json.encode(Color(\"red\"))\n"
            "def h_set():\n"
            "    return json.encode(set([1, 2]))\n"
            "def h_ns():\n"
            "    return json.encode(namespace(a = 1, b = Color(\"blue\")))\n"
            "def h_big():\n"
            "    return json.encode(1 << 100)\n";
        const auto rep = host.load_modules({ModuleSource{"json_types.star", enc_src}});
        CHECK(rep.ok);
        const auto re = host.call("json_types.star", "h_enum", "[]");
        CHECK(re.ok && re.result_json.find("red") != std::string::npos);
        const auto rs = host.call("json_types.star", "h_set", "[]");
        CHECK(rs.ok && rs.result_json.find("1") != std::string::npos && rs.result_json.find("2") != std::string::npos);
        const auto rn = host.call("json_types.star", "h_ns", "[]");
        CHECK(rn.ok && rn.result_json.find("blue") != std::string::npos);
        const auto rb = host.call("json_types.star", "h_big", "[]");
        CHECK(!rb.ok && rb.error.find("64-bit") != std::string::npos);
    }

    // 8. Sound-bound test (Johnny PR #1250 review):
    //    Build the deepest 1-element tuple `(x,)` (~35,000 levels, ~912 KiB) & list `[x]` (~15,000 levels)
    //    that fit inside `max_heap_bytes = 1 MiB` on a caller thread with only a 1 MiB OS stack,
    //    and pass them through ALL FOUR implicit recursive walks: `"%s" % (x,)`, `"{}".format(x)`,
    //    `f"{x}"`, and `print(x)` — NONE may crash!
    const std::string implicit_src =
        "def make_deep_tuple(n):\n"
        "    x = ()\n"
        "    for _ in range(n):\n"
        "        x = (x,)\n"
        "    return x\n"
        "def make_deep_list(n):\n"
        "    x = []\n"
        "    for _ in range(n):\n"
        "        x = [x]\n"
        "    return x\n"
        "def fmt_pct(n):\n"
        "    return len(\"%s\" % (make_deep_tuple(n),))\n"
        "def fmt_format(n):\n"
        "    return len(\"{}\".format(make_deep_tuple(n)))\n"
        "def fmt_fstr(n):\n"
        "    x = make_deep_tuple(n)\n"
        "    return len(f\"{x}\")\n"
        "def fmt_print(n):\n"
        "    print(make_deep_list(n))\n"
        "    return True\n";
    {
        EvalLimits tight{};
        tight.max_steps = 500000;
        tight.max_heap_bytes = 1024u * 1024u; // 1 MiB heap -> ~35k tuple / ~15k list
        const auto rep = host.load_modules({ModuleSource{"implicit_c1.star", implicit_src}}, tight);
        CHECK(rep.ok);

        auto run_all_four = [&]() {
            const auto r_pct = host.call("implicit_c1.star", "fmt_pct", "[35000]", tight);
            CHECK(r_pct.ok);
            const auto r_fmt = host.call("implicit_c1.star", "fmt_format", "[35000]", tight);
            CHECK(r_fmt.ok);
            const auto r_fstr = host.call("implicit_c1.star", "fmt_fstr", "[35000]", tight);
            CHECK(r_fstr.ok);
            const auto r_prt = host.call("implicit_c1.star", "fmt_print", "[15000]", tight);
            CHECK(r_prt.ok);
        };

#if !defined(_WIN32)
        struct Ctx { decltype(run_all_four)* fn; };
        Ctx ctx{&run_all_four};
        pthread_attr_t attr;
        CHECK(pthread_attr_init(&attr) == 0);
        CHECK(pthread_attr_setstacksize(&attr, 1024u * 1024u) == 0); // 1 MiB caller stack!
        pthread_t tid{};
        auto entry = [](void* arg) -> void* {
            (*static_cast<Ctx*>(arg)->fn)();
            return nullptr;
        };
        CHECK(pthread_create(&tid, &attr, entry, &ctx) == 0);
        CHECK(pthread_join(tid, nullptr) == 0);
        pthread_attr_destroy(&attr);
#else
        run_all_four();
#endif
    }

    std::printf("[PASS] test_c1_stack_overflow_guards\n");
}

void test_game_tree_dotfiles_and_live_reload_c3() {
    namespace fs = std::filesystem;
    const ScopedUniqueTempDir tmp_guard("nexus_a13_c3_live_reload");
    const fs::path tmp = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(tmp / "scripts" / "tools", ec);
    {
        std::ofstream f(tmp / "scripts" / "tools" / "sample.star", std::ios::binary);
        f << "def greet():\n    return \"v1\"\n";
    }
    {
        // AppleDouble dotfile with invalid UTF-8 and broken syntax: must be skipped!
        std::ofstream f(tmp / "scripts" / "tools" / "._sample.star", std::ios::binary);
        f << "\x80\xFF def broken(:\n";
    }
    CapabilityHost caps;
    StarlarkHost host(caps);
    const auto rep1 = host.load_game_tree(tmp.string());
    CHECK(rep1.ok);
    const auto c1 = host.call("scripts/tools/sample.star", "greet", "[]");
    CHECK(c1.ok && c1.result_json == "\"v1\"");
    const uint64_t g1 = rep1.generation;

    // Unchanged tree must be a no-op (changed == false, same generation).
    bool changed = true;
    const auto rep_noop = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(rep_noop.ok && !changed && rep_noop.generation == g1);

    // Live edit v1 -> v2 must reload and bump generation.
    {
        std::ofstream f(tmp / "scripts" / "tools" / "sample.star", std::ios::binary);
        f << "def greet():\n    return \"v2-live\"\n";
    }
    const auto rep2 = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(rep2.ok && changed && rep2.generation > g1);
    const auto c2 = host.call("scripts/tools/sample.star", "greet", "[]");
    CHECK(c2.ok && c2.result_json == "\"v2-live\"");

    // Broken live edit must fail cleanly and keep last-good v2 serving!
    {
        std::ofstream f(tmp / "scripts" / "tools" / "sample.star", std::ios::binary);
        f << "def greet(: broken\n";
    }
    const auto rep_bad = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!rep_bad.ok && !changed && rep_bad.generation == rep2.generation);
    const auto c_still_v2 = host.call("scripts/tools/sample.star", "greet", "[]");
    CHECK(c_still_v2.ok && c_still_v2.result_json == "\"v2-live\"");

    // Unchanged broken edit must not recompile on repeated ticks.
    const auto rep_bad_again = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!rep_bad_again.ok && !changed && rep_bad_again.generation == rep2.generation);

    // An unrelated load error must not replace the rejected tree's diagnostic.
    const auto unrelated = host.load_game_tree((tmp / "missing-root").string());
    CHECK(!unrelated.ok && unrelated.error != rep_bad.error);
    const auto cached_rejection = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!cached_rejection.ok && !changed && cached_rejection.error == rep_bad.error);
    CHECK(host.last_error() == rep_bad.error);

    // Restoring a rejected tree restores its compile diagnostic.
    fs::rename(tmp / "scripts", tmp / "away", ec);
    CHECK(!ec);
    const auto missing = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!missing.ok && !changed && missing.error != rep_bad.error);
    fs::rename(tmp / "away", tmp / "scripts", ec);
    CHECK(!ec);
    const auto rejected_again = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!rejected_again.ok && !changed && rejected_again.error == rep_bad.error);

    // Exact revert: no generation bump, no stale error. Check both reload APIs.
    CHECK(!host.last_error().empty());
    const auto sample = tmp / "scripts" / "tools" / "sample.star";
    {
        std::ofstream f(sample, std::ios::binary);
        f << "def greet():\n    return \"v2-live\"\n";
    }
    changed = true;
    const auto reverted = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(reverted.ok && !changed && reverted.generation == rep2.generation);
    CHECK(reverted.error.empty() && host.last_error().empty());

    // Losing the directory and finding it again exercises the cached stamp path.
    fs::rename(tmp / "scripts", tmp / "away", ec);
    CHECK(!ec && !host.reload_game_tree_if_changed(tmp.string()).ok);
    CHECK(!host.last_error().empty());
    fs::rename(tmp / "away", tmp / "scripts", ec);
    CHECK(!ec);
    const auto restored = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(restored.ok && !changed && restored.generation == rep2.generation);
    CHECK(host.last_error().empty());

    // A path that replaced a script directory must fail discovery.
    const auto tools_path = sample.parent_path();
    fs::rename(tools_path, tmp / "tools-away", ec);
    CHECK(!ec);
    {
        std::ofstream f(tools_path, std::ios::binary);
        f << "not a directory\n";
    }
    const auto bad_dir = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!bad_dir.ok && !changed && bad_dir.generation == rep2.generation);
    CHECK(bad_dir.error.find("not a directory") != std::string::npos);
    fs::remove(tools_path, ec);
    CHECK(!ec);
    fs::rename(tmp / "tools-away", tools_path, ec);
    CHECK(!ec);
    const auto recovered_dir = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(recovered_dir.ok && !changed && recovered_dir.generation == rep2.generation);

#if !defined(_WIN32)
    // A discovery failure must preserve the previously published bundle.
    const auto loop = sample.parent_path() / "loop.star";
    fs::create_symlink(loop.filename(), loop, ec);
    CHECK(!ec);
    const auto refused = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(!refused.ok && !changed && refused.generation == rep2.generation);
    CHECK(refused.error.find("loop.star") != std::string::npos);
    const auto still_live = host.call("scripts/tools/sample.star", "greet", "[]");
    CHECK(still_live.ok && still_live.result_json == "\"v2-live\"");
    fs::remove(loop, ec);
    CHECK(!ec);
    const auto after_loop = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(after_loop.ok && !changed && after_loop.generation == rep2.generation);
#endif

    StarlarkHost directory_host(caps);
    const auto tools = sample.parent_path().string();
    const auto loaded = directory_host.load_from_directory(tools);
    CHECK(loaded.ok);
    {
        std::ofstream f(sample, std::ios::binary);
        f << "def greet(: broken\n";
    }
    CHECK(!directory_host.reload_if_changed(tools, {}).ok);
    CHECK(!directory_host.last_error().empty());
    {
        std::ofstream f(sample, std::ios::binary);
        f << "def greet():\n    return \"v2-live\"\n";
    }
    changed = true;
    const auto same = directory_host.reload_if_changed(tools, {}, &changed);
    CHECK(same.ok && !changed && same.generation == loaded.generation);
    CHECK(directory_host.last_error().empty());

    // Fixing the script live recovers cleanly to v3!
    {
        std::ofstream f(tmp / "scripts" / "tools" / "sample.star", std::ios::binary);
        f << "def greet():\n    return \"v3\"\n";
    }
    const auto rep3 = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(rep3.ok && changed && rep3.generation > rep2.generation);
    const auto c3 = host.call("scripts/tools/sample.star", "greet", "[]");
    CHECK(c3.ok && c3.result_json == "\"v3\"");
    fs::remove_all(tmp, ec);
    std::printf("[PASS] test_game_tree_dotfiles_and_live_reload_c3\n");
}

void test_game_tree_reload_after_other_loaders() {
    namespace fs = std::filesystem;
    const ScopedUniqueTempDir tmp_guard("nexus_a13_reload_switch");
    const auto tools = tmp_guard.path / "scripts" / "tools";
    const auto root = tmp_guard.path.string();
    CHECK(fs::create_directories(tools));
    {
        std::ofstream f(tools / "sample.star", std::ios::binary);
        f << "def greet():\n    return \"game\"\n";
    }

    CapabilityHost caps;
    StarlarkHost host(caps);
    CHECK(host.load_game_tree(root).ok);
    const auto direct = host.load_modules({{"sample.star", "def greet():\n    return \"direct\"\n"}});
    CHECK(direct.ok);
    bool changed = false;
    const auto after_direct = host.reload_game_tree_if_changed(root, &changed);
    CHECK(after_direct.ok && changed && after_direct.generation > direct.generation);
    const auto directory = host.load_from_directory(tools.string());
    CHECK(directory.ok);
    changed = false;
    const auto after_directory = host.reload_game_tree_if_changed(root, &changed);
    CHECK(after_directory.ok && changed && after_directory.generation > directory.generation);
    const auto result = host.call("scripts/tools/sample.star", "greet");
    CHECK(result.ok && result.result_json == "\"game\"");

    // A rejection with tiny limits is retried when the caller allows a normal compile.
    {
        std::ofstream f(tools / "sample.star", std::ios::binary);
        f << "def greet():\n    return \"updated\"\n"
          << "def test_compile_budget():\n"
          << "    total = 0\n"
          << "    for n in range(8):\n"
          << "        total += n\n";
    }
    EvalLimits tiny{};
    tiny.max_steps = 1;
    const auto limited = host.reload_game_tree_if_changed(root, &changed, tiny);
    CHECK(!limited.ok && !changed && limited.generation == after_directory.generation);
    const auto recovered = host.reload_game_tree_if_changed(root, &changed);
    CHECK(recovered.ok && changed && recovered.generation > limited.generation);
    CHECK(host.last_error().empty());
    std::printf("[PASS] test_game_tree_reload_after_other_loaders\n");
}

void test_c3_empty_dir_sentinel_and_concurrent_reload() {
    namespace fs = std::filesystem;
    const ScopedUniqueTempDir tmp_guard("nexus_c3_empty_concurrent");
    const fs::path tmp = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(tmp / "scripts" / "tools", ec);

    // 1. Empty scripts directory MUST produce a real sentinel digest and short-circuit on second tick!
    CapabilityHost caps;
    StarlarkHost host(caps);
    const auto rep0 = host.load_game_tree(tmp.string());
    CHECK(!rep0.ok && !rep0.error.empty());
    bool changed = true;
    const auto rep0_again = host.reload_game_tree_if_changed(tmp.string(), &changed);
    if (changed || rep0_again.compile_duration_us != 0u || rep0_again.error != rep0.error) {
        std::fprintf(stderr, "C3 FAIL: empty scripts directory did not short-circuit (changed=%d us=%llu)\n",
                     changed ? 1 : 0, (unsigned long long)rep0_again.compile_duration_us);
    }
    CHECK(!rep0_again.ok && !changed && rep0_again.compile_duration_us == 0u && rep0_again.error == rep0.error);

    // 2. Two threads racing reload_game_tree_if_changed while scripts edit/break/fix must be race-free.
    {
        std::ofstream f(tmp / "scripts" / "tools" / "race.star", std::ios::binary);
        f << "def val():\n    return 1\n";
    }
    CHECK(host.reload_game_tree_if_changed(tmp.string()).ok);

    std::atomic<bool> stop{false};
    std::atomic<int> reloads_a{0};
    std::atomic<int> reloads_b{0};
    auto worker = [&](std::atomic<int>& counter) {
        while (!stop.load(std::memory_order_relaxed)) {
            bool ch = false;
            auto r = host.reload_game_tree_if_changed(tmp.string(), &ch);
            (void)r;
            (void)host.last_error();
            counter.fetch_add(1, std::memory_order_relaxed);
        }
    };
    std::thread t1(worker, std::ref(reloads_a));
    std::thread t2(worker, std::ref(reloads_b));
    for (int i = 2; i <= 12; ++i) {
        const fs::path dst = tmp / "scripts" / "tools" / "race.star";
        const fs::path staging = tmp / "scripts" / "tools" / ".race.star.tmp";
        {
            std::ofstream f(staging, std::ios::binary);
            if (i % 3 == 0) {
                f << "def val(: broken_" << i << "\n";
            } else {
                f << "def val():\n    return " << i << "\n";
            }
        }
        fs::rename(staging, dst, ec);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    stop.store(true, std::memory_order_relaxed);
    t1.join();
    t2.join();
    CHECK(reloads_a.load() > 0 && reloads_b.load() > 0);
    // Final edit is i=12 (broken), so fix to i=13 and verify clean recovery:
    {
        const fs::path dst = tmp / "scripts" / "tools" / "race.star";
        const fs::path staging = tmp / "scripts" / "tools" / ".race.star.tmp";
        {
            std::ofstream f(staging, std::ios::binary);
            f << "def val():\n    return 13\n";
        }
        fs::rename(staging, dst, ec);
    }
    const auto rep_final = host.reload_game_tree_if_changed(tmp.string(), &changed);
    CHECK(rep_final.ok && host.last_error().empty());
    const auto c_final = host.call("scripts/tools/race.star", "val", "[]");
    CHECK(c_final.ok && c_final.result_json == "13");

    fs::remove_all(tmp, ec);
    std::printf("[PASS] test_c3_empty_dir_sentinel_and_concurrent_reload\n");
}

// The C++ side of the Starlark bridge (json_lite) keeps an int over 32 bits exact both ways: a whole number above
// INT64_MAX was parsed as a double, so 18446744073709551615 went back to Starlark as 1.8446744073709552e+19.
void test_json_lite_ints_over_32_bits_stay_exact() {
    const std::string xs = "[1800000006000,-1800000006000,9223372036854775807,9223372036854775808,"
                           "18446744073709551615,9007199254740993]";
    detail::JsonValue v;
    std::string err;
    CHECK(detail::parse_json(xs, v, err));
    CHECK(v.as_array() != nullptr && v.as_array()->size() == 6u);
    for (const auto& item : *v.as_array()) {
        CHECK(std::get_if<double>(&item.data) == nullptr);
    }
    CHECK(std::get_if<int64_t>(&(*v.as_array())[0].data) != nullptr);
    CHECK(std::get_if<int64_t>(&(*v.as_array())[2].data) != nullptr);
    CHECK(detail::json_dump(v) == xs);
}

} // namespace

int main(int argc, char** argv) {
    // --reload-bench: the wall-clock reload budget alone (a13_starlark_reload_bench, label nightly). A wall-clock
    // budget in per-commit CI failed loaded runners for changes with nothing wrong, so the unit run holds the reload
    // by count (test_reload_work_counts) and the nightly holds the time.
    if (argc >= 2 && std::strcmp(argv[1], "--reload-bench") == 0) {
        test_reload_benchmark_under_100ms();
        std::printf("A13 RELOAD BENCH PASSED\n");
        return 0;
    }
    test_s1_prelude_load_and_self_tests();
    test_reload_failure_rollback_exact_location();
    test_step_deadline_heap_recursion_bounds();
    test_no_deadline_is_not_an_error();
    test_shared_values_as_json_are_bounded();
    test_capability_isolation_and_secret_ref_safety();
    test_custom_dispatcher_enforces_capability_policy_h2();
    test_trace_emission_ndjson_and_tla();
    test_concurrent_readers_during_live_reload();
    test_reload_work_counts();
    test_eval_ui_arena_limits_and_security();
    test_full_game_s1_s9_tree_and_ui_surfaces();
    test_module_count_derived_from_tree_and_reversed();
    test_unhandled_capability_fails_closed_no_silent_mock();

    test_heap_limit_no_overshoot_or_oom_abort();
    test_capability_host_bounded_retention_h4();
    test_unbacked_capabilities_refuse_by_name();
    test_bus_send_returns_the_host_answer();
    test_c1_stack_overflow_guards();
    test_game_tree_dotfiles_and_live_reload_c3();
    test_game_tree_reload_after_other_loaders();
    test_c3_empty_dir_sentinel_and_concurrent_reload();
    test_json_lite_ints_over_32_bits_stay_exact();
    std::printf("ALL A13+S1 STARLARK TESTS PASSED\n");
    return 0;
}
