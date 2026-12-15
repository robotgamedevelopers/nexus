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

int main() {
    using namespace nexus::app;
    const ScopedUniqueTempDir dir_guard("nexus_engine_driver_signin_rpc_test");
    const auto dir = dir_guard.path;
    std::error_code ec;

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
