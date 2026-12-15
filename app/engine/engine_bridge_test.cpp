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

        // 4. store.put / store.get refuse internal engine store kinds (including dotless, underscore, case/ws variants) and empty kind/key.
        for (const char* bad_kind : {
                 "bus.msg", "bus_state", "sync.dedup", "drivers.session", "vault.meta", "cursor.state",
                 "jobs_record", "jobs_ended", "jobs_owned", "driver_session", "driver_session_quarantined",
                 "sprint", "fleet_machine", "fleet_history", "__sync_cmd_dedup", "session_waits",
                 "BUS.msg", " bus.msg", "bus.msg ", "SPRINT", "account", "ai", "session", "config", "ledger.x"}) {
            const std::string put_r = eng.handle_rpc(
                "emma", std::string(R"({"op":"store.put","kind":")") + bad_kind + R"(","key":"k1","value":"forged"})");
            CHECK(put_r.find("\"ok\":false") != std::string::npos);
            const std::string get_r = eng.handle_rpc(
                "emma", std::string(R"({"op":"store.get","kind":")") + bad_kind + R"(","key":"k1"})");
            CHECK(get_r.find("\"ok\":false") != std::string::npos);
        }
        CHECK(eng.handle_rpc("emma", R"({"op":"store.put","kind":"kv","key":"","value":"x"})").find("\"ok\":false") != std::string::npos);
        CHECK(eng.handle_rpc("emma", R"({"op":"store.put","kind":"kv","key":"bad\nkey","value":"x"})").find("\"ok\":false") != std::string::npos);
        CHECK(eng.handle_rpc("emma", R"({"op":"store.get","kind":"kv","key":"bad\nkey"})").find("\"ok\":false") != std::string::npos);
        // Normal user kinds still work.
        CHECK(eng.handle_rpc("emma", R"({"op":"store.put","kind":"kv","key":"ok1","value":"v1"})").find("\"ok\":true") != std::string::npos);
        CHECK(eng.handle_rpc("emma", R"({"op":"store.put","kind":"state-dir-test","key":"ok2","value":"v2"})").find("\"ok\":true") != std::string::npos);

        // 5. Empty caller_ai cannot impersonate emma/rowan on bus.send, bus.status, cursor.set_working, starlark.call, or jsonrpc.
        CHECK(eng.handle_rpc("", R"({"op":"bus.send","to":"emma","subject":"s","body":"b"})").find("missing caller identity") != std::string::npos);
        CHECK(eng.handle_rpc("", R"({"op":"bus.status","message_id":""})").find("missing caller identity") != std::string::npos);
        CHECK(eng.handle_rpc("", R"({"op":"cursor.set_working","session_id":1,"open_turn":true,"agents":1})").find("missing caller identity") != std::string::npos);
        CHECK(eng.handle_rpc("", R"({"op":"starlark.call","module":"game/policy/ssh_github.star","fn":"classify_domain","args":["github.com/robotgamedevelopers/nexus"]})").find("missing caller identity") != std::string::npos);
        CHECK(eng.handle_rpc("", R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}})").find("missing caller identity") != std::string::npos);
        CHECK(eng.handle_rpc("", R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"game/policy/ssh_github.star","fn":"classify_domain","args":["github.com/robotgamedevelopers/nexus"]}}})").find("missing caller identity") != std::string::npos);

        // 6. cursor.set_working rejects negative session_id and negative/excessive agents.
        CHECK(eng.handle_rpc("emma", R"({"op":"cursor.set_working","session_id":-1,"open_turn":true,"agents":1})").find("\"ok\":false") != std::string::npos);
        CHECK(eng.handle_rpc("emma", R"({"op":"cursor.set_working","session_id":1,"open_turn":true,"agents":-5})").find("\"ok\":false") != std::string::npos);
        CHECK(eng.handle_rpc("emma", R"({"op":"cursor.set_working","session_id":1,"open_turn":true,"agents":999999})").find("\"ok\":false") != std::string::npos);

        // 7. nova.cli.bridge refuses symlinked tool binary in nova_bin_dir.
        const fs::path sym_target = root / "real_target.sh";
        {
            std::ofstream out(sym_target);
            out << "#!/bin/sh\necho symlink-ran\n";
        }
        ::chmod(sym_target.c_str(), 0755);
        const fs::path sym_tool = bin_dir / "nova-roadmap";
        fs::create_symlink(sym_target, sym_tool);
        const std::string sym_resp = eng.handle_rpc(
            "admin-ai", R"({"op":"nova.cli.bridge","tool":"nova-roadmap","args":[]})");
        CHECK(sym_resp.find("\"ok\":false") != std::string::npos);
        CHECK(sym_resp.find("symlink-ran") == std::string::npos);

        eng.close();
    }

    fs::remove_all(root);
    std::printf("app_engine_bridge_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
#endif
}
