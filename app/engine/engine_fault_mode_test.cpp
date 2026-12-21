// Red-first / regression test for PR #1248: live scripts/fleet/records.star:api_write
// calls host_fault_mode() outside test_*; UnifiedServerEngine must handle host_fault_mode
// cleanly (returning configured fault_mode, "" in production) while no-host StarlarkHost
// continues to fail closed.
#include "app/engine/engine.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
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


#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;

int main() {
    int checks = 0;
    int failed = 0;
    auto check = [&](bool cond, const char* expr, int line) {
        ++checks;
        if (!cond) {
            ++failed;
            std::fprintf(stderr, "engine_fault_mode_test.cpp:%d: FAILED: %s\n", line, expr);
        }
    };

    const ScopedUniqueTempDir root_guard("nexus-eng-fm");
    const fs::path root = root_guard.path;

    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = (root / "state").string();
    cfg.repo_root = NEXUS_TEST_REPO_ROOT;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    check(eng.open().ok(), "eng.open().ok()", __LINE__);
    check(eng.grant_capability("rowan", "registry.machine.add").ok(),
          "grant registry.machine.add", __LINE__);

    const std::string resp = eng.handle_rpc(
        "rowan",
        "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
        "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"vision\","
        "\"actor\":\"rowan\",\"reason\":\"c4-live-test\","
        "\"fields\":{\"user\":\"glenn\",\"os\":\"linux\",\"arch\":\"x86_64\",\"cores\":64,\"roles\":[\"bench\"]}}]}");

    if (resp.find("\"ok\":true") == std::string::npos) {
        std::fprintf(stderr, "api_write response: %s\n", resp.c_str());
    }
    check(resp.find("\"ok\":true") != std::string::npos, "api_write returns ok:true", __LINE__);
    check(resp.find("unhandled host capability") == std::string::npos, "no unhandled host capability error", __LINE__);

    eng.close();
    fs::remove_all(root);
    std::printf("app_engine_fault_mode_test: %d checks, %d failed\n", checks, failed);
    return failed == 0 ? 0 : 1;
}
