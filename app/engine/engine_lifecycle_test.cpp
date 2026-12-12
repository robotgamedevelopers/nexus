#include "app/engine/engine.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::engine;
using namespace nexus::app;

namespace {

int g_checks = 0;
int g_fails = 0;

void check_impl(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_fails;
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

class StubTransport final : public sync::ChannelTransport {
public:
    explicit StubTransport(std::uint64_t cid) : cid_(cid) {}
    sync::Status send(const std::string&, const void*, std::size_t) override { return sync::Status::ok(); }
    sync::Status receive(const std::string&, void*, std::size_t, std::size_t& out_got) override {
        out_got = 0;
        return sync::Status::ok();
    }
    std::uint64_t connection_id() const override { return cid_; }

private:
    std::uint64_t cid_;
};

}  // namespace

int main() {
    const std::string tag =
#if !defined(_WIN32)
        std::to_string(::getpid());
#else
        "win";
#endif
    const fs::path root = fs::temp_directory_path() / ("nexus_engine_lifecycle_test_" + tag);
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // 1. Pre-open safety: handle_rpc & start_sync_channel refuse cleanly without null dereference
    {
        EngineConfig cfg;
        cfg.state_dir = (root / "srv1").string();
        UnifiedServerEngine eng(cfg);
        CHECK(!eng.is_open());

        const std::string pre_rpc = eng.handle_rpc("emma", R"({"op":"store.get","kind":"kv","key":"k"})");
        CHECK(pre_rpc.find("\"ok\":false") != std::string::npos);
        CHECK(pre_rpc.find("not open") != std::string::npos);

        StubTransport tr(7);
        CHECK(!eng.start_sync_channel(tr).ok());
        CHECK(eng.server_sync() == nullptr);

        // Open, attach stack-local transport, detach, destroy transport, pump & close (no UAF!)
        CHECK(eng.open().ok());
        CHECK(eng.is_open());
        {
            StubTransport scoped_tr(42);
            CHECK(eng.start_sync_channel(scoped_tr).ok());
            CHECK(eng.server_sync() != nullptr);
            eng.stop_sync_channel();
            CHECK(eng.server_sync() == nullptr);
        }
        // scoped_tr is now destroyed; pump_sync() and close() must never touch it
        eng.pump_sync();
        eng.close();
        CHECK(!eng.is_open());

        // Post-close safety: handle_rpc & start_sync_channel refuse cleanly, double close is idempotent
        const std::string post_rpc = eng.handle_rpc("emma", R"({"op":"bus.send","to":"rowan","body":"hi"})");
        CHECK(post_rpc.find("\"ok\":false") != std::string::npos);
        CHECK(!eng.start_sync_channel(tr).ok());
        eng.close();  // idempotent second close

        // Re-open after close succeeds cleanly
        CHECK(eng.open().ok());
        CHECK(eng.is_open());

        // JSON escaping on unusable seat with quotes in caller_ai
        const std::string tricky_seat = "bad\"seat\\name";
        eng.vault().mark_seat_unusable(tricky_seat, "corrupt key");
        const std::string r_unusable = eng.handle_rpc(tricky_seat, R"({"op":"store.get","kind":"kv","key":"x"})");
        CHECK(r_unusable.find("\"ok\":false") != std::string::npos);
        CHECK(r_unusable.find("bad\\\"seat\\\\name") != std::string::npos);

        // Concurrent Starlark state getters while reloading (TSan check)
        std::atomic<bool> stop{false};
        std::thread reader([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                (void)eng.loaded_starlark_modules();
                (void)eng.passed_starlark_tests();
                (void)eng.starlark_last_error();
            }
        });
        for (int i = 0; i < 20; ++i) {
            bool changed = false;
            (void)eng.reload_starlark_if_changed(&changed);
        }
        stop.store(true, std::memory_order_relaxed);
        reader.join();

        eng.close();
    }

    // 2. run_ssp_server_loop detaches stack-local SspSyncBridge before returning (no stack-UAF on engine.close!)
    {
        EngineConfig cfg;
        cfg.state_dir = (root / "srv_ssp").string();
        UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        std::vector<std::uint8_t> key;
        bool created = false;
        CHECK(load_or_create_link_key(cfg.state_dir + "/link.key", key, &created).ok());
        CHECK(created);

        // Short 60ms timeout exits run_ssp_server_loop cleanly and must leave server_sync() == nullptr
        const int rc = run_ssp_server_loop(
            eng, "127.0.0.1", 0, key, cfg.state_dir + "/ready.txt", 60, cfg.state_dir, created, false);
        CHECK(rc == 0);
        CHECK(eng.server_sync() == nullptr);
        eng.pump_sync();
        eng.close();
    }

    // 3. UnifiedWindowEngine pre-open & invalid scale safety (0, NaN, +inf)
    {
        EngineConfig wcfg;
        wcfg.state_dir = (root / "win1").string();
        wcfg.scale = 0.0f;  // must not divide by zero
        UnifiedWindowEngine win(wcfg);

        std::vector<std::uint8_t> rgba;
        CHECK(!win.render_surface_rgba("game/views/x.star", "surface", "{}", 1, 320, 200, rgba).ok());
        CHECK(win.open().ok());

        EngineConfig wcfg_inf;
        wcfg_inf.state_dir = (root / "win_inf").string();
        wcfg_inf.viewport_w = 1280;
        wcfg_inf.viewport_h = 800;
        wcfg_inf.scale = std::numeric_limits<float>::infinity();
        UnifiedWindowEngine win_inf(wcfg_inf);
        const auto rm = win_inf.shell().responsive_metrics();
        CHECK(rm.viewport_w == 1280.0f && rm.viewport_h == 800.0f);
    }

    // 4. UnifiedServerEngine partial-open failure rolls back cleanly via close()
    {
        const fs::path srv_partial = root / "srv_partial";
        fs::create_directories(srv_partial, ec);
        {
            std::ofstream blocker(srv_partial / "vault");
            blocker << "not-a-directory";
        }
        EngineConfig pcfg;
        pcfg.state_dir = srv_partial.string();
        UnifiedServerEngine peng(pcfg);
        CHECK(!peng.open().ok());
        CHECK(!peng.is_open());
        peng.close();  // idempotent after rollback
        CHECK(!peng.is_open());
    }

    fs::remove_all(root, ec);
    std::printf("app_engine_lifecycle_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
