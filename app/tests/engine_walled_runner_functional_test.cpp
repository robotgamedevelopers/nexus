// Functional tests for WalledProcessRunner integrated into UnifiedServerEngine (Row 1.4 PR A2):
//  1. Real OS wall (`SeatWorkspace` non-admin): `/bin/echo`, per-seat `0700` `TMPDIR`, sibling tmp & outside-wall dir denied.
//  2. Real timeout (`timeout_ms = 1000`): `"Timed out after 1 s"` and grandchild PID dead (`ESRCH`).
//  3. Background daemon holding stdout (`sleep 3600 & echo hi`): prompt leader `exit 0` + `"hi\n"` + daemon dead (`ESRCH`).
//  4. Real `PinnedHelper` + `vault::SecretBytes` post-plan injection, loop-thread `on_output` streaming, and redaction.
//  5. Mid-run `cancel_job(job_id)` with a live walled child + grandchild: group killed (`ESRCH`) + 1 cancelled reply.
//  6. Mid-run `on_async_connection_closed(conn_id)` with a live walled child + grandchild: group killed (`ESRCH`),
//     `0` replies delivered, and `has_active_async_work()` drains cleanly to `false`.
#include "app/drivers/startup_text.h"
#include "app/signin/vendor_login.h"
#include "app/drivers/rooms.h"
#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"

#include <sys/wait.h>
#include <fcntl.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace vault = nexus::app::vault;
namespace cp = nexus::core::platform;

namespace {

#define CHECK_F(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "CHECK_F failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            std::abort();                                                                         \
        }                                                                                         \
    } while (0)

#if !defined(_WIN32)

void write_text_file(const fs::path& p, const std::string& data, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << data;
    }
    CHECK_F(::chmod(p.c_str(), mode) == 0);
}

void setup_roster(const fs::path& state_dir) {
    (void)cp::remove_tree(state_dir.string());
    CHECK_F(cp::durable_make_directory(state_dir.string()).ok());
    CHECK_F(::chmod(state_dir.c_str(), 0700) == 0);
    const fs::path cfg = state_dir / "nexus-config";
    std::error_code ec;
    fs::create_directories(cfg, ec);
    write_text_file(cfg / "accounts.json",
                    R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_text_file(cfg / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"emma","accounts":["fixture"],"admin":false},)"
                    R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
}

template <typename Pred>
bool pump_engine_until(engine::UnifiedServerEngine& eng, Pred&& pred, int max_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)eng.check_async_deadlines();
        (void)eng.drain_async_completions();
        if (pred()) return true;
        eng.wait_for_async_wakeup(15);
    }
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    return pred();
}

pid_t read_pid_file_bounded(engine::UnifiedServerEngine& eng, const fs::path& pid_file, int max_ms) {
    pid_t out_pid = 0;
    (void)pump_engine_until(
        eng,
        [&]() {
            std::ifstream ifs(pid_file);
            long long v = 0;
            if (ifs >> v && v > 1) {
                out_pid = static_cast<pid_t>(v);
                return true;
            }
            return false;
        },
        max_ms);
    return out_pid;
}

bool wait_pid_dead_esrch(pid_t pid, int max_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (::kill(pid, 0) == -1 && errno == ESRCH) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return ::kill(pid, 0) == -1 && errno == ESRCH;
}

