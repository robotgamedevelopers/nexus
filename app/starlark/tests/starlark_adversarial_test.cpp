#include "json_lite.h"
#include "starlark.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::starlark;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

struct TempDir {
    std::filesystem::path path;
    TempDir() {
#if !defined(_WIN32)
        std::string tmpl = (std::filesystem::temp_directory_path() / "nexus_starlark_adv_XXXXXX").string();
        char* made = ::mkdtemp(tmpl.data());
        if (made != nullptr) path = made;
#else
        path = std::filesystem::temp_directory_path() / "nexus_starlark_adv_win";
        std::filesystem::create_directories(path);
#endif
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write_file(const std::filesystem::path& p, const std::string& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

void test_ffi_nul_bytes_and_empty_inputs() {
    CapabilityHost caps;
    StarlarkHost host(caps);

    // Call & eval_ui before any bundle loaded must fail cleanly
    CHECK(!host.call("m", "f", "[]").ok);
    std::vector<uint8_t> arena_bytes;
    CHECK(!host.eval_ui("m", "f", "{}", arena_bytes).ok);

    // Invalid module names (empty, embedded NUL) rejected
    CHECK(!host.load_modules({ModuleSource{"", "def f(): return 1"}}).ok);
    CHECK(!host.load_modules({ModuleSource{std::string("m\0evil", 6), "def f(): return 1"}}).ok);

    // Load a valid module
    const auto r_ok = host.load_modules({ModuleSource{
        "adv.star",
        "def echo(x):\n    return x\n"
        "def ui_ok(ctx):\n    return {\"kind\": \"column\", \"children\": []}\n",
    }});
    CHECK(r_ok.ok && r_ok.generation == 1u);

    // Bad reload (syntax error) must preserve live generation 1!
    const auto r_bad = host.load_modules({ModuleSource{"adv.star", "def broken(:\n"}});
    CHECK(!r_bad.ok && r_bad.generation == 1u);
    const auto c_still_ok = host.call("adv.star", "echo", "[42]");
    CHECK(c_still_ok.ok && c_still_ok.result_json == "42");

    // Malformed args_json, unknown module/fn, embedded NULs rejected cleanly
    CHECK(!host.call("adv.star", "echo", "{not-json").ok);
    CHECK(!host.call("adv.star", "missing_fn", "[]").ok);
    CHECK(!host.call("missing.star", "echo", "[]").ok);
    CHECK(!host.call(std::string("adv.star\0x", 10), "echo", "[1]").ok);
    CHECK(!host.call("adv.star", std::string("echo\0x", 6), "[1]").ok);

    // eval_ui rejects empty names and embedded NULs in module_name, fn_name, ctx_json!
    CHECK(!host.eval_ui("", "ui_ok", "{}", arena_bytes).ok);
    CHECK(!host.eval_ui("adv.star", "", "{}", arena_bytes).ok);
    CHECK(!host.eval_ui(std::string("adv.star\0x", 10), "ui_ok", "{}", arena_bytes).ok);
    CHECK(!host.eval_ui("adv.star", std::string("ui_ok\0x", 7), "{}", arena_bytes).ok);
    CHECK(!host.eval_ui("adv.star", "ui_ok", std::string("{}\0evil", 7), arena_bytes).ok);
}

void test_limits_step_recursion_and_heap() {
    CapabilityHost caps;
    StarlarkHost host(caps);

    const auto r = host.load_modules({ModuleSource{
        "limits.star",
        "def spin():\n"
        "    total = 0\n"
        "    for i in range(1000000):\n"
        "        total += i\n"
        "    return total\n"
        "def rec(n):\n"
        "    return rec(n + 1)\n"
        "def ok():\n"
        "    return 7\n",
    }});
    CHECK(r.ok);

    EvalLimits tight_steps;
    tight_steps.max_steps = 500;
    tight_steps.max_duration_ms = 500;
    const auto c_spin = host.call("limits.star", "spin", "[]", tight_steps);
    CHECK(!c_spin.ok && !c_spin.error.empty());

    EvalLimits tight_stack;
    tight_stack.max_callstack_depth = 16;
    const auto c_rec = host.call("limits.star", "rec", "[0]", tight_stack);
    CHECK(!c_rec.ok && !c_rec.error.empty());

    // Host remains healthy and responsive after both limit aborts!
    const auto c_ok = host.call("limits.star", "ok", "[]");
    CHECK(c_ok.ok && c_ok.result_json == "7");
}

void test_capability_host_policy_and_json_lite_edges() {
    CapabilityHost caps;
    caps.register_secret("GH_TOKEN", "github", "ghp_super_secret_value_123");

    std::string out;
    // Denied prefixes, traversal, NUL, empty, oversized (>256B) store keys refused!
    CHECK(!caps.dispatch("store_get", R"({"key":""})", out));
    CHECK(!caps.dispatch("store_get", R"({"key":"__internal/secret"})", out));
    CHECK(!caps.dispatch("store_get", R"({"key":"system/config"})", out));
    CHECK(!caps.dispatch("store_get", R"({"key":"a/../b"})", out));
    CHECK(!caps.dispatch("store_get", "{\"key\":\"" + std::string(300u, 'k') + "\"}", out));
    CHECK(!caps.dispatch("store_get", R"({"key":"bad\u0000key"})", out));

    // Secret reference returns opaque handle, NEVER the raw secret!
    CHECK(caps.dispatch("vault_secret_ref", R"({"secret_id":"GH_TOKEN","scope":"github"})", out));
    CHECK(out.find("ghp_super_secret_value_123") == std::string::npos);

    // json_lite.h edges: deep nesting (>64), unpaired surrogates, non-finite float dump
    detail::JsonValue jv;
    std::string err;
    CHECK(!detail::parse_json(std::string(128u, '[') + std::string(128u, ']'), jv, err));
    CHECK(!detail::parse_json(R"("\uD800")", jv, err));
    CHECK(!detail::parse_json(R"("\uDC00")", jv, err));

    detail::JsonValue nan_v = detail::JsonValue(std::numeric_limits<double>::quiet_NaN());
    detail::JsonValue inf_v = detail::JsonValue(std::numeric_limits<double>::infinity());
    CHECK(detail::json_dump(nan_v) == "null");
    CHECK(detail::json_dump(inf_v) == "null");
}

void test_load_from_directory_with_raii_tempdir() {
    TempDir td;
    CHECK(!td.path.empty());
    CapabilityHost caps;
    StarlarkHost host(caps);

    // Non-existent directory fails cleanly
    CHECK(!host.load_from_directory((td.path / "nope").string()).ok);

    // Load v1 from temp dir, fail on broken v2 (preserving v1), then hot-reload clean v2
    const auto dir = td.path / "scripts";
    write_file(dir / "mod.star", "def val():\n    return 10\n");
    const auto r1 = host.load_from_directory(dir.string());
    CHECK(r1.ok && r1.generation == 1u);
    CHECK(host.call("mod.star", "val", "[]").result_json == "10");

    write_file(dir / "mod.star", "def val(:\n");
    const auto r_broken = host.load_from_directory(dir.string());
    CHECK(!r_broken.ok && r_broken.generation == 1u);
    CHECK(host.call("mod.star", "val", "[]").result_json == "10");

    write_file(dir / "mod.star", "def val():\n    return 20\n");
    const auto r2 = host.load_from_directory(dir.string());
    CHECK(r2.ok && r2.generation == 2u);
    CHECK(host.call("mod.star", "val", "[]").result_json == "20");
}

}  // namespace

int main() {
    test_ffi_nul_bytes_and_empty_inputs();
    test_limits_step_recursion_and_heap();
    test_capability_host_policy_and_json_lite_edges();
    test_load_from_directory_with_raii_tempdir();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_starlark_adversarial_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_starlark_adversarial_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
