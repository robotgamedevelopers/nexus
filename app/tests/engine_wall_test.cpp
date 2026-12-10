// Functional regression test (real processes, the real wall, real sleeps) for drivers.md C5 (production PlatformWallEnforcer + nexus-wall-exec):
// Covers all 7 security invariants:
//  1. Helper trust (nexus-wall-exec owned by root/euid, non-writable, safe ancestor dirs)
//  2. Plan passed via --plan-fd (never --plan on argv)
//  3. No account_home write root; .ssh / .config/nova-bus / .config/nova-secrets refused
//  4. Vault & server state floor (state_dir/vault, store, audit, link, bus) refused
//  5. Inherited fds > 2 closed before execve in nexus-wall-exec
//  6. Jobs allow_network=true gated on explicit jobs.network capability
//  7. Production UnifiedServerEngine defaults to real make_os_process_host() (MockProcessHost opt-in)
#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace jobs = nexus::app::jobs;
namespace drv = nexus::app::drivers;
namespace core = nexus::core;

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

class TestCaps final : public jobs::CapabilityChecker {
public:
    std::set<std::pair<std::string, std::string>> grants;
    bool granted(const std::string& principal, const std::string& capability) const override {
        return grants.count({principal, capability}) > 0;
    }
};

void test_walled_job_and_driver_enforcement() {
#if !defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#else
    const unsigned long pid = 0;
#endif
    const fs::path root = fs::temp_directory_path() / ("nexus_engine_wall_c5_test_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path state_dir = root / "state";
    const fs::path home_dir = root / "home";
    const fs::path allowed_dir = home_dir / "project";
    const fs::path outside_dir = root / "outside";
    fs::create_directories(state_dir, ec);
    fs::create_directories(allowed_dir, ec);
    fs::create_directories(outside_dir, ec);
#if !defined(_WIN32)
    ::chmod(root.c_str(), 0700);
#endif

    const fs::path inside_file = allowed_dir / "in.txt";
    const fs::path outside_canary = outside_dir / "canary.txt";
    write_file(inside_file, "INSIDE_ALLOWED_OK\n");
    write_file(outside_canary, "OUTSIDE_CANARY_SECRET_998877\n");

    TestCaps caps;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.jobs_caps = &caps;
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
#if defined(__linux__)
        if (st.ok()) {
            // Linux lends a fourth channel, the wall plan memfd; the engine's copy is closed at lend, and only
            // stdout and stderr are outputs (PR #1270 review, findings 1 and 2).
            const auto lent = eng.jobs().lent_handles(rec.id);
            CHECK(lent.size() == 4 && !lent[3]->valid());
            CHECK(eng.jobs().output_handles(rec.id).size() == 2);
        }
#endif
        if (st.ok()) {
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

    // 1b. edges::run_walled_command (GitEngine's and PlaysRunner's runner) under the real wall: it drains only
    //     stdout and stderr, so nexus-wall-exec reads its whole plan (an eaten plan exits 126 "missing wall plan"),
    //     and the plan's text never reaches the job log.
    {
        jobs::ManualClock clock(1700000000);
        jobs::WallSpec ws;
        ws.admin_unwalled = false;
        ws.profile_id = "emma";
        ws.rw_paths = {allowed_dir.string()};
        nexus::app::edges::CommandResult cr;
        const auto st = nexus::app::edges::run_walled_command(
            eng.jobs(), clock, "emma", "wall-edge-probe", "s-wall",
            {"/bin/sh", "-c", "cat \"$1\"; cat \"$2\" 2>/dev/null || echo BLOCKED_OUTSIDE", "sh",
             inside_file.string(), outside_canary.string()},
            allowed_dir.string(), ws, {}, 30, nullptr, cr);
        if (!st.ok()) std::fprintf(stderr, "run_walled_command refused: %s\n", st.what.c_str());
        CHECK(st.ok());
        CHECK(!cr.timed_out);
        CHECK(cr.exit_code == 0);
        CHECK(cr.output.find("INSIDE_ALLOWED_OK") != std::string::npos);
        CHECK(cr.output.find("BLOCKED_OUTSIDE") != std::string::npos);
        CHECK(cr.output.find("OUTSIDE_CANARY_SECRET_998877") == std::string::npos);
        CHECK(cr.output.find("NXWALL1") == std::string::npos);
        if (cr.exit_code != 0) std::fprintf(stderr, "run_walled_command output: %s\n", cr.output.c_str());
    }

    // 2. [Item 6] allow_network=true MUST be refused without jobs.network, and allowed with jobs.network!
    {
        jobs::JobSpec net_spec;
        net_spec.principal = "emma";
        net_spec.name = "wall-net-denied";
        net_spec.session_id = "s-wall";
        net_spec.directory = allowed_dir.string();
        net_spec.wall.admin_unwalled = false;
        net_spec.wall.profile_id = "emma";
        net_spec.wall.rw_paths = {allowed_dir.string()};
        net_spec.wall.allow_network = true;
        net_spec.argv = {"/bin/sh", "-c", "echo NET_ALLOWED_OK"};
        jobs::JobRecord rec;
        const auto st_denied = eng.jobs().submit(net_spec, rec);
        CHECK(!st_denied.ok());
        CHECK(st_denied.what.find("jobs.network") != std::string::npos);

        caps.grants.insert({"emma", "jobs.network"});
        net_spec.name = "wall-net-allowed";
        const auto st_ok = eng.jobs().submit(net_spec, rec);
        CHECK(st_ok.ok());
        if (st_ok.ok()) {
            for (int i = 0; i < 400; ++i) {
                (void)eng.jobs().poll(rec.id, rec);
                if (rec.state != jobs::JobState::running) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(rec.state == jobs::JobState::exited);
            CHECK(eng.jobs().tail_log(rec.id).find("NET_ALLOWED_OK") != std::string::npos);
        }
        caps.grants.clear();
    }

    // 3. [Item 4] Vault and server state dirs MUST be refused for rw_paths & ro_paths!
    {
        const fs::path vault_sub = state_dir / "vault" / "keys";
        fs::create_directories(vault_sub, ec);
        jobs::JobSpec vs;
        vs.principal = "emma";
        vs.name = "wall-vault-rw";
        vs.session_id = "s-wall";
        vs.directory = allowed_dir.string();
        vs.wall.profile_id = "emma";
        vs.wall.rw_paths = {vault_sub.string()};
        vs.argv = {"/bin/sh", "-c", "echo BAD"};
        jobs::JobRecord rec;
        CHECK(!eng.jobs().submit(vs, rec).ok());

        vs.name = "wall-vault-ro";
        vs.wall.rw_paths = {allowed_dir.string()};
        vs.wall.ro_paths = {(state_dir / "vault").string()};
        CHECK(!eng.jobs().submit(vs, rec).ok());

        vs.name = "wall-store-rw";
        vs.wall.ro_paths.clear();
        vs.wall.rw_paths = {(state_dir / "store").string()};
        CHECK(!eng.jobs().submit(vs, rec).ok());
    }

    // 4. [Item 3] Sensitive credential dirs (.ssh, .config/nova-bus, .config/nova-secrets) refused!
    {
        fs::create_directories(home_dir / ".ssh", ec);
        fs::create_directories(home_dir / ".config" / "nova-bus", ec);
        fs::create_directories(home_dir / ".config" / "nova-secrets", ec);
        for (const fs::path& bad_p : {home_dir / ".ssh", home_dir / ".config" / "nova-bus",
                                      home_dir / ".config" / "nova-secrets"}) {
            jobs::JobSpec js;
            js.principal = "emma";
            js.name = "wall-cred-dir";
            js.session_id = "s-wall";
            js.directory = allowed_dir.string();
            js.wall.profile_id = "emma";
            js.wall.rw_paths = {bad_p.string()};
            js.argv = {"/bin/sh", "-c", "echo BAD"};
            jobs::JobRecord rec;
            CHECK(!eng.jobs().submit(js, rec).ok());
        }
    }

    // 5. [Items 3 & 7] Production UnifiedServerEngine::open() uses real make_os_process_host():
    //    spawn a real walled driver probe, wait for clean exit (not 126!), and verify it read
    //    inside_file and was BLOCKED from reading outside_canary!
    {
        const fs::path probe_sh = allowed_dir / "driver_probe.sh";
        const fs::path probe_out = allowed_dir / "driver_probe_out.txt";
        write_file(probe_sh,
                   "#!/bin/sh\n"
                   "cat \"" + inside_file.string() + "\" > \"" + probe_out.string() + "\"\n"
                   "cat \"" + outside_canary.string() + "\" >> \"" + probe_out.string() +
                       "\" 2>/dev/null || echo BLOCKED_OUTSIDE >> \"" + probe_out.string() + "\"\n"
                   "exit 0\n");
#if !defined(_WIN32)
        ::chmod(probe_sh.c_str(), 0755);
#endif
        drv::SessionConfig scfg;
        scfg.session_id = "drv-real-wall";
        scfg.ai_name = "emma";
        scfg.harness = drv::Harness::Antigravity;
        scfg.binary = probe_sh.string();
        scfg.account_home = home_dir.string();
        scfg.project_dir = allowed_dir.string();
        scfg.include_project_tools = false;
        scfg.admin = false;
        CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
        const auto st = eng.drivers().start_driver("drv-real-wall");
        CHECK(st.is_ok());
        if (st.is_ok()) {
            for (int i = 0; i < 200; ++i) {
                (void)eng.drivers().poll_session("drv-real-wall", 20, static_cast<std::uint64_t>(1000 + i));
                const auto* snap = eng.drivers().session("drv-real-wall");
                if (snap && !snap->driver_alive) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            const auto* snap = eng.drivers().session("drv-real-wall");
            CHECK(snap != nullptr && !snap->driver_alive);
            CHECK(snap != nullptr && snap->last_exit_status.has_value() && *snap->last_exit_status == 0);
            std::ifstream ifs(probe_out);
            const std::string out((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            CHECK(out.find("INSIDE_ALLOWED_OK") != std::string::npos);
            CHECK(out.find("BLOCKED_OUTSIDE") != std::string::npos);
            CHECK(out.find("OUTSIDE_CANARY_SECRET_998877") == std::string::npos);
        }
    }

    // 6. [Items 2, 3, 4] MockProcessHost override checks exact wrapped argv (--plan-fd, no --plan)
    //    and driver refusals (account_home write root, invalid keep_out, vault project_dir)!
    {
        const fs::path state2 = root / "state2";
        fs::create_directories(state2, ec);
        drv::MockProcessHost mock_host;
        engine::EngineConfig mcfg;
        mcfg.state_dir = state2.string();
        mcfg.driver_process_host_override = &mock_host;
        engine::UnifiedServerEngine meng(mcfg);
        CHECK(meng.open().ok());

        drv::SessionConfig scfg;
        scfg.session_id = "drv-wall-1";
        scfg.ai_name = "emma";
        scfg.harness = drv::Harness::Antigravity;
        scfg.binary = "/bin/sh";
        scfg.account_home = home_dir.string();
        scfg.project_dir = allowed_dir.string();
        scfg.include_project_tools = false;
        scfg.admin = false;
        CHECK(meng.drivers().create_or_update_session(scfg).is_ok());
        CHECK(meng.drivers().start_driver("drv-wall-1").is_ok());
        const auto spawned = mock_host.spawned_specs();
        CHECK(!spawned.empty());
        if (!spawned.empty()) {
            const auto& argv = spawned.back().argv;
            CHECK(!argv.empty());
#if defined(__APPLE__)
            CHECK(argv[0] == "/usr/bin/sandbox-exec");
#elif defined(__linux__)
            CHECK(argv[0].find("nexus-wall-exec") != std::string::npos);
            bool has_plan_flag = false;
            bool has_plan_fd = false;
            for (const auto& a : argv) {
                if (a == "--plan") has_plan_flag = true;
                if (a == "--plan-fd") has_plan_fd = true;
            }
            CHECK(!has_plan_flag);
            CHECK(has_plan_fd);
#endif
        }

        // Refusal: project_dir == account_home (Item 3: never grant account_home root as write root!)
        drv::SessionConfig home_write_cfg = scfg;
        home_write_cfg.session_id = "drv-home-write";
        home_write_cfg.project_dir = home_dir.string();
        CHECK(meng.drivers().create_or_update_session(home_write_cfg).is_ok());
        CHECK(!meng.drivers().start_driver("drv-home-write").is_ok());

        // Refusal: project_dir under state_dir/vault (Item 4)
        drv::SessionConfig vault_cfg = scfg;
        vault_cfg.session_id = "drv-vault-write";
        vault_cfg.project_dir = (state2 / "vault").string();
        CHECK(meng.drivers().create_or_update_session(vault_cfg).is_ok());
        CHECK(!meng.drivers().start_driver("drv-vault-write").is_ok());

        // [Item 1 RED-FIRST] Refusal: seat_name / ai_name traversal escape ("../../tmp/escape" or "foo/bar")!
        for (const char* bad_seat : {"../../tmp/escape", "foo/bar", "..", "."}) {
            drv::SessionConfig esc_cfg = scfg;
            esc_cfg.session_id = std::string("drv-esc-") + bad_seat;
            esc_cfg.ai_name = bad_seat;
            esc_cfg.project_dir.clear();
            CHECK(meng.drivers().create_or_update_session(esc_cfg).is_ok());
            CHECK(!meng.drivers().start_driver(esc_cfg.session_id).is_ok());
        }

        // Refusal: invalid relative keep_out
        drv::SessionConfig bad_cfg = scfg;
        bad_cfg.session_id = "drv-wall-bad";
        bad_cfg.keep_out = {"relative/not-absolute"};
        CHECK(meng.drivers().create_or_update_session(bad_cfg).is_ok());
        CHECK(!meng.drivers().start_driver("drv-wall-bad").is_ok());

        meng.close();
    }

#if defined(__linux__)
    // 7. [Item 1] Group-writable helper binary (0775) and non-sticky 0777 parent dir MUST be refused!
    {
        const fs::path bad_bin_dir = root / "bad_bin_dir";
        fs::create_directories(bad_bin_dir, ec);
        ::chmod(bad_bin_dir.c_str(), 0700);
        const fs::path gw_bin = bad_bin_dir / "nexus-wall-exec";
        write_file(gw_bin, "#!/bin/sh\nexit 0\n");
        ::chmod(gw_bin.c_str(), 0775);

        engine::PlatformWallEnforcer gw_enf(state_dir.string(), gw_bin.string());
        jobs::WallSpec ws;
        ws.profile_id = "emma";
        ws.rw_paths = {allowed_dir.string()};
        core::held::SpawnRequest req;
        req.directory = allowed_dir.string();
        req.argv = {"/bin/sh", "-c", "echo BAD"};
        CHECK(!gw_enf.wrap(ws, req).ok());

        const fs::path ww_dir = root / "world_writable_parent";
        fs::create_directories(ww_dir, ec);
        ::chmod(ww_dir.c_str(), 0777);
        const fs::path ok_bin_in_ww = ww_dir / "nexus-wall-exec";
        write_file(ok_bin_in_ww, "#!/bin/sh\nexit 0\n");
        ::chmod(ok_bin_in_ww.c_str(), 0755);

        engine::PlatformWallEnforcer ww_enf(state_dir.string(), ok_bin_in_ww.string());
        core::held::SpawnRequest req2;
        req2.directory = allowed_dir.string();
        req2.argv = {"/bin/sh", "-c", "echo BAD"};
        CHECK(!ww_enf.wrap(ws, req2).ok());
    }

    // 8. [Item 2] Production Linux job wrap MUST pass --plan-fd (never --plan on argv)!
    {
        engine::PlatformWallEnforcer enf(state_dir.string());
        jobs::WallSpec ws;
        ws.profile_id = "emma";
        ws.rw_paths = {allowed_dir.string()};
        core::held::SpawnRequest req;
        req.directory = allowed_dir.string();
        req.argv = {"/bin/sh", "-c", "echo OK"};
        const auto wst = enf.wrap(ws, req);
        CHECK(wst.ok());
        bool has_plan_flag = false;
        bool has_plan_fd = false;
        for (const auto& a : req.argv) {
            if (a == "--plan") has_plan_flag = true;
            if (a == "--plan-fd") has_plan_fd = true;
        }
        CHECK(!has_plan_flag);
        CHECK(has_plan_fd);
    }

    // 9. [Item 5] Inherited fd > 2 MUST be closed before execve in nexus-wall-exec!
    {
        const fs::path leak_file = outside_dir / "leaked_fd_secret.txt";
        write_file(leak_file, "LEAKED_FD_SECRET_554433\n");
        int raw_fd = ::open(leak_file.c_str(), O_RDONLY);
        CHECK(raw_fd >= 3);
        int leaked_fd = ::dup2(raw_fd, 9);
        ::close(raw_fd);
        CHECK(leaked_fd == 9);
        const int fl = ::fcntl(leaked_fd, F_GETFD);
        ::fcntl(leaked_fd, F_SETFD, fl & ~FD_CLOEXEC);

        const fs::path kept_file = allowed_dir / "kept_fd8.txt";
        write_file(kept_file, "KEPT_FD8_ALIVE\n");
        int kept_raw = ::open(kept_file.c_str(), O_RDONLY);
        CHECK(kept_raw >= 3);

        engine::PlatformWallEnforcer enf(state_dir.string());
        jobs::WallSpec ws;
        ws.profile_id = "emma";
        ws.rw_paths = {allowed_dir.string()};
        core::held::SpawnRequest req;
        req.directory = allowed_dir.string();
        req.channels.push_back({{8}, "dial-fd", core::platform::Handle(::dup(kept_raw)), core::platform::Handle(kept_raw)});
        req.argv = {"/bin/sh", "-c", "cat <&8 2>/dev/null || echo FD8_LOST; cat <&9 2>/dev/null || echo FD9_CLOSED"};
        const auto wst = enf.wrap(ws, req);
        CHECK(wst.ok());
        int out_pipe[2]{-1, -1};
        CHECK(::pipe(out_pipe) == 0);
        const pid_t cpid = ::fork();
        if (cpid == 0) {
            ::close(out_pipe[0]);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(out_pipe[1]);
            std::vector<std::pair<int, int>> dup_plan;
            for (const auto& ch : req.channels) {
                const int safe_src = ::fcntl(ch.child_handle.get(), F_DUPFD, 128);
                for (int tfd : ch.target_fds) dup_plan.push_back({safe_src, tfd});
            }
            for (const auto& kv : dup_plan) ::dup2(kv.first, kv.second);
            for (const auto& kv : dup_plan) ::close(kv.first);
            std::vector<char*> av;
            for (auto& s : req.argv) av.push_back(s.data());
            av.push_back(nullptr);
            ::execv(av[0], av.data());
            ::_exit(127);
        }
        ::close(out_pipe[1]);
        ::close(leaked_fd);
        std::string child_out;
        char buf[256];
        for (ssize_t n; (n = ::read(out_pipe[0], buf, sizeof buf)) > 0;) {
            child_out.append(buf, static_cast<std::size_t>(n));
        }
        ::close(out_pipe[0]);
        int status = 0;
        ::waitpid(cpid, &status, 0);
        CHECK(child_out.find("KEPT_FD8_ALIVE") != std::string::npos);
        CHECK(child_out.find("FD9_CLOSED") != std::string::npos);
        CHECK(child_out.find("LEAKED_FD_SECRET_554433") == std::string::npos);
    }

    // 8. 50-fd close_range gap test: open 50 extra fds (>= 3), keep exactly 2 in keep_fds,
    //    verify those 2 survive and all 48 others are closed (EBADF) in the walled target!
    {
        const fs::path k1_file = allowed_dir / "keep_fd_1.txt";
        const fs::path k2_file = allowed_dir / "keep_fd_2.txt";
        const fs::path drop_file = allowed_dir / "drop_fd_secret.txt";
        write_file(k1_file, "KEEP1_OK\n");
        write_file(k2_file, "KEEP2_OK\n");
        write_file(drop_file, "DROP_SECRET\n");

        std::vector<int> opened;
        opened.reserve(50);
        for (int i = 0; i < 50; ++i) {
            const fs::path& src = (i == 7) ? k1_file : ((i == 33) ? k2_file : drop_file);
            int fd = ::open(src.c_str(), O_RDONLY);
            CHECK(fd >= 3);
            if (fd >= 3) opened.push_back(fd);
        }
        CHECK(opened.size() == 50);
        const int keep1 = opened[7];
        const int keep2 = opened[33];

        std::string check_script = "open_kept=0; open_dropped=0;";
        for (int fd : opened) {
            if (fd == keep1 || fd == keep2) {
                check_script += " if [ -e /proc/self/fd/" + std::to_string(fd) + " ]; then open_kept=$((open_kept+1)); fi;";
            } else {
                check_script += " if [ -e /proc/self/fd/" + std::to_string(fd) + " ]; then open_dropped=$((open_dropped+1)); fi;";
            }
        }
        check_script += " echo KEPT=$open_kept DROPPED_OPEN=$open_dropped";

        engine::PlatformWallEnforcer enf(state_dir.string());
        jobs::WallSpec ws;
        ws.profile_id = "emma";
        ws.rw_paths = {allowed_dir.string()};
        core::held::SpawnRequest req;
        req.directory = allowed_dir.string();
        req.channels.push_back({{keep1}, "k1", core::platform::Handle(::dup(keep1)), core::platform::Handle(::dup(keep1))});
        req.channels.push_back({{keep2}, "k2", core::platform::Handle(::dup(keep2)), core::platform::Handle(::dup(keep2))});
        req.argv = {"/bin/sh", "-c", check_script};
        CHECK(enf.wrap(ws, req).ok());

        int out_pipe[2]{-1, -1};
        CHECK(::pipe(out_pipe) == 0);
        const pid_t cpid = ::fork();
        if (cpid == 0) {
            ::close(out_pipe[0]);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(out_pipe[1]);
            std::vector<std::pair<int, int>> dup_plan;
            for (const auto& ch : req.channels) {
                const int safe_src = ::fcntl(ch.child_handle.get(), F_DUPFD, 128);
                for (int tfd : ch.target_fds) dup_plan.push_back({safe_src, tfd});
            }
            for (const auto& kv : dup_plan) ::dup2(kv.first, kv.second);
            for (const auto& kv : dup_plan) ::close(kv.first);
            std::vector<char*> av;
            for (auto& s : req.argv) av.push_back(s.data());
            av.push_back(nullptr);
            ::execv(av[0], av.data());
            ::_exit(127);
        }
        ::close(out_pipe[1]);
        for (int fd : opened) ::close(fd);
        std::string child_out;
        char buf[256];
        for (ssize_t n; (n = ::read(out_pipe[0], buf, sizeof buf)) > 0;) {
            child_out.append(buf, static_cast<std::size_t>(n));
        }
        ::close(out_pipe[0]);
        int status = 0;
        ::waitpid(cpid, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        CHECK(child_out.find("KEPT=2 DROPPED_OPEN=0") != std::string::npos);
    }
#endif

    eng.close();
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    test_walled_job_and_driver_enforcement();
    std::printf("app_engine_wall_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
