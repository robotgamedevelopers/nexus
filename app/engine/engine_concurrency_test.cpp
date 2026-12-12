// Concurrency, bounds, and lifecycle regression tests for app/engine:
//   1. UnifiedWindowEngine::render_surface_rgba refuses zero/oversized/overflow dimensions and unopened engine.
//   2. UnifiedWindowEngine concurrent starlark_last_error/reload_starlark_if_changed + clean teardown.
//   3. UnifiedServerEngine concurrent starlark state queries + partial-open / idempotent close().
#include "app/engine/engine.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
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
        std::fprintf(stderr, "engine_concurrency_test.cpp:%d: FAILED: %s\n", line, expr);
    }
}

#define CHECK(c) check_impl((c), #c, __LINE__)

std::string make_temp_dir(const char* tag) {
    unsigned long long pid = 0;
#if !defined(_WIN32)
    pid = static_cast<unsigned long long>(::getpid());
#endif
    const fs::path p = fs::temp_directory_path() /
                       (std::string("nexus_engine_conc_") + tag + "_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p, ec);
    return p.string();
}

void test_window_surface_bounds_and_lifecycle() {
    nexus::app::engine::EngineConfig cfg;
    cfg.viewport_w = 64;
    cfg.viewport_h = 64;
    cfg.scale = 1.0f;

    // 1. Opened window engine must refuse zero, overflow-stride, and excessive dimensions.
    nexus::app::engine::UnifiedWindowEngine win(cfg);
    CHECK(win.open(nullptr).ok());

    std::vector<std::uint8_t> rgba;
    const auto s_zero = win.render_surface_rgba("m.star", "f", "", 1, 0, 0, rgba);
    CHECK(!s_zero.ok() && s_zero.code == nexus::core::platform::Code::invalid);

    const auto s_overflow_w = win.render_surface_rgba("m.star", "f", "", 2, 0x40000001u, 0, rgba);
    CHECK(!s_overflow_w.ok() && s_overflow_w.code == nexus::core::platform::Code::invalid);
    const auto s_huge = win.render_surface_rgba("m.star", "f", "", 3, 16384u, 16384u, rgba);
    CHECK(!s_huge.ok() && s_huge.code == nexus::core::platform::Code::invalid);

    // 2. Concurrent readers/reloaders of starlark_last_error + reload_starlark_if_changed under TSan.
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&win, &stop]() {
            while (!stop.load(std::memory_order_relaxed)) {
                (void)win.starlark_last_error();
                bool changed = false;
                (void)win.reload_starlark_if_changed(&changed);
            }
        });
    }
    for (int i = 0; i < 64; ++i) {
        (void)win.starlark_last_error();
    }
    stop.store(true, std::memory_order_relaxed);
    for (auto& th : threads) th.join();
}

void test_unopened_window_refuses_render() {
    nexus::app::engine::EngineConfig cfg;
    nexus::app::engine::UnifiedWindowEngine win(cfg);
    std::vector<std::uint8_t> rgba;
    const auto s = win.render_surface_rgba("m.star", "f", "", 1, 64, 64, rgba);
    CHECK(!s.ok());
}

void test_server_concurrent_queries_and_close_idempotency() {
    const std::string dir = make_temp_dir("srv");
    {
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = dir;
        nexus::app::engine::UnifiedServerEngine srv(cfg);
        CHECK(srv.open(false).ok());

        std::atomic<bool> stop{false};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&srv, &stop]() {
                while (!stop.load(std::memory_order_relaxed)) {
                    (void)srv.loaded_starlark_modules();
                    (void)srv.passed_starlark_tests();
                    (void)srv.starlark_last_error();
                    bool changed = false;
                    (void)srv.reload_starlark_if_changed(&changed);
                }
            });
        }
        for (int i = 0; i < 64; ++i) {
            (void)srv.starlark_last_error();
        }
        stop.store(true, std::memory_order_relaxed);
        for (auto& th : threads) th.join();

        // Double close() must be safe and idempotent.
        srv.close();
        srv.close();
    }
    // Partial/failed open() (empty state_dir) followed by close() must be safe.
    {
        nexus::app::engine::EngineConfig bad_cfg;
        nexus::app::engine::UnifiedServerEngine srv(bad_cfg);
        CHECK(!srv.open(false).ok());
        srv.close();
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

}  // namespace

int main() {
    test_window_surface_bounds_and_lifecycle();
    test_server_concurrent_queries_and_close_idempotency();
    if (g_failed == 0) {
        test_unopened_window_refuses_render();
    }
    std::printf("app_engine_concurrency_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
