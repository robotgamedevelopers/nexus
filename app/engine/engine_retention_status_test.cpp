#include "engine/engine.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <atomic>
#include <chrono>
#include <cstdint>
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


int main() {
    namespace fs = std::filesystem;
    const ScopedUniqueTempDir tmp_guard("nexus_h4_retention_status_test");
    const fs::path tmp = tmp_guard.path;
    std::error_code ec;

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

    // Overflow the 4096-entry CapabilityHost audit ring with 5000 dispatches of a capability the engine
    // answers itself (the plain store_get is refused here: the engine does not back it).
    std::string out;
    for (int i = 0; i < 5000; ++i) {
        if (!eng.starlark_caps().dispatch("host_clock_now", "{}", out)) {
            std::fprintf(stderr, "host_clock_now dispatch failed at %d: %s\n", i, out.c_str());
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

    // Corrupt only the keyed bus payload while leaving the A2 store itself valid.
    const auto meta = eng.store().get("bus.meta", "state");
    if (!meta || !eng.store().transact([](nexus::app::store::Transaction& tx) {
            return tx.put("bus.meta", "state", {'b', 'a', 'd'});
        }).is_ok()) {
        std::fprintf(stderr, "could not write invalid bus metadata fixture\n");
        return 6;
    }
    eng.close();

    const auto failed = eng.open(true);
    if (failed.ok() || eng.is_open() ||
        failed.what.find("present but unreadable") == std::string::npos) {
        std::fprintf(stderr, "expected unreadable bus store refusal from a closed engine, got: %s\n",
                     failed.what.c_str());
        return 7;
    }

    // Repair through a new A2 handle to prove that failed open released the writer lock.
    {
        auto repair_fs = nexus::app::store::make_os_fs();
        std::unique_ptr<nexus::app::store::Store> repair;
        const auto opened = nexus::app::store::Store::open(*repair_fs, (tmp / "store").string(), {}, repair);
        if (!opened.is_ok() || !repair->transact([&](nexus::app::store::Transaction& tx) {
                return tx.put("bus.meta", "state", meta->value);
            }).is_ok()) {
            std::fprintf(stderr, "could not repair bus fixture after failed open\n");
            return 8;
        }
    }
    if (const auto retried = eng.open(true); !retried.ok() || !eng.is_open()) {
        std::fprintf(stderr, "could not retry engine open after repair: %s\n", retried.what.c_str());
        return 9;
    }
    eng.close();
    fs::remove_all(tmp, ec);
    std::printf("[PASS] app_engine_retention_status_test (%s, %s)\n",
                expected_dropped.c_str(), expected_first.c_str());
    return 0;
}
