// Functional & unit regression test for drivers.md C5 (production PlatformWallEnforcer + nexus-wall-exec):
//  1. A walled job via UnifiedServerEngine::jobs() runs, reads inside its allowed workspace,
//     and CANNOT read a canary file outside its wall plan (both Linux Landlock+seccomp and macOS Seatbelt).
//  2. A non-admin AI driver launched via UnifiedServerEngine::drivers() is wrapped with the OS wall
//     (/usr/bin/sandbox-exec on macOS, nexus-wall-exec on Linux) and refuses invalid wall plans.
#include "app/engine/engine.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace jobs = nexus::app::jobs;
namespace drv = nexus::app::drivers;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void write_file(const fs::path& p, const std::string& data) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs << data;
}

void test_walled_job_and_driver_enforcement() {
    const fs::path root = fs::temp_directory_path() / "nexus_engine_wall_c5_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path state_dir = root / "state";
    const fs::path allowed_dir = root / "allowed";
    const fs::path outside_dir = root / "outside";
    fs::create_directories(state_dir, ec);
    fs::create_directories(allowed_dir, ec);
    fs::create_directories(outside_dir, ec);

    const fs::path inside_file = allowed_dir / "in.txt";
    const fs::path outside_canary = outside_dir / "canary.txt";
    write_file(inside_file, "INSIDE_ALLOWED_OK\n");
    write_file(outside_canary, "OUTSIDE_CANARY_SECRET_998877\n");

    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    engine::UnifiedServerEngine eng(cfg);
    auto open_st = eng.open();
    CHECK(open_st.ok());
    if (!open_st.ok()) {
        std::fprintf(stderr, "open failed: %s\n", open_st.what.c_str());
        return;
    }

    // 1. Walled job via eng.jobs(): can read inside allowed_dir, CANNOT read outside_canary!
    {
        jobs::JobSpec spec;
        spec.principal = "emma";
        spec.name = "wall-c5-probe";
        spec.session_id = "s-wall";
        spec.directory = allowed_dir.string();
        spec.wall.admin_unwalled = false;
        spec.wall.profile_id = "emma";
        spec.wall.rw_paths = {allowed_dir.string()};
        spec.argv = {
            "/bin/sh",
            "-c",
            "cat \"$1\"; cat \"$2\" 2>/dev/null || echo BLOCKED_OUTSIDE",
            "sh",
            inside_file.string(),
            outside_canary.string(),
        };
        jobs::JobRecord rec;
        const auto st = eng.jobs().submit(spec, rec);
        CHECK(st.ok());
        if (!st.ok()) {
            std::fprintf(stderr, "job submit failed: %s\n", st.what.c_str());
        } else {
            for (int i = 0; i < 400; ++i) {
                (void)eng.jobs().poll(rec.id, rec);
                if (rec.state != jobs::JobState::running) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(rec.state == jobs::JobState::exited);
            const std::string out = eng.jobs().tail_log(rec.id);
            CHECK(out.find("INSIDE_ALLOWED_OK") != std::string::npos);
            CHECK(out.find("BLOCKED_OUTSIDE") != std::string::npos);
            CHECK(out.find("OUTSIDE_CANARY_SECRET_998877") == std::string::npos);
        }
    }

    // 2. Non-admin AI driver launched via eng.drivers() MUST be wrapped with the OS wall!
    {
        drv::SessionConfig scfg;
        scfg.session_id = "drv-wall-1";
        scfg.ai_name = "emma";
        scfg.harness = drv::Harness::Antigravity;
        scfg.binary = "/bin/sh";
        scfg.account_home = allowed_dir.string();
        scfg.project_dir = allowed_dir.string();
        scfg.include_project_tools = false;
        scfg.admin = false;
        CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
        const auto st = eng.drivers().start_driver("drv-wall-1");
        CHECK(st.is_ok());
        const auto spawned = eng.driver_proc_host().spawned_specs();
        CHECK(!spawned.empty());
        if (!spawned.empty()) {
            const auto& argv = spawned.back().argv;
            CHECK(!argv.empty());
#if defined(__APPLE__)
            CHECK(argv[0] == "/usr/bin/sandbox-exec");
#elif defined(__linux__)
            CHECK(argv[0].find("nexus-wall-exec") != std::string::npos);
#endif
        }
    }

    // 3. Non-admin driver with invalid wall deny path MUST be refused before spawn!
    {
        drv::SessionConfig bad_cfg;
        bad_cfg.session_id = "drv-wall-bad";
        bad_cfg.ai_name = "emma";
        bad_cfg.harness = drv::Harness::Antigravity;
        bad_cfg.binary = "/bin/sh";
        bad_cfg.account_home = allowed_dir.string();
        bad_cfg.project_dir = allowed_dir.string();
        bad_cfg.include_project_tools = false;
        bad_cfg.admin = false;
        bad_cfg.keep_out = {"relative/not-absolute"};
        CHECK(eng.drivers().create_or_update_session(bad_cfg).is_ok());
        const auto st = eng.drivers().start_driver("drv-wall-bad");
        CHECK(!st.is_ok());
    }

    eng.close();
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    test_walled_job_and_driver_enforcement();
    std::printf("app_engine_wall_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
