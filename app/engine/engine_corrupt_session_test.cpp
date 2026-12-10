#include "engine/engine.h"

#include <cstdio>
#include <filesystem>
#include <string>

int main() {
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "nexus_h20_corrupt_session_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = tmp.string();
    cfg.server_guid = "00000000-0000-4000-8000-000000000020";

    // Seed 1 healthy session ("s-good") and 1 corrupt session ("s-corrupt") in the A2 store.
    {
        nexus::app::engine::UnifiedServerEngine seed(cfg);
        if (const auto st = seed.open(false); !st.ok()) {
            std::fprintf(stderr, "seed open failed: %s\n", st.what.c_str());
            return 1;
        }
        nexus::app::drivers::SessionConfig sc;
        sc.session_id = "s-good";
        sc.ai_name = "emma";
        sc.harness = nexus::app::drivers::Harness::Mock;
        sc.memory_dir = tmp.string();
        if (const auto cs = seed.drivers().create_or_update_session(sc); !cs.is_ok()) {
            std::fprintf(stderr, "create_or_update_session failed: %s\n", cs.message().c_str());
            return 2;
        }
        const std::string bad = "{{{not json";
        const auto ps = seed.store().transact([&](nexus::app::store::Transaction& tx) {
            return tx.put(std::string(nexus::app::drivers::DriverSessionManager::kSessionKind), "s-corrupt",
                          nexus::app::store::Bytes(bad.begin(), bad.end()),
                          nexus::app::store::SchemaVersion{1, 0, 1});
        });
        if (!ps.is_ok()) {
            std::fprintf(stderr, "plant corrupt session failed: %s\n", ps.message().c_str());
            return 3;
        }
        seed.close();
    }

    // Reopen: UnifiedServerEngine::open() MUST succeed, keep s-good operational, and surface s-corrupt!
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    if (const auto st = eng.open(false); !st.ok()) {
        std::fprintf(stderr, "H20 FAIL: engine open bricked by corrupt session: %s\n", st.what.c_str());
        return 4;
    }
    if (eng.drivers().session("s-good") == nullptr) {
        std::fprintf(stderr, "H20 FAIL: healthy session s-good not recovered\n");
        return 5;
    }
    if (eng.drivers().session("s-corrupt") != nullptr) {
        std::fprintf(stderr, "H20 FAIL: corrupt session s-corrupt should not be active\n");
        return 6;
    }
    const std::string status = eng.handle_rpc("emma", "{\"op\":\"engine.status\"}");
    if (status.find("\"corrupt_sessions_count\":1") == std::string::npos ||
        status.find("\"s-corrupt\"") == std::string::npos) {
        std::fprintf(stderr, "H20 FAIL: engine.status missing corrupt_sessions diagnostics: %s\n", status.c_str());
        return 7;
    }
    eng.close();
    fs::remove_all(tmp, ec);
    std::printf("PASS app_engine_corrupt_session_test\n");
    return 0;
}
