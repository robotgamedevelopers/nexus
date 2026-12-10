#include "engine/engine.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while (0)

int main() {
    using namespace nexus::app::engine;
    const auto tmp = std::filesystem::temp_directory_path() / "nexus_engine_starlark_live_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);

    EngineConfig cfg;
    cfg.state_dir = tmp.string();
    cfg.repo_root = NEXUS_LIVE_REPO_ROOT;

    UnifiedServerEngine eng(cfg);
    const auto st = eng.open(false);
    CHECK(st.ok());

    // 1. Live api_read_verb("rented", {}) exercises host_clock_now through handle_rpc.
    {
        const std::string resp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"game/fleet/orchestrator.star","fn":"api_read_verb","args":["rented",{}]})");
        if (resp.find("\"ok\":true") == std::string::npos) {
            std::fprintf(stderr, "api_read_verb(rented) failed: %s\n", resp.c_str());
            return 1;
        }
        CHECK(resp.find("\"overdue_alerts\"") != std::string::npos);
    }

    // 2. Live api_write + api_history exercises host_store_commit + host_store_history through handle_rpc.
    {
        const std::string wresp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"game/fleet/records.star","fn":"api_write","args":[{"kind":"machine","op":"add","name":"fictional-box","actor":"emma","reason":"live history test","fields":{"user":"fictional-user","os":"linux","arch":"x86_64"}}]})");
        if (wresp.find("\"ok\":true") == std::string::npos) {
            std::fprintf(stderr, "api_write failed: %s\n", wresp.c_str());
            return 1;
        }
        const std::string hresp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"game/fleet/records.star","fn":"api_history","args":["machine","fictional-box",0,20,0]})");
        if (hresp.find("\"ok\":true") == std::string::npos ||
            hresp.find("fictional-box") == std::string::npos ||
            hresp.find("live history test") == std::string::npos) {
            std::fprintf(stderr, "api_history failed: %s\n", hresp.c_str());
            return 1;
        }
    }

    // 3. Live run_tick must not call test-only jobs_set_now_ms (succeeds cleanly on empty sprint state).
    {
        const std::string resp = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"game/sprint/run.star","fn":"run_tick","args":[1000]})");
        if (resp.find("\"ok\":true") == std::string::npos) {
            std::fprintf(stderr, "run_tick failed: %s\n", resp.c_str());
            return 1;
        }
    }

    // 4. Unwired edge/git/play capabilities and test-only seed hooks remain refused fail-closed live.
    {
        const std::string r1 = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"game/fleet/guards.star","fn":"walk_seed_guard","args":["p",[]]})");
        CHECK(r1.find("\"ok\":false") != std::string::npos);

        const std::string r2 = eng.handle_rpc(
            "emma",
            R"({"op":"starlark.call","module":"game/fleet/orchestrator.star","fn":"api_status","args":["run-1"]})");
        CHECK(r2.find("\"ok\":false") != std::string::npos);
    }

    eng.close();
    std::filesystem::remove_all(tmp, ec);
    std::printf("[PASS] app_engine_starlark_live_test\n");
    return 0;
}