void run_functional_suite() {
    const fs::path base = fs::temp_directory_path() /
                          ("nx_wrun_func_" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(base.string());
    std::error_code ec;
    fs::create_directories(base, ec);
    CHECK_F(::chmod(base.c_str(), 0700) == 0);

    struct BaseCleanup {
        fs::path p;
        ~BaseCleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    const fs::path state_dir = base / "state";
    const fs::path bin_dir = base / "pinned_helpers";
    const fs::path outside_dir = base / "outside_wall";
    fs::create_directories(bin_dir, ec);
    fs::create_directories(outside_dir, ec);
    CHECK_F(::chmod(bin_dir.c_str(), 0700) == 0);
    CHECK_F(::chmod(outside_dir.c_str(), 0700) == 0);
    write_text_file(outside_dir / "host_secret.txt", "OUTSIDE_WALL_SECRET_DATA\n", 0600);
    setup_roster(state_dir);

    write_text_file(bin_dir / "nova-echo-secret",
                    "#!/bin/sh\n"
                    "printf 'out:%s\\n' \"$GH_TOKEN\"\n"
                    "printf 'err:%s\\n' \"$GH_TOKEN\" >&2\n",
                    0755);
    write_text_file(bin_dir / "nova-wall-probe",
                    "#!/bin/sh\n"
                    "cat \"$1\"\n",
                    0755);

    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.nova_bin_dir = bin_dir.string();
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    cp::Status open_st = eng.open();
    if (!open_st.ok()) {
        std::fprintf(stderr, "UnifiedServerEngine::open failed: %s\n", open_st.what.c_str());
    }
    CHECK_F(open_st.ok());
    CHECK_F(eng.walled_runner() != nullptr);

    const engine::AsyncConnectionTag conn = eng.open_async_connection(101);
    const std::thread::id loop_tid = std::this_thread::get_id();

    // 1. Real `/bin/echo` & per-seat 0700 TMPDIR + sibling tmp & outside-wall host dir denial.
    {
        const fs::path other_tmp = state_dir / "tmp" / "other_seat";
        fs::create_directories(other_tmp, ec);
        CHECK_F(::chmod(other_tmp.c_str(), 0700) == 0);
        write_text_file(other_tmp / "sibling.txt", "SIBLING_SECRET_DATA\n", 0600);

        engine::WalledRunRequest echo_req;
        echo_req.caller_ai = "emma";
        echo_req.conn = conn;
        echo_req.tool_name = "project_shell";
        echo_req.mode = engine::WalledRunMode::SeatWorkspace;
        echo_req.argv = {"/bin/echo", "walled-echo-ok"};
        echo_req.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        echo_req.timeout_ms = 10000;

        std::optional<engine::WalledRunResult> echo_res;
        cp::Status st = eng.walled_runner()->submit(
            std::move(echo_req), [&](engine::WalledRunResult r) { echo_res = std::move(r); });
        CHECK_F(st.ok());
        CHECK_F(pump_engine_until(eng, [&]() { return echo_res.has_value(); }, 10000));
        CHECK_F(echo_res->ok && echo_res->stdout_text == "walled-echo-ok\n");

        const fs::path emma_tmp = state_dir / "tmp" / "emma";
        struct stat tst{};
        CHECK_F(::lstat(emma_tmp.c_str(), &tst) == 0 && S_ISDIR(tst.st_mode));
        CHECK_F((tst.st_mode & 0777) == 0700);

        // Verify sibling tmp and outside-wall files are DENIED by the real OS wall.
        for (const fs::path& denied_file : {other_tmp / "sibling.txt", outside_dir / "host_secret.txt"}) {
            engine::WalledRunRequest deny_req;
            deny_req.caller_ai = "emma";
            deny_req.conn = conn;
            deny_req.mode = engine::WalledRunMode::SeatWorkspace;
            deny_req.argv = {"/bin/sh", "-c", "cat \"$1\"", "_", denied_file.string()};
            deny_req.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
            deny_req.timeout_ms = 10000;

            std::optional<engine::WalledRunResult> deny_res;
            CHECK_F(eng.walled_runner()->submit(
                std::move(deny_req), [&](engine::WalledRunResult r) { deny_res = std::move(r); }).ok());
            CHECK_F(pump_engine_until(eng, [&]() { return deny_res.has_value(); }, 10000));
            CHECK_F(!deny_res->ok && deny_res->exit_code != 0);
            CHECK_F(deny_res->stdout_text.find("SECRET_DATA") == std::string::npos);
        }
    }

    // 2. Real `sleep` past deadline with a grandchild writing its PID to `<seat_tmp>/grandchild.pid`:
    //    verifies `"Timed out after 1 s"` AND grandchild PID is dead (`ESRCH`)!
    {
        const fs::path gpid_file = state_dir / "tmp" / "emma" / "grandchild.pid";
        (void)cp::remove_file(gpid_file.string());

        engine::WalledRunRequest to_req;
        to_req.caller_ai = "emma";
        to_req.conn = conn;
        to_req.tool_name = "project_shell";
        to_req.mode = engine::WalledRunMode::SeatWorkspace;
        to_req.argv = {"/bin/sh", "-c", "sleep 3600 & echo $! > \"$TMPDIR/grandchild.pid\"; wait"};
        to_req.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        to_req.timeout_ms = 1000;

        std::optional<engine::WalledRunResult> to_res;
        CHECK_F(eng.walled_runner()->submit(
            std::move(to_req), [&](engine::WalledRunResult r) { to_res = std::move(r); }).ok());

        const pid_t grandchild_pid = read_pid_file_bounded(eng, gpid_file, 3000);
        CHECK_F(grandchild_pid > 1);

        CHECK_F(pump_engine_until(eng, [&]() { return to_res.has_value(); }, 6000));
        CHECK_F(!to_res->ok && to_res->timed_out);
        CHECK_F(to_res->error == "Timed out after 1 s");
        CHECK_F(wait_pid_dead_esrch(grandchild_pid, 1500));
    }

    // 3. Background daemon holding stdout open after leader `exit 0` (`sleep 3600 & echo hi`):
    //    verifies prompt `exit 0` + `"hi\n"` AND background daemon PID is dead (`ESRCH`)!
    {
        const fs::path dpid_file = state_dir / "tmp" / "emma" / "daemon.pid";
        (void)cp::remove_file(dpid_file.string());

        const auto t0 = std::chrono::steady_clock::now();
        engine::WalledRunRequest bg_req;
        bg_req.caller_ai = "emma";
        bg_req.conn = conn;
        bg_req.tool_name = "project_shell";
        bg_req.mode = engine::WalledRunMode::SeatWorkspace;
        bg_req.argv = {"/bin/sh", "-c", "sleep 3600 & echo $! > \"$TMPDIR/daemon.pid\"; printf 'hi\\n'; exit 0"};
        bg_req.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        bg_req.timeout_ms = 15000;

        std::optional<engine::WalledRunResult> bg_res;
        CHECK_F(eng.walled_runner()->submit(
            std::move(bg_req), [&](engine::WalledRunResult r) { bg_res = std::move(r); }).ok());
        CHECK_F(pump_engine_until(eng, [&]() { return bg_res.has_value(); }, 5000));
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

        CHECK_F(bg_res->ok && bg_res->exit_code == 0 && !bg_res->signaled && !bg_res->timed_out);
        CHECK_F(bg_res->stdout_text == "hi\n");
        CHECK_F(elapsed_ms < 5000);

        pid_t daemon_pid = 0;
        {
            std::ifstream ifs(dpid_file);
            long long v = 0;
            if (ifs >> v && v > 1) daemon_pid = static_cast<pid_t>(v);
        }
        CHECK_F(daemon_pid > 1);
        CHECK_F(wait_pid_dead_esrch(daemon_pid, 1500));
    }

    // 4. Real `PinnedHelper` + `SecretBytes` injection, loop-thread streaming `on_output`, and redaction.
    {
        const std::string live_tok = "ghp_LiveFunctionalTokenValue1234567890ABCD";
        std::string stream_out;
        std::string stream_err;
        bool all_on_loop_thread = true;

        engine::WalledRunRequest hreq;
        hreq.caller_ai = "emma";
        hreq.conn = conn;
        hreq.tool_name = "nexus_github";
        hreq.mode = engine::WalledRunMode::PinnedHelper;
        hreq.helper_name = "nova-echo-secret";
        hreq.secret_names = {"GH_TOKEN"};
        hreq.fetch_secrets = [live_tok](std::vector<std::pair<std::string, vault::SecretBytes>>& out) {
            out.push_back({"GH_TOKEN", vault::SecretBytes(live_tok)});
            return nexus::core::platform::Status{};
        };
        hreq.timeout_ms = 10000;
        hreq.on_output = [&](engine::WalledStreamKind kind, std::string_view chunk) {
            if (std::this_thread::get_id() != loop_tid) all_on_loop_thread = false;
            if (kind == engine::WalledStreamKind::Stdout) stream_out.append(chunk);
            else stream_err.append(chunk);
        };

        std::optional<engine::WalledRunResult> hres;
        CHECK_F(eng.walled_runner()->submit(
            std::move(hreq), [&](engine::WalledRunResult r) { hres = std::move(r); }).ok());
        CHECK_F(pump_engine_until(eng, [&]() { return hres.has_value(); }, 10000));

        CHECK_F(hres->ok && hres->exit_code == 0);
        CHECK_F(all_on_loop_thread);
        CHECK_F(hres->stdout_text == "out:<GH_TOKEN>\n");
        CHECK_F(hres->stderr_text == "err:<GH_TOKEN>\n");
        CHECK_F(stream_out == "out:<GH_TOKEN>\n");
        CHECK_F(stream_err == "err:<GH_TOKEN>\n");
        CHECK_F(hres->stdout_text.find(live_tok) == std::string::npos);
        CHECK_F(hres->stderr_text.find(live_tok) == std::string::npos);
    }

    // 5. Mid-run `cancel_job(job_id)` with a live walled child + sleeping grandchild:
    //    waits until grandchild PID file exists on disk (worker is mid-execute inside the wall!),
    //    cancels the job, and verifies child+grandchild killed (`ESRCH`) and exactly 1 cancelled reply!
    {
        const fs::path cancel_pid_file = state_dir / "tmp" / "emma" / "cancel_gpid";
        (void)cp::remove_file(cancel_pid_file.string());

        engine::WalledRunRequest creq;
        creq.caller_ai = "emma";
        creq.conn = conn;
        creq.tool_name = "project_shell";
        creq.mode = engine::WalledRunMode::SeatWorkspace;
        creq.argv = {"/bin/sh", "-c", "sleep 3600 & echo $! > \"$TMPDIR/cancel_gpid\"; wait"};
        creq.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        creq.timeout_ms = 60000;

        int reply_count = 0;
        std::optional<engine::WalledRunResult> cres;
        std::uint64_t cancel_jid = 0;
        CHECK_F(eng.walled_runner()->submit(
            std::move(creq),
            [&](engine::WalledRunResult r) {
                ++reply_count;
                cres = std::move(r);
            },
            &cancel_jid).ok());

        const pid_t gpid = read_pid_file_bounded(eng, cancel_pid_file, 3000);
        CHECK_F(gpid > 1);
        CHECK_F(::kill(gpid, 0) == 0);

        CHECK_F(eng.async_jobs().cancel_job(cancel_jid));
        CHECK_F(wait_pid_dead_esrch(gpid, 1500));
        CHECK_F(pump_engine_until(eng, [&]() { return cres.has_value() && !eng.has_active_async_work(); }, 3000));
        CHECK_F(reply_count == 1);
        CHECK_F(!cres->ok && cres->cancelled && cres->error == "Cancelled");
    }

    // 6. Mid-run `on_async_connection_closed(conn_id)` with a live walled child + sleeping grandchild:
    //    waits until grandchild PID file exists on disk, closes the connection, and verifies
    //    child+grandchild killed (`ESRCH`), `0` replies delivered, and `has_active_async_work() == false`!
    {
        const engine::AsyncConnectionTag closing_conn = eng.open_async_connection(202);
        const fs::path close_pid_file = state_dir / "tmp" / "emma" / "close_gpid";
        (void)cp::remove_file(close_pid_file.string());

        engine::WalledRunRequest clreq;
        clreq.caller_ai = "emma";
        clreq.conn = closing_conn;
        clreq.tool_name = "project_shell";
        clreq.mode = engine::WalledRunMode::SeatWorkspace;
        clreq.argv = {"/bin/sh", "-c", "sleep 3600 & echo $! > \"$TMPDIR/close_gpid\"; wait"};
        clreq.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        clreq.timeout_ms = 60000;

        int closed_replies = 0;
        CHECK_F(eng.walled_runner()->submit(
            std::move(clreq), [&](engine::WalledRunResult) { ++closed_replies; }).ok());

        const pid_t gpid = read_pid_file_bounded(eng, close_pid_file, 3000);
        CHECK_F(gpid > 1);
        CHECK_F(::kill(gpid, 0) == 0);

        eng.on_async_connection_closed(202);
        CHECK_F(wait_pid_dead_esrch(gpid, 1500));
        CHECK_F(pump_engine_until(eng, [&]() { return !eng.has_active_async_work(); }, 3000));
        CHECK_F(closed_replies == 0);
    }

    // 7. Item 2: Real `PinnedHelper` runs INSIDE non-admin emma's OS wall (denied reading outside_dir/host_secret.txt),
    //    while admin rowan runs unwalled and CAN read outside_dir/host_secret.txt!
    {
        engine::WalledRunRequest non_admin_probe;
        non_admin_probe.caller_ai = "emma";
        non_admin_probe.conn = conn;
        non_admin_probe.mode = engine::WalledRunMode::PinnedHelper;
        non_admin_probe.helper_name = "nova-wall-probe";
        non_admin_probe.argv = {(outside_dir / "host_secret.txt").string()};
        non_admin_probe.timeout_ms = 10000;

        std::optional<engine::WalledRunResult> na_res;
        CHECK_F(eng.walled_runner()->submit(
            std::move(non_admin_probe), [&](engine::WalledRunResult r) { na_res = std::move(r); }).ok());
        CHECK_F(pump_engine_until(eng, [&]() { return na_res.has_value(); }, 10000));
        CHECK_F(!na_res->ok && na_res->exit_code != 0);
        CHECK_F(na_res->stdout_text.find("OUTSIDE_WALL_SECRET_DATA") == std::string::npos);

        engine::WalledRunRequest admin_probe;
        admin_probe.caller_ai = "rowan";
        admin_probe.conn = conn;
        admin_probe.mode = engine::WalledRunMode::PinnedHelper;
        admin_probe.helper_name = "nova-wall-probe";
        admin_probe.argv = {(outside_dir / "host_secret.txt").string()};
        admin_probe.timeout_ms = 10000;

        std::optional<engine::WalledRunResult> adm_res;
        CHECK_F(eng.walled_runner()->submit(
            std::move(admin_probe), [&](engine::WalledRunResult r) { adm_res = std::move(r); }).ok());
        CHECK_F(pump_engine_until(eng, [&]() { return adm_res.has_value(); }, 10000));
        CHECK_F(adm_res->ok && adm_res->stdout_text == "OUTSIDE_WALL_SECRET_DATA\n");
    }

    // 8. Item 1: Multi-tab session binding on connections (`bind_async_connection_session`):
    //    when emma has two sessions (`tab-a` with `proj_a`, `tab-b` with `proj_b`), an unbound
    //    connection is REFUSED, and `conn_a` bound to `tab-a` is confined strictly to `proj_a` (cannot read `proj_b`)!
    {
        const fs::path proj_a = base / "proj_tab_a";
        const fs::path proj_b = base / "proj_tab_b";
        fs::create_directories(proj_a, ec);
        fs::create_directories(proj_b, ec);
        CHECK_F(::chmod(proj_a.c_str(), 0700) == 0);
        CHECK_F(::chmod(proj_b.c_str(), 0700) == 0);
        write_text_file(proj_a / "a.txt", "TAB_A_DATA\n", 0600);
        write_text_file(proj_b / "b.txt", "TAB_B_SECRET\n", 0600);

        nexus::app::drivers::SessionConfig sa;
        sa.session_id = "tab-a";
        sa.ai_name = "emma";
        sa.project_dir = proj_a.string();
        CHECK_F(eng.drivers().create_or_update_session(sa).is_ok());

        nexus::app::drivers::SessionConfig sb;
        sb.session_id = "tab-b";
        sb.ai_name = "emma";
        sb.project_dir = proj_b.string();
        CHECK_F(eng.drivers().create_or_update_session(sb).is_ok());

        // Unbound connection `conn` for multi-session `emma` MUST fail closed!
        engine::WalledRunRequest unbound_req;
        unbound_req.caller_ai = "emma";
        unbound_req.conn = conn;
        unbound_req.mode = engine::WalledRunMode::SeatWorkspace;
        unbound_req.argv = {"/bin/echo", "x"};
        CHECK_F(!eng.walled_runner()->submit(std::move(unbound_req), [](engine::WalledRunResult) {}).ok());

        const engine::AsyncConnectionTag conn_a = eng.open_async_connection(301);
        CHECK_F(eng.bind_async_connection_session(conn_a, "emma", "tab-a"));

        // `conn_a` can read `proj_a/a.txt`, CANNOT read `proj_b/b.txt`!
        engine::WalledRunRequest ok_a;
        ok_a.caller_ai = "emma";
        ok_a.conn = conn_a;
        ok_a.mode = engine::WalledRunMode::SeatWorkspace;
        ok_a.argv = {"/bin/cat", (proj_a / "a.txt").string()};
        ok_a.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        ok_a.timeout_ms = 10000;
        std::optional<engine::WalledRunResult> res_a;
        std::uint64_t jid_a = 0;
        CHECK_F(eng.walled_runner()->submit(
            std::move(ok_a), [&](engine::WalledRunResult r) { res_a = std::move(r); }, &jid_a).ok());
        const auto snap_a = eng.async_jobs().snapshot_job(jid_a);
        CHECK_F(snap_a.has_value() && snap_a->session_id == "tab-a");
        CHECK_F(pump_engine_until(eng, [&]() { return res_a.has_value(); }, 10000));
        CHECK_F(res_a->ok && res_a->stdout_text == "TAB_A_DATA\n");

        engine::WalledRunRequest deny_b;
        deny_b.caller_ai = "emma";
        deny_b.conn = conn_a;
        deny_b.mode = engine::WalledRunMode::SeatWorkspace;
        deny_b.argv = {"/bin/sh", "-c", "cat \"$1\"", "_", (proj_b / "b.txt").string()};
        deny_b.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        deny_b.timeout_ms = 10000;
        std::optional<engine::WalledRunResult> res_b;
        CHECK_F(eng.walled_runner()->submit(
            std::move(deny_b), [&](engine::WalledRunResult r) { res_b = std::move(r); }).ok());
        CHECK_F(pump_engine_until(eng, [&]() { return res_b.has_value(); }, 10000));
        CHECK_F(!res_b->ok && res_b->stdout_text.find("TAB_B_SECRET") == std::string::npos);
    }

    eng.close();

    // -------------------------------------------------------------------------
    // 8. The production layout under core: the state dir is HOME/.nexus, the
    //    parent of core's NEXUS_APP_ROOT HOME/.nexus/core (resolve_state_dir),
    //    so a seat's tmp is HOME/.nexus/tmp/<seat> and its work HOME/.nexus/work/<seat>;
    //    the AI's memory stays at v1's HOME/.nexus/server/ais/<seat>/memory and the
    //    account home at v1's HOME/.nexus/server/harness/<harness>/<account>.
    //    Both PlatformWallEnforcer::wrap_driver AND WalledProcessRunner allow
    //    read/write in HOME/.nexus/server/ais/emma/memory while denying
    //    HOME/.ssh, HOME/.nexus/core, and HOME/.nexus/server/ais/rowan/memory.
    //    8c: the desktop's own state dir, HOME/.nexus-v2 (resolve_desktop_state's
    //    default, refused inside HOME/.nexus), also wraps a driver.
    //    8d: a state dir inside v1's server dir (HOME/.nexus/server) is refused by
    //    wall_floor: its seat tmp, HOME/.nexus/server/tmp/<seat>, is not granted.
    // -------------------------------------------------------------------------
    {
        const fs::path fake_home = base / "prod_home";
        const fs::path prod_state = fake_home / ".nexus";
        const fs::path v1_server = prod_state / "server";
        const fs::path acct_home = v1_server / "harness" / "claude" / "emma";
        const fs::path legacy_shared_acct_home = v1_server / "harness" / "claude" / "claude-main";
        const fs::path emma_mem = v1_server / "ais" / "emma" / "memory";
        const fs::path rowan_mem = v1_server / "ais" / "rowan" / "memory";
        const fs::path emma_proj = fake_home / "NexusWorkspaces" / "emma";
        fs::create_directories(acct_home, ec);
        fs::create_directories(legacy_shared_acct_home, ec);
        fs::create_directories(emma_mem, ec);
        fs::create_directories(rowan_mem, ec);
        fs::create_directories(emma_proj, ec);
        CHECK_F(::chmod(fake_home.c_str(), 0700) == 0);
        CHECK_F(::chmod(prod_state.c_str(), 0700) == 0);
        CHECK_F(::chmod(v1_server.c_str(), 0700) == 0);

        write_text_file(fake_home / ".ssh" / "id_ed25519", "SSH_KEY_SECRET\n");
        write_text_file(fake_home / ".nexus" / "core" / "trusted_keys", "CORE_TRUST_SECRET\n");
        write_text_file(rowan_mem / "MEMORY.md", "ROWAN_PRIVATE_MEM\n");
        write_text_file(emma_mem / "MEMORY.md", "EMMA_MEM_INITIAL\n");

        std::string prev_home;
        const bool had_home = cp::environment_value("HOME", prev_home);
        CHECK_F(::setenv("HOME", fake_home.c_str(), 1) == 0);
        struct RestoreHome {
            bool had;
            std::string val;
            ~RestoreHome() {
                if (had) (void)::setenv("HOME", val.c_str(), 1);
                else (void)::unsetenv("HOME");
            }
        } restore_home{had_home, prev_home};

        std::string wall_bin;
#if defined(__linux__)
        const fs::path self_exe = fs::read_symlink("/proc/self/exe", ec);
        if (!ec) {
            const fs::path cand = self_exe.parent_path().parent_path() / "nexus-wall-exec";
            if (fs::exists(cand, ec)) wall_bin = cand.string();
        }
#endif
        engine::PlatformWallEnforcer enforcer(prod_state.string(), wall_bin);

        // 8a. Verify wrap_driver succeeds on the production HOME/.nexus layout!
        nexus::app::drivers::SessionConfig dcfg;
        dcfg.session_id = "prod-sess-1";
        dcfg.ai_name = "emma";
        dcfg.account_home = acct_home.string();
        dcfg.project_dir = emma_proj.string();
        dcfg.memory_dir = emma_mem.string();
        nexus::app::drivers::HarnessLaunchOptions lopts;
        lopts.wall.admin = false;
        std::vector<std::string> drv_argv = {"/bin/echo", "driver-ok"};
        std::vector<int> drv_fds;
        const auto drv_st = enforcer.wrap_driver(dcfg, lopts, drv_argv, drv_fds);
        for (int fd : drv_fds) {
            if (fd >= 3) ::close(fd);
        }
        if (!drv_st.is_ok()) std::fprintf(stderr, "8a wrap_driver refused: %s\n", drv_st.message().c_str());
        CHECK_F(drv_st.is_ok());
        {
            // Row 2.2: shared account name != seat name under harness/<driver>/ is refused.
            auto bad_dcfg = dcfg;
            bad_dcfg.account_home = legacy_shared_acct_home.string();
            std::vector<std::string> bad_argv = {"/bin/echo", "no"};
            std::vector<int> bad_fds;
            CHECK_F(!enforcer.wrap_driver(bad_dcfg, lopts, bad_argv, bad_fds).is_ok());
            CHECK_F(bad_fds.empty());
        }

        // 8c. The desktop's state dir, HOME/.nexus-v2, outside HOME/.nexus: a driver wraps there too.
        {
            const fs::path desk_state = fake_home / ".nexus-v2";
            engine::PlatformWallEnforcer desk_enforcer(desk_state.string(), wall_bin);
            std::vector<std::string> desk_argv = {"/bin/echo", "driver-ok"};
            std::vector<int> desk_fds;
            const auto desk_st = desk_enforcer.wrap_driver(dcfg, lopts, desk_argv, desk_fds);
            for (int fd : desk_fds) {
                if (fd >= 3) ::close(fd);
            }
            if (!desk_st.is_ok()) std::fprintf(stderr, "8c wrap_driver refused: %s\n", desk_st.message().c_str());
            CHECK_F(desk_st.is_ok());
        }

        // 8d. A state dir inside v1's server dir is refused, naming wall_floor and the seat's tmp there.
        {
            engine::PlatformWallEnforcer v1dir_enforcer(v1_server.string(), wall_bin);
            std::vector<std::string> v1dir_argv = {"/bin/echo", "driver-ok"};
            std::vector<int> v1dir_fds;
            const auto v1dir_st = v1dir_enforcer.wrap_driver(dcfg, lopts, v1dir_argv, v1dir_fds);
            for (int fd : v1dir_fds) {
                if (fd >= 3) ::close(fd);
            }
            CHECK_F(!v1dir_st.is_ok());
            CHECK_F(v1dir_st.message().find("wall_floor") != std::string::npos);
            CHECK_F(v1dir_st.message().find("/.nexus/server/tmp/emma") != std::string::npos);
        }

        // 8b. Verify WalledProcessRunner inside the real OS wall reads & writes emma_mem
        //     and cannot read ~/.ssh, ~/.nexus/core, or sibling rowan_mem!
        engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
        engine::WalledRunnerConfig wcfg;
        wcfg.state_dir = prod_state.string();
        wcfg.wall_builder = &enforcer;
        wcfg.seat_lookup = [&](std::string_view caller, engine::AsyncConnectionTag)
            -> std::optional<engine::WalledSeatConfig> {
            if (caller != "emma") return std::nullopt;
            engine::WalledSeatConfig sc;
            sc.seat_name = "emma";
            sc.session_id = "prod-sess-1";
            sc.is_admin = false;
            sc.account_home = acct_home.string();
            sc.rw_roots = {emma_proj.string(), emma_mem.string()};
            return sc;
        };
        engine::WalledProcessRunner wrunner(coord, wcfg);
        const auto pconn = coord.open_connection(88);

        const fs::path written_note = emma_mem / "note.md";
        engine::WalledRunRequest mreq;
        mreq.caller_ai = "emma";
        mreq.conn = pconn;
        mreq.mode = engine::WalledRunMode::SeatWorkspace;
        mreq.working_directory = emma_proj.string();
        mreq.untrusted_env = {"ASAN_OPTIONS=detect_leaks=0"};
        mreq.timeout_ms = 10000;
        mreq.argv = {
            "/bin/sh", "-c",
            "cat \"$1\" && printf 'UPDATED_NOTE\\n' > \"$2\" && "
            "if cat \"$3\" >/dev/null 2>&1; then echo LEAK_SSH; exit 21; fi && "
            "if cat \"$4\" >/dev/null 2>&1; then echo LEAK_CORE; exit 22; fi && "
            "if cat \"$5\" >/dev/null 2>&1; then echo LEAK_ROWAN; exit 23; fi",
            "_",
            (emma_mem / "MEMORY.md").string(),
            written_note.string(),
            (fake_home / ".ssh" / "id_ed25519").string(),
            (fake_home / ".nexus" / "core" / "trusted_keys").string(),
            (rowan_mem / "MEMORY.md").string(),
        };
        std::optional<engine::WalledRunResult> mres;
        CHECK_F(wrunner.submit(std::move(mreq), [&](engine::WalledRunResult r) { mres = std::move(r); }).ok());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!mres.has_value() && std::chrono::steady_clock::now() < deadline) {
            (void)coord.drain_completions();
            if (!mres.has_value()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        coord.shutdown();
        CHECK_F(mres.has_value() && mres->ok && mres->exit_code == 0);
        CHECK_F(mres->stdout_text == "EMMA_MEM_INITIAL\n");
        std::ifstream ifs(written_note);
        std::string note_body((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        CHECK_F(note_body == "UPDATED_NOTE\n");
    }

    // -------------------------------------------------------------------------
    // 9. A server that keeps its state in HOME/.nexus-v2 beside an older one's HOME/.nexus/server: the harness home its
    //    plans know as the AI's own is the one under its own state, whatever the older one holds, for each harness.
    //    With all of HOME kept out (ais.json limit_keeps_out) the AI's own command and a pinned helper still run,
    //    and read what the server names in HOME; what the AI's configuration names there does not start.
    // -------------------------------------------------------------------------
    {
        namespace drv = nexus::app::drivers;
        const fs::path home9 = base / "desk_home";
        const fs::path state = home9 / ".nexus-v2";
        const fs::path project = base / "desk_project" / "emma";  // outside the home, as on another disk
        fs::create_directories(project, ec);
        fs::create_directories(state, ec);
        CHECK_F(::chmod(home9.c_str(), 0700) == 0);
        CHECK_F(::chmod(state.c_str(), 0700) == 0);

        std::string prev_home;
        const bool had_home = cp::environment_value("HOME", prev_home);
        CHECK_F(::setenv("HOME", home9.c_str(), 1) == 0);
        struct RestoreHome {
            bool had;
            std::string val;
            ~RestoreHome() {
                if (had) (void)::setenv("HOME", val.c_str(), 1);
                else (void)::unsetenv("HOME");
            }
        } restore_home{had_home, prev_home};
        std::string wall_bin;
#if defined(__linux__)
        const fs::path self_exe = fs::read_symlink("/proc/self/exe", ec);
        if (const fs::path cand = self_exe.parent_path().parent_path() / "nexus-wall-exec"; !ec && fs::exists(cand, ec)) {
            wall_bin = cand.string();
        }
#endif
        engine::PlatformWallEnforcer enforcer(state.string(), wall_bin);
        const auto close_all = [](const std::vector<int>& fds) {
            for (int fd : fds) {
                if (fd >= 3) ::close(fd);
            }
        };
        bool all_start = true;
        for (const auto kind : {drv::Harness::Claude, drv::Harness::Codex, drv::Harness::Antigravity, drv::Harness::Grok,
                                drv::Harness::Muse}) {
            const std::string name(drv::harness_name(kind));
            const fs::path own = state / "harness" / name / "emma";
            const fs::path old = home9 / ".nexus" / "server" / "harness" / name / "emma";
            fs::create_directories(own, ec);
            CHECK_F(::chmod(own.c_str(), 0700) == 0);
            write_text_file(old / ".aws" / "config", "OLD\n");
            drv::SessionConfig dc;
            dc.session_id = "desk-" + name;
            dc.ai_name = "emma";
            dc.harness = kind;
            dc.account_home = own.string();
            dc.project_dir = project.string();
            drv::HarnessLaunchOptions lo;
            lo.wall.admin = false;
            if (drv::uses_project_shell(kind)) {
                const fs::path room = own / "room";
                for (const fs::path& d : {room, own / "tmp"}) {
                    fs::create_directories(d, ec);
                    CHECK_F(::chmod(d.c_str(), 0700) == 0);
                }
                lo.wall.cwd = fs::canonical(room).string();
            }
            const auto start = [&](const char* what) {
                std::vector<std::string> argv = {"/bin/echo", "driver-ok"};
                std::vector<int> fds;
                const auto st = enforcer.wrap_driver(dc, lo, argv, fds);
                close_all(fds);
                if (!st.is_ok()) std::fprintf(stderr, "9 %s, %s: %s\n", name.c_str(), what, st.message().c_str());
                return st.is_ok();
            };
            all_start = start("start") && all_start;

            const fs::path stage = own / "login-stage";
            fs::create_directories(stage, ec);
            CHECK_F(::chmod(stage.c_str(), 0700) == 0);
            engine::PlatformWallEnforcer::LoginWall login;
            login.seat_name = "emma";
            login.harness = kind;
            login.account = "fixture";
            login.account_home = own.string();
            login.stage = stage.string();
            std::vector<std::string> login_argv = {"/bin/echo", "login-ok"};
            std::vector<int> login_fds;
            const auto signed_in = enforcer.wrap_login(login, login_argv, login_fds);
            close_all(login_fds);
            if (!signed_in.is_ok()) std::fprintf(stderr, "9 %s, sign-in: %s\n", name.c_str(), signed_in.message().c_str());
            all_start = signed_in.is_ok() && all_start;
            fs::remove_all(stage, ec);

            // The floor stays: its own home that holds such a place does not start.
            fs::create_directories(own / ".aws", ec);
            std::fprintf(stderr, "9 %s: one refusal is expected here\n", name.c_str());
            CHECK_F(!start("a credential place in its own home"));
            fs::remove_all(own / ".aws", ec);
        }

        CHECK_F(all_start);

        // A second account of the AI's has a home of its own beside the first (drivers/rooms.h harness_home). Its driver,
        // run in its real wall, works there, and reaches neither the first account's login, nor a third's, nor another
        // AI's, nor what a sign-in is making beside it; nor does the first account's driver reach the second's.
        const auto run_walled = [&](const std::vector<std::string>& argv, const std::vector<int>& fds) {
            int out[2];
            CHECK_F(::pipe(out) == 0);
            const pid_t child = ::fork();
            if (child == 0) {
                ::dup2(out[1], 1);
                ::dup2(out[1], 2);
                (void)!::chdir("/");
                for (const int fd : fds) ::fcntl(fd, F_SETFD, 0);
                std::vector<char*> args;
                for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
                args.push_back(nullptr);
                ::execv(args[0], args.data());
                ::_exit(127);
            }
            ::close(out[1]);
            std::string text;
            char buf[512];
            for (ssize_t n; (n = ::read(out[0], buf, sizeof buf)) > 0;) text.append(buf, static_cast<std::size_t>(n));
            ::close(out[0]);
            int status = 0;
            (void)::waitpid(child, &status, 0);
            return text;
        };
        for (const fs::path& at : {state, home9 / ".nexus"})
        for (const auto kind : {drv::Harness::Codex, drv::Harness::Antigravity, drv::Harness::Grok, drv::Harness::Muse}) {
            const std::string name(drv::harness_name(kind));
            CHECK_F(::chmod(at.c_str(), 0700) == 0);
            const engine::PlatformWallEnforcer wall(at.string(), wall_bin);
            const auto file = nexus::app::signin::vendor_login_file(name);      // where its program keeps its login
            CHECK_F(file.has_value());
            fs::path login_file;
            for (const auto& d : file->dirs) login_file /= d;
            login_file /= file->name;
            const fs::path first = drv::harness_home(at.string(), kind, "emma");
            const fs::path second = drv::harness_home(at.string(), kind, "emma", "spare");
            const fs::path beside = second.parent_path() / ".signin-spare";
            std::vector<fs::path> others = {first, drv::harness_home(at.string(), kind, "emma", "third"),
                                            drv::harness_home(at.string(), kind, "ada", "spare"), beside,
                                            drv::harness_home(at.string(), kind, "ada")};
            for (const fs::path& home : {others[0], others[1], others[2], others[3], others[4], second}) {
                write_text_file(home / login_file, "LOGIN\n", 0600);
                for (fs::path p = (home / login_file).parent_path(); p != at; p = p.parent_path()) CHECK_F(::chmod(p.c_str(), 0700) == 0);
            }
            const auto driver = [&](const fs::path& home, const std::string& account, std::vector<fs::path> kept) -> std::string {
                drv::SessionConfig dc;
                dc.session_id = "desk-" + name;
                dc.ai_name = "emma";
                dc.harness = kind;
                dc.account = account;
                dc.account_home = home.string();
                dc.project_dir = project.string();
                drv::HarnessLaunchOptions lo;
                lo.wall.admin = false;
                if (drv::uses_project_shell(kind)) {
                    for (const fs::path& d : {home / "room", home / "tmp"}) {
                        fs::create_directories(d, ec);
                        CHECK_F(::chmod(d.c_str(), 0700) == 0);
                    }
                    lo.wall.cwd = fs::canonical(home / "room").string();
                }
                std::vector<std::string> argv = {"/bin/sh", "-c",
                    "f=$1; shift; cat \"$1/$f\" || echo NO-LOGIN; echo x > \"$1/$f.mine\" && echo WROTE; shift; "
                    "for h in \"$@\"; do (cat \"$h/$f\") 2>/dev/null && echo \"READ $h\"; "
                    "(echo x > \"$h/$f.theirs\") 2>/dev/null && echo \"WROTE $h\"; done; exit 0", "_", login_file.string(), home.string()};
                for (const fs::path& k : kept) argv.push_back(k.string());
                std::vector<int> fds;
                const auto st = wall.wrap_driver(dc, lo, argv, fds);
                if (!st.is_ok()) return "refused: " + st.message();
                const std::string said = run_walled(argv, fds);
                close_all(fds);
                return said;
            };
            const std::string ran = driver(second, "spare", others);
            if (ran != "LOGIN\nWROTE\n") std::fprintf(stderr, "9 %s, second account: %s\n", name.c_str(), ran.c_str());
            CHECK_F(ran == "LOGIN\nWROTE\n");
            const std::string before = driver(first, "main", {second, others[1], others[2], beside, others[4]});
            if (before != "LOGIN\nWROTE\n") std::fprintf(stderr, "9 %s, first account: %s\n", name.c_str(), before.c_str());
            CHECK_F(before == "LOGIN\nWROTE\n");
            CHECK_F(driver(others[1], "spare", {}).rfind("refused: ", 0) == 0);      // another account's
            CHECK_F(driver(others[2], "spare", {}).rfind("refused: ", 0) == 0);      // another AI's
            CHECK_F(driver(second.parent_path(), "spare", {}).rfind("refused: ", 0) == 0);  // what holds them all

            // A sign-in to it runs beside it, as a seat of its own.
            const fs::path stage = beside / "stage-0123456789abcdef";
            fs::create_directories(stage, ec);
            CHECK_F(::chmod(stage.c_str(), 0700) == 0);
            engine::PlatformWallEnforcer::LoginWall login;
            login.seat_name = ".signin-spare";
            login.harness = kind;
            login.account = "spare";
            login.account_home = beside.string();
            login.stage = stage.string();
            std::vector<std::string> argv = {"/bin/sh", "-c",
                "echo x > \"$1/new\" && echo MADE; (cat \"$2\") 2>/dev/null && echo READ; exit 0", "_", stage.string(), (second / login_file).string()};
            std::vector<int> fds;
            const auto signs = wall.wrap_login(login, argv, fds);
            const std::string made = signs.is_ok() ? run_walled(argv, fds) : "refused: " + signs.message();
            close_all(fds);
            if (made != "MADE\n") std::fprintf(stderr, "9 %s, sign-in to the second account: %s\n", name.c_str(), made.c_str());
            CHECK_F(made == "MADE\n");
        }

        // All of the home kept out. With the server's state in it, it holds the AI's own home: a mistake in ais.json, so nothing
        // of the AI's is started, and the line says which entry and which directory. With the state outside it, as a
        // rehearsal's is, nothing of the AI's is in the home, and the home is closed whole.
        for (const fs::path& at : {state, base / "desk_state"}) {
            fs::create_directories(at, ec);
            CHECK_F(::chmod(at.c_str(), 0700) == 0);
            engine::PlatformWallEnforcer walls(at.string(), wall_bin);
            const fs::path agy = at / "harness" / "antigravity" / "emma";
            const fs::path answers = agy / ".gemini" / "antigravity-cli" / "brain" / "one";
            write_text_file(answers / "answer.txt", "ANSWER\n");
            const fs::path ways = at / "drivers" / "git-ways" / "emma.home";
            write_text_file(ways / "way.txt", "WAY\n");
            const fs::path helpers = base / "desk_helpers" / "bin";
            write_text_file(helpers / "nova-cairn", "#!/bin/sh\necho helper-ok\n", 0700);
            write_text_file(home9 / "other" / "notes.txt", "KEPT\n");
            write_text_file(home9 / ".ssh" / "id_ed25519", "KEPT\n");

            engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
            std::vector<std::string> configured, more_roots, kept_out = {home9.string()};
            bool kept_right = true;
            const auto says = [](const std::string& line, const fs::path& entry, const char* what) {
                const bool ok = line.find("The AI does not start: limit_keeps_out in ais.json names " + entry.string() + ",") == 0 &&
                                line.find(what) != std::string::npos;
                if (!ok) std::fprintf(stderr, "9 the line for %s: %s\n", entry.c_str(), line.c_str());
                return ok;
            };
            // A driver's start, or a look at the account's usage, which asks for the same wall.
            const auto driver_line = [&](const fs::path& out, const fs::path& memory, bool look) {
                drv::SessionConfig dc;
                dc.session_id = "desk-kept";
                dc.ai_name = "emma";
                dc.harness = drv::Harness::Claude;
                dc.account_home = (at / "harness" / "claude" / "emma").string();
                fs::create_directories(dc.account_home, ec);
                CHECK_F(::chmod(dc.account_home.c_str(), 0700) == 0);
                dc.project_dir = project.string();
                dc.memory_dir = memory.string();
                dc.keep_out = {out.string()};
                drv::HarnessLaunchOptions lo;
                lo.wall.admin = false;
                lo.look_only = look;
                std::vector<std::string> driver_argv = {"/bin/echo", "ok"};
                std::vector<int> driver_fds;
                const auto st = walls.wrap_driver(dc, lo, driver_argv, driver_fds);
                close_all(driver_fds);
                return st.is_ok() ? std::string("started") : st.message();
            };
            engine::WalledRunnerConfig wcfg;
            wcfg.state_dir = at.string();
            wcfg.wall_builder = &walls;
            wcfg.pinned_helper_dir = helpers.string();
            wcfg.seat_lookup = [&](std::string_view caller, engine::AsyncConnectionTag) -> std::optional<engine::WalledSeatConfig> {
                if (caller != "emma") return std::nullopt;
                engine::WalledSeatConfig sc;
                sc.seat_name = "emma";
                sc.session_id = "desk-antigravity";
                sc.account_home = agy.string();
                sc.rw_roots = {project.string()};
                sc.rw_roots.insert(sc.rw_roots.end(), more_roots.begin(), more_roots.end());
                sc.ro_roots = configured;
                sc.keep_out = kept_out;
                return sc;
            };
            engine::WalledProcessRunner runner(coord, wcfg);
            const auto conn9 = coord.open_connection(99);
            const auto run = [&](engine::WalledRunRequest req) {
                req.caller_ai = "emma";
                req.conn = conn9;
                req.untrusted_env = {};
                req.timeout_ms = 10000;
                std::optional<engine::WalledRunResult> res;
                const auto st = runner.submit(std::move(req), [&](engine::WalledRunResult r) { res = std::move(r); });
                if (!st.ok()) {
                    engine::WalledRunResult refused;
                    refused.ok = false;
                    refused.stderr_text = st.what;
                    return refused;
                }
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
                while (!res.has_value() && std::chrono::steady_clock::now() < end) {
                    (void)coord.drain_completions();
                    if (!res.has_value()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                CHECK_F(res.has_value());
                return *res;
            };
            const auto shell = [&] {
                engine::WalledRunRequest req;
                req.mode = engine::WalledRunMode::SeatWorkspace;
                req.own_command = true;
                req.working_directory = project.string();
                req.server_read_dirs = {ways.string(), helpers.string()};
                req.own_harness_reads = {answers.string()};
                req.argv = {"/bin/sh", "-c",
                            "cat \"$1\" \"$2\" && nova=$(\"$3\") && echo \"$nova\" && for f in \"$4\" \"$5\"; do "
                            "if cat \"$f\" >/dev/null 2>&1; then echo LEAK; exit 21; fi; done",
                            "_", (ways / "way.txt").string(), (answers / "answer.txt").string(), (helpers / "nova-cairn").string(),
                            (home9 / "other" / "notes.txt").string(), (home9 / ".ssh" / "id_ed25519").string()};
                return run(std::move(req));
            };
            std::fprintf(stderr, "9 the server's state in %s\n", at.c_str());
            engine::WalledRunRequest pinned;
            pinned.mode = engine::WalledRunMode::PinnedHelper;
            pinned.helper_name = "nova-cairn";
            if (at == state) {
                CHECK_F(says(shell().stderr_text, home9, "account's home"));
                CHECK_F(says(run(std::move(pinned)).stderr_text, home9, "account's home"));
                for (const bool look : {false, true}) CHECK_F(says(driver_line(home9, {}, look), home9, "account's home"));
                coord.shutdown();
                continue;
            }
            for (const bool look : {false, true}) CHECK_F(driver_line(home9, {}, look) == "started");
            const auto said = shell();
            if (!said.ok || said.exit_code != 0) std::fprintf(stderr, "9 shell: %s%s\n", said.stderr_text.c_str(), said.stdout_text.c_str());
            CHECK_F(said.ok && said.exit_code == 0);
            CHECK_F(said.stdout_text == "WAY\nANSWER\nhelper-ok\n");
            const auto helped = run(std::move(pinned));
            if (!helped.ok) std::fprintf(stderr, "9 helper: %s\n", helped.stderr_text.c_str());
            CHECK_F(helped.ok && helped.stdout_text == "helper-ok\n");
            configured = {(home9 / "other").string()};
            CHECK_F(!shell().ok);
            // No folder of an account's home is the AI's configuration's to give its shell.
            configured = {(state / "harness-accounts" / "codex" / "emma" / "spare" / ".codex").string()};
            kept_out.clear();
            CHECK_F(!shell().ok);
            kept_out = {home9.string()};
            configured.clear();
            // A place named to be read is never a credential's, nor the kept-out place itself.
            for (const fs::path& named : {home9 / ".ssh", home9}) {
                engine::SeatWallRequest direct;
                direct.seat_name = "emma";
                direct.account_home = agy.string();
                direct.rw_paths = {project.string()};
                direct.keep_out = {home9.string()};
                direct.ro_paths = {named.string()};
                std::vector<std::string> argv = {"/bin/echo", "no"}, env = {"PATH=/usr/bin:/bin"};
                std::vector<int> fds;
                CHECK_F(!walls.wrap_seat_argv(direct, argv, env, fds).ok());
                close_all(fds);
            }
            // The AI's memory in a kept-out place, or kept out itself, though all of it is inside the project.
            {
                const fs::path kept = project / "kept", memory = kept / "memory";
                fs::create_directories(memory, ec);
                for (const fs::path& out : {kept, memory}) {
                    for (const bool look : {false, true}) kept_right = says(driver_line(out, memory, look), out, "memory directory") && kept_right;
                    kept_out = {out.string()};
                    more_roots = {memory.string()};
                    engine::WalledRunRequest req;
                    req.mode = engine::WalledRunMode::SeatWorkspace;
                    req.own_command = true;
                    req.working_directory = project.string();
                    req.argv = {"/bin/echo", "ok"};
                    kept_right = says(run(std::move(req)).stderr_text, out, "directory to write in") && kept_right;
                    kept_out = {home9.string()};
                    more_roots.clear();
                }
                fs::remove_all(kept, ec);
            }
            // A folder named to be read does not open the kept-out place it is in, inside a directory the run may write.
            const fs::path second = base / "desk_second";
            for (const fs::path& in : {project, second}) {
                const fs::path kept = in / "kept", tool = kept / "tool";
                fs::create_directories(tool, ec);
                engine::SeatWallRequest direct;
                direct.seat_name = "emma";
                direct.account_home = agy.string();
                direct.rw_paths = {project.string(), second.string()};
                direct.keep_out = {kept.string()};
                direct.ro_paths = {tool.string()};
                std::vector<std::string> argv = {"/bin/echo", "no"}, env = {"PATH=/usr/bin:/bin"};
                std::vector<int> fds;
                const auto st = walls.wrap_seat_argv(direct, argv, env, fds);
                close_all(fds);
                if (st.ok()) std::fprintf(stderr, "9 a folder named to be read opens %s\n", kept.c_str());
                CHECK_F(!st.ok());
                fs::remove_all(kept, ec);
            }
            CHECK_F(kept_right);
            coord.shutdown();
        }
    }
}

#endif  // !defined(_WIN32)

}  // namespace

int main() {
#if !defined(_WIN32)
    run_functional_suite();
#endif
    std::printf("app_engine_walled_runner_functional_test: ALL PASSED\n");
    return 0;
}
