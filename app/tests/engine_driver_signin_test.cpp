#include "app/engine/engine.h"

#include <cstdio>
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

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

}  // namespace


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
    using namespace nexus::app;
    const auto dir = std::filesystem::temp_directory_path() / ("nexus_engine_driver_signin_rpc_test" + unique_test_suffix());
    ScopedDirCleanup dir_guard{dir};
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // driver.sign_in_complete must fail closed until authenticated person caller identity exists (drivers.md C1).
    const std::string r1 = eng.handle_rpc("emma", R"({"op":"driver.sign_in_complete","session_id":"1"})");
    CHECK(r1.find("\"ok\":false") != std::string::npos);
    CHECK(r1.find("forbidden") != std::string::npos);

    const std::string r2 = eng.handle_rpc("rowan", R"({"op":"driver.sign_in_complete","account":"acct-1"})");
    CHECK(r2.find("\"ok\":false") != std::string::npos);
    CHECK(r2.find("forbidden") != std::string::npos);

    eng.close();
    std::filesystem::remove_all(dir, ec);
    std::printf("app_engine_driver_signin_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
