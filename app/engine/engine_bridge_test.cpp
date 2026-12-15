// Red-first / regression tests for handle_rpc op "nova.cli.bridge" (PR #1249 follow-up):
//   1. Non-capable caller MUST be refused (fail closed without spawning).
//   2. Hanging bridged tool (stays up after stdout goes quiet) MUST be killed at deadline.
#include "app/engine/engine.h"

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

        // 4. host_has_grant must consult bridge_caps (never fail open for untrusted-ai or empty actor/grant).
        {
            std::string out_json;
            bool handled = false;
            CHECK(eng.dispatch_starlark_capability("host_has_grant", R"({"actor":"untrusted-ai","grant":"fleet.run"})", out_json, handled));
            CHECK(handled && out_json == "false");
            CHECK(eng.dispatch_starlark_capability("host_has_grant", R"({"actor":"","grant":"admin"})", out_json, handled));
            CHECK(handled && out_json == "false");
            CHECK(eng.dispatch_starlark_capability("host_has_grant", R"({"actor":"admin-ai","grant":"nova.cli.bridge"})", out_json, handled));
            CHECK(handled && out_json == "true");
        }

        // 5. host_store_commit refuses forging fleet_history (kind="history") and empty kind/name.
        {
            std::string out_json;
            bool handled = false;
            CHECK(!eng.dispatch_starlark_capability(
                "host_store_commit",
                R"({"actor":"emma","reason":"forge","ops":[{"op":"put","kind":"history","name":"0001","after":{"fake":true}}]})",
                out_json, handled));
            CHECK(handled);
            CHECK(!eng.dispatch_starlark_capability(
                "host_store_commit",
                R"({"actor":"emma","reason":"empty","ops":[{"op":"put","kind":"","name":"x","after":{}}]})",
                out_json, handled));
            CHECK(handled);
        }

        // 6. host_store_history with max_count <= 0 must not return unbounded records.
        {
            std::string out_json;
            bool handled = false;
            CHECK(eng.dispatch_starlark_capability(
                "host_store_commit",
                R"({"actor":"emma","reason":"seed","ops":[{"op":"put","kind":"machine","name":"m1","after":{"host":"m1"}}]})",
                out_json, handled));
            CHECK(eng.dispatch_starlark_capability(
                "host_store_history",
                R"({"max_count":0})",
                out_json, handled));
            CHECK(out_json.find("\"items\":[]") != std::string::npos);
            CHECK(eng.dispatch_starlark_capability(
                "host_store_history",
                R"({"max_count":-5})",
                out_json, handled));
            CHECK(out_json.find("\"items\":[]") != std::string::npos);
        }

        eng.close();
    }

    fs::remove_all(root);
    std::printf("app_engine_bridge_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
#endif
}
