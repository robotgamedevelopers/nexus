#include "engine/engine.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <atomic>
#include <chrono>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
#include <string>


namespace {
std::string unique_test_suffix() {
#if defined(_WIN32)
    const auto pid = static_cast<unsigned long>(::_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    static std::atomic<unsigned long long> seq{0};
    const auto tick = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return "-" + std::to_string(pid) + "-" + std::to_string(tick) + "-" +
           std::to_string(seq.fetch_add(1, std::memory_order_relaxed));
}
struct ScopedDirCleanup {
    std::filesystem::path dir;
    ~ScopedDirCleanup() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};
}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / ("nexus_h4_retention_status_test" + unique_test_suffix());
    ScopedDirCleanup tmp_guard{tmp};
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = tmp.string();
    cfg.server_guid = "00000000-0000-4000-8000-000000000001";
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    if (const auto st = eng.open(false); !st.ok()) {
        std::fprintf(stderr, "open failed: %s\n", st.what.c_str());
        return 1;
    }

    // Initially zero drops.
    const std::string before = eng.handle_rpc("emma", "{\"op\":\"engine.status\"}");
    if (before.find("\"dropped_audits\":0") == std::string::npos) {
        std::fprintf(stderr, "expected dropped_audits:0 before overflow, got: %s\n", before.c_str());
        return 2;
    }

    // Overflow the 4096-entry CapabilityHost audit ring with 5000 dispatches.
    std::string out;
    for (int i = 0; i < 5000; ++i) {
        if (!eng.starlark_caps().dispatch("store_get", "{\"key\":\"k\"}", out)) {
            std::fprintf(stderr, "store_get dispatch failed at %d: %s\n", i, out.c_str());
            return 3;
        }
    }

    const std::string expected_dropped =
        "\"dropped_audits\":" + std::to_string(5000u - nexus::starlark::CapabilityHost::kMaxAuditEntries);
    const std::string expected_first =
        "\"audit_first_retained_seq\":" + std::to_string(5000u - nexus::starlark::CapabilityHost::kMaxAuditEntries + 1u);

    const std::string after_engine = eng.handle_rpc("emma", "{\"op\":\"engine.status\"}");
    if (after_engine.find(expected_dropped) == std::string::npos ||
        after_engine.find(expected_first) == std::string::npos) {
        std::fprintf(stderr, "engine.status missing drop/gap fields: %s\n", after_engine.c_str());
        return 4;
    }

    const std::string after_bus = eng.handle_rpc("emma", "{\"op\":\"bus.status\"}");
    if (after_bus.find(expected_dropped) == std::string::npos ||
        after_bus.find(expected_first) == std::string::npos) {
        std::fprintf(stderr, "bus.status missing drop/gap fields: %s\n", after_bus.c_str());
        return 5;
    }

    eng.close();
    fs::remove_all(tmp, ec);
    std::printf("[PASS] app_engine_retention_status_test (%s, %s)\n",
                expected_dropped.c_str(), expected_first.c_str());
    return 0;
}
