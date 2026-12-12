// Red-first / regression test for PR #1248: live game/fleet/records.star:api_write
// calls host_fault_mode() outside test_*; UnifiedServerEngine must handle host_fault_mode
// cleanly (returning configured fault_mode, "" in production) while no-host StarlarkHost
// continues to fail closed.
#include "app/engine/engine.h"

#include <cstdio>
#include <filesystem>
#include <string>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {
// rowan is the admin: the write below is authorised for the caller handle_rpc is given (audit r2, identity).
class AdminCaps final : public nexus::app::jobs::CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        return principal == "rowan" && capability == "admin";
    }
};
}  // namespace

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

#if !defined(_WIN32)
    const fs::path root = fs::temp_directory_path() / ("nexus-eng-fm-" + std::to_string(::getpid()));
#else
    const fs::path root = fs::temp_directory_path() / "nexus-eng-fm-win";
#endif
    fs::remove_all(root);
    fs::create_directories(root);

    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = (root / "state").string();
    cfg.repo_root = NEXUS_TEST_REPO_ROOT;
    AdminCaps caps;
    cfg.bridge_caps = &caps;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    check(eng.open().ok(), "eng.open().ok()", __LINE__);

    const std::string resp = eng.handle_rpc(
        "rowan",
        "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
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
