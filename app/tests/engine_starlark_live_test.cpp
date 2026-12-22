#include "engine/engine.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <atomic>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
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


#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while (0)

int main() {
    using namespace nexus::app::engine;
    const ScopedUniqueTempDir tmp_guard("nexus_engine_starlark_live_test");
    const auto tmp = tmp_guard.path;
    std::error_code ec;

    EngineConfig cfg;
    cfg.state_dir = tmp.string();
    cfg.repo_root = NEXUS_LIVE_REPO_ROOT;

    UnifiedServerEngine eng(cfg);
    const auto st = eng.open(false);
    CHECK(st.ok());
    CHECK(eng.grant_capability("emma", "registry.machine.add").ok());
    CHECK(eng.grant_capability("emma", "registry.machine.set").ok());
    CHECK(eng.grant_capability("emma", "sprint.coordinate").ok());

    // 1. Live api_read_verb("rented", {}) exercises host_clock_now through handle_rpc.
    {
        const std::string resp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/fleet/orchestrator.star","fn":"api_read_verb","args":["rented",{}]})");
        if (resp.find("\"ok\":true") == std::string::npos) {
            std::fprintf(stderr, "api_read_verb(rented) failed: %s\n", resp.c_str());
            return 1;
        }
        CHECK(resp.find("\"overdue_alerts\"") != std::string::npos);
    }

    // 2. Live api_write + api_history exercises host_store_commit + host_store_history through handle_rpc,
    //    and consecutive writes record advancing at_ms timestamps.
    {
        const std::string w1 = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/fleet/records.star","fn":"api_write","args":[{"kind":"machine","op":"add","name":"fictional-box","actor":"emma","reason":"live history test","fields":{"user":"fictional-user","os":"linux","arch":"x86_64"}}]})");
        CHECK(w1.find("\"ok\":true") != std::string::npos);

        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        const std::string w2 = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/fleet/records.star","fn":"api_write","args":[{"kind":"machine","op":"set","name":"fictional-box","actor":"emma","reason":"second write","fields":{"note":"updated"}}]})");
        CHECK(w2.find("\"ok\":true") != std::string::npos);

        const std::string hresp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/fleet/records.star","fn":"api_history","args":["machine","fictional-box",0,20,0]})");
        CHECK(hresp.find("\"ok\":true") != std::string::npos);
        CHECK(hresp.find("fictional-box") != std::string::npos);
        CHECK(hresp.find("live history test") != std::string::npos);
        CHECK(hresp.find("second write") != std::string::npos);
        const auto p1 = hresp.find("\"at_ms\":");
        CHECK(p1 != std::string::npos);
        const auto p2 = hresp.find("\"at_ms\":", p1 + 8);
        CHECK(p2 != std::string::npos);
        const std::uint64_t newer_ms = std::stoull(hresp.substr(p1 + 8));
        const std::uint64_t older_ms = std::stoull(hresp.substr(p2 + 8));
        CHECK(newer_ms > older_ms);
    }

    // 3. Live run_tick must not call test-only jobs_set_now_ms (succeeds cleanly on empty sprint state).
    {
        const std::string resp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/sprint/run.star","fn":"run_tick","args":[1000]})");
        if (resp.find("\"ok\":true") == std::string::npos) {
            std::fprintf(stderr, "run_tick failed: %s\n", resp.c_str());
            return 1;
        }
    }

    // 4. Unwired edge/git/play capabilities and test-only seed hooks remain refused fail-closed live.
    {
        const std::string r1 = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/fleet/guards.star","fn":"walk_seed_guard","args":["p",[]]})");
        CHECK(r1.find("\"ok\":false") != std::string::npos);

        const std::string r2 = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"scripts/fleet/orchestrator.star","fn":"api_status","args":["run-1"]})");
        CHECK(r2.find("\"ok\":false") != std::string::npos);
    }

    // 5. Live production clock (default open(), no ManualClock) advances in real time for host_clock_now & jobs_now_ms.
    {
        const ScopedUniqueTempDir tmp_clk_guard("nexus_engine_live_clock_test");
        const auto tmp_clk = tmp_clk_guard.path;

        EngineConfig ccfg;
        ccfg.state_dir = tmp_clk.string();
        UnifiedServerEngine ceng(ccfg);
        CHECK(ceng.open(false).ok());
        const auto lr = ceng.starlark().load_modules({nexus::starlark::ModuleSource{
            "test_clock.star",
            "def now():\n    return host_clock_now()\ndef jnow():\n    return jobs_now_ms()\n"}});
        CHECK(lr.ok);
        const auto c1 = ceng.starlark().call("test_clock.star", "now", "[]");
        CHECK(c1.ok);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        const auto c2 = ceng.starlark().call("test_clock.star", "now", "[]");
        CHECK(c2.ok);
        const std::uint64_t t1 = std::stoull(c1.result_json);
        const std::uint64_t t2 = std::stoull(c2.result_json);
        if (!(t2 > t1)) {
            std::fprintf(stderr, "host_clock_now frozen: t1=%llu t2=%llu\n",
                         static_cast<unsigned long long>(t1),
                         static_cast<unsigned long long>(t2));
            return 1;
        }

        const auto jc1 = ceng.starlark().call("test_clock.star", "jnow", "[]");
        CHECK(jc1.ok);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        const auto jc2 = ceng.starlark().call("test_clock.star", "jnow", "[]");
        CHECK(jc2.ok);
        const std::uint64_t j1 = std::stoull(jc1.result_json);
        const std::uint64_t j2 = std::stoull(jc2.result_json);
        CHECK(j2 != j1);
        ceng.close();
        std::filesystem::remove_all(tmp_clk, ec);
    }

    eng.close();
    std::filesystem::remove_all(tmp, ec);

    // 6. Explicit ManualClock injection via EngineConfig::clock_override works for deterministic tests.
    {
        const ScopedUniqueTempDir tmp2_guard("nexus_engine_starlark_manual_clock_test");
        const auto tmp2 = tmp2_guard.path;

        nexus::app::bus::ManualClock mc(1800000001000ULL);
        EngineConfig mcfg;
        mcfg.state_dir = tmp2.string();
        mcfg.clock_override = &mc;

        UnifiedServerEngine meng(mcfg);
        CHECK(meng.open(false).ok());
        const auto lr = meng.starlark().load_modules({nexus::starlark::ModuleSource{
            "test_clock.star",
            "def now():\n    return host_clock_now()\ndef jnow():\n    return jobs_now_ms()\n"}});
        CHECK(lr.ok);
        const auto m1 = meng.starlark().call("test_clock.star", "now", "[]");
        CHECK(m1.ok && std::stoull(m1.result_json) == 1800000001000ULL);
        mc.advance(5000ULL);
        const auto m2 = meng.starlark().call("test_clock.star", "now", "[]");
        CHECK(m2.ok && std::stoull(m2.result_json) == 1800000006000ULL);
        // Audit 06 L1 (game M1): jobs_now_ms is the whole Unix time in ms, never wrapped (it was taken modulo
        // 1e9, every 11.6 days, and cut to 32 bits), so a lease reckoned across the wrap stays right.
        const auto j1 = meng.starlark().call("test_clock.star", "jnow", "[]");
        CHECK(j1.ok && j1.result_json == "1800000006000");
        mc.set(1800999999999ULL);
        const auto j2 = meng.starlark().call("test_clock.star", "jnow", "[]");
        mc.advance(2ULL);
        const auto j3 = meng.starlark().call("test_clock.star", "jnow", "[]");
        CHECK(j2.ok && j3.ok && j2.result_json == "1800999999999" && j3.result_json == "1801000000001");
        meng.close();
        std::filesystem::remove_all(tmp2, ec);
    }

    std::printf("[PASS] app_engine_starlark_live_test\n");
    return 0;
}
