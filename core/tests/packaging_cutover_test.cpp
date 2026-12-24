// End-to-end packaging & `core install` cutover acceptance test in an isolated temp $HOME:
//   0) macOS `Nexus.app` single-bundle layout (`Info.plist`, `MacOS/Nexus` zero-Prax, `Resources/nexus.icns`) +
//      `codesign --verify --deep --strict` + `plutil -lint`, and Linux/cross-platform `nexus-core` + `application.{dylib,so,dll}`.
//   1) Fresh `nexus-core install` v2.0.0 -> places `boot`, `current`, ML-DSA-65 + Ed25519 signed `application.{dylib,so,dll}`
//      + `manifest.bin` under `$NEXUS_CORE_HOME/apps/<hash>/`, and `launchd`/`systemd` service descriptor pointing strictly
//      at `<root>/boot` (never inside `apps/` or `cores/`) -> `boot` starts `current` -> runs `application.{dylib,so,dll}` ->
//      writes first-start `good` mark -> promotes `fallback`.
//   2) Safety guard refusal when `NEXUS_SESSION`, `NEXUS_CONNECTION`, `NEXUS_CORE_HELD`, or `NEXUS_GIT_GRANT` is set.
//   3) Bad `nexus-core install` v2.0.1 (crashes before first-start `good` mark) -> `boot` refuses v2.0.1 (`cores/<v201>/refused`),
//      automatically falls back to `fallback` (v2.0.0), and runs `application.{dylib,so,dll}` cleanly.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if !defined(_WIN32)
#include <signal.h>
#include <unistd.h>
#endif
#if defined(__APPLE__) && !TARGET_OS_IPHONE
#include <libproc.h>
#endif

#include "boot/boot.h"
#include "check.h"
#include "crypto/pq_sign.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string trim_line(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

bool file_nonempty(const std::string& path) {
    std::uint64_t sz = 0;
    return platform::file_size(path, sz).ok() && sz > 0;
}

// Chunked read with no 4 MiB cap (so >4 MiB RelWithDebInfo DWARF binaries never false-negative).
bool file_has(const std::string& path, std::string& out) {
    out.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    char chunk[65536];
    while (in.good()) {
        in.read(chunk, sizeof chunk);
        const std::streamsize got = in.gcount();
        if (got > 0) out.append(chunk, static_cast<std::size_t>(got));
    }
    return !in.bad();
}

// Bounded streaming substring search carrying (needle.size() - 1) overlap across 64 KiB chunks.
[[maybe_unused]] bool file_contains(const std::string& path, const std::string& needle) {
    if (needle.empty()) return true;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    const std::size_t overlap = needle.size() - 1;
    std::string window;
    char chunk[65536];
    while (in.good()) {
        in.read(chunk, sizeof chunk);
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        window.append(chunk, static_cast<std::size_t>(got));
        if (window.find(needle) != std::string::npos) return true;
        if (window.size() > overlap) {
            window.erase(0, window.size() - overlap);
        }
    }
    return false;
}

std::vector<std::string> make_isolated_env(const std::string& temp_home, const std::string& core_home,
                                           const std::vector<std::pair<std::string, std::string>>& extra = {}) {
    std::vector<std::string> env;
    for (const std::string& entry : platform::environment_entries()) {
        const std::size_t eq = entry.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = entry.substr(0, eq);
        if (key == "HOME" || key == "USERPROFILE" || key == "XDG_CONFIG_HOME" || key.rfind("NEXUS_", 0) == 0) continue;
        env.push_back(entry);
    }
    env.push_back("HOME=" + temp_home);
    env.push_back("USERPROFILE=" + temp_home);
    env.push_back("XDG_CONFIG_HOME=" + temp_home + "/.config");
    env.push_back("NEXUS_CORE_HOME=" + core_home);
    env.push_back("NEXUS_CORE_HEADLESS=1");
    env.push_back("NEXUS_SILENT=1");  // no test plays a sound
    for (const auto& kv : extra) env.push_back(kv.first + "=" + kv.second);
    return env;
}

struct CmdResult {
    platform::ExitStatus status{};
    std::string out;
    std::string err;
};

CmdResult run_cmd(const std::vector<std::string>& argv, const std::vector<std::string>& env) {
    platform::Handle out_p, out_c, err_p, err_c;
    CHECK_OK(platform::local_pair(out_p, out_c));
    CHECK_OK(platform::local_pair(err_p, err_c));
    platform::SpawnOptions sp{};
    sp.argv = argv;
    sp.inherit_environment = false;
    sp.environment = env;
    sp.handles = {{1, out_c.get()}, {2, err_c.get()}};
    platform::Process proc;
    CHECK_OK(platform::Process::spawn(sp, proc));
    out_c.reset();
    err_c.reset();

    CmdResult res;
    auto drain = [](platform::Handle& h, std::string& dst) {
        char buf[1024];
        for (;;) {
            std::size_t got = 0;
            auto s = platform::read_some_timeout(h, buf, sizeof(buf), 5000, got);
            if (!s.ok() || got == 0) break;
            dst.append(buf, got);
        }
    };
    std::thread t_out([&]() { drain(out_p, res.out); });
    std::thread t_err([&]() { drain(err_p, res.err); });
    CHECK_OK(proc.wait(res.status));
    t_out.join();
    t_err.join();
    return res;
}

template <typename Pred>
bool wait_until_ms(int timeout_ms, Pred&& pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return pred();
}

// `boot` spawns `core run` in its own process group with a lifeline on stdin. Killing `boot_proc`
// closes the lifeline, after which `core run` tears down asynchronously and releases `/supervisor.lock`.
// Wait for every core lock to clear so subsequent `install` / `place-app` calls never race teardown.
// On POSIX, send SIGTERM (what launchd/systemd send) and wait ONLY for `boot` to exit:
// `boot` itself must gracefully stop and reap `core run` so every lock is already free on return.
bool stop_boot_graceful(platform::Process& boot_proc, const std::string& core_home) {
    platform::ExitStatus bex{};
    if (!boot_proc.running()) return true;
#if defined(_WIN32)
    (void)boot_proc.kill_group();
    const platform::Status ws = boot_proc.wait(bex);
    if (!ws.ok()) {
        std::fprintf(stderr, "stop_boot_graceful: wait failed (code=%d os_error=%d what='%s')\n",
                     static_cast<int>(ws.code), ws.os_error, ws.what.c_str());
        return false;
    }
    const bool drained = wait_until_ms(5000, [&]() {
        for (const char* lk : {"/boot.lock", "/service.lock", "/supervisor.lock"}) {
            bool held = false; std::int64_t pid = 0;
            if (!platform::read_lock_holder_pid(core_home + lk, held, pid).ok() || held) return false;
        }
        return true;
    });
    if (!drained) {
        std::fprintf(stderr, "stop_boot_graceful: locks still held after 5000ms on Windows\n");
    }
    return drained;
#else
    (void)core_home;
    const platform::Status ts = boot_proc.soft_terminate();
    if (!ts.ok()) {
        std::fprintf(stderr, "stop_boot_graceful: soft_terminate failed (code=%d os_error=%d what='%s')\n",
                     static_cast<int>(ts.code), ts.os_error, ts.what.c_str());
        (void)boot_proc.kill_group();
        (void)boot_proc.wait(bex);
        return false;
    }
    const platform::Status ws = boot_proc.wait(bex);
    if (!ws.ok() || bex.signaled || bex.code != 0) {
        std::fprintf(stderr,
                     "stop_boot_graceful: wait failed or non-zero exit (ws_ok=%d ws_code=%d os_error=%d what='%s' signaled=%d exit_code=%d)\n",
                     ws.ok() ? 1 : 0, static_cast<int>(ws.code), ws.os_error, ws.what.c_str(),
                     bex.signaled ? 1 : 0, bex.code);
        if (boot_proc.running()) {
            (void)boot_proc.kill_group();
            (void)boot_proc.wait(bex);
        }
        return false;
    }
    return true;
#endif
}

// A run's root is cutover-<pid>-<random> in the test's working directory, beside the lock <root>.lock, which the run
// holds from before it makes the root until it has removed it. Two runs that share the working directory (two ctest
// runs of one build tree, or a ctest --repeat) never share a root, an install, a service file or a cleanup, and the
// random part keeps them apart even when two PID namespaces give both runs one PID.
constexpr const char* run_prefix = "cutover-";
constexpr const char* run_lock_suffix = ".lock";

// Whether process `pid` runs a program inside `root`: its executable, as the kernel names it, is under that directory.
// The PID a lock file holds is text its holder wrote, in the holder's PID namespace; in another namespace (two
// containers sharing a build tree) the same number can be any process, ctest or the runner among them, and a PID can
// be reused. Every program a run leaves running (`boot`, `core run`, `core app ...`) was installed inside its root,
// so a process whose executable is elsewhere is never signalled. Where the kernel does not say (neither Linux nor
// macOS), no process is. (Windows signals nothing: see stop_dead_run_holders.)
#if !defined(_WIN32)
bool runs_program_inside(std::int64_t pid, const std::string& root) {
    std::string exe;
#if defined(__linux__)
    char buf[4096];
    const ssize_t n = ::readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), buf, sizeof buf);
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof buf) return false;
    exe.assign(buf, static_cast<std::size_t>(n));
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
    char buf[PROC_PIDPATHINFO_MAXSIZE];
    const int n = ::proc_pidpath(static_cast<int>(pid), buf, sizeof buf);
    if (n <= 0) return false;
    exe.assign(buf, static_cast<std::size_t>(n));
#else
    (void)pid;
    (void)root;
    return false;
#endif
    std::error_code ec;
    const std::string dir = fs::weakly_canonical(fs::path(root), ec).string() + "/";
    return !ec && exe.compare(0, dir.size(), dir) == 0;
}
#endif

// What a run killed part way left running: `boot` (its own process group, so it outlives the run on POSIX) and the
// `core run` it started, each holding one of the core's locks in the dead run's root. Each holder whose executable is
// inside the root (runs_program_inside) gets SIGTERM, which `boot` answers by stopping and reaping its `core run`,
// then SIGKILL if it still holds a lock after 10 s. When any holder is not, none is signalled and the root is left.
// Windows has nothing to stop: a run's job objects kill what it started when it dies.
bool stop_dead_run_holders(const std::string& root, const std::string& core_home) {
#if defined(_WIN32)
    (void)root;
    (void)core_home;
    return true;
#else
    std::vector<std::int64_t> live;
    auto holders = [&]() {
        live.clear();
        for (const char* lk : {"/boot.lock", "/service.lock", "/supervisor.lock"}) {
            bool held = false;
            std::int64_t pid = 0;
            if (!platform::read_lock_holder_pid(core_home + lk, held, pid).ok() || !held) continue;
            live.push_back(pid);
        }
        return live.empty();
    };
    if (holders()) return true;
    for (const int sig : {SIGTERM, SIGKILL}) {
        // Checked before every signal, not once: a holder may have exited and its PID been reused meanwhile.
        for (const std::int64_t pid : live) {
            if (pid <= 0 || !runs_program_inside(pid, root)) return false;
        }
        for (const std::int64_t pid : live) (void)::kill(static_cast<pid_t>(pid), sig);
        if (wait_until_ms(10000, holders)) return true;
    }
    return false;
#endif
}

// Removes the roots of runs that died part way (a crash, a SIGKILL, ctest's timeout). A root is a dead run's when its
// lock file holds a process id and the lock can be taken: the OS drops a run's lock when the run ends, however it
// ends, and leaves the id it wrote. A live run's lock is busy. A starting run's lock file is empty (try_acquire makes
// the file, then locks it, then writes the id), and so is one a run released (release empties it before unlocking):
// both are passed over, so a sweeper never takes the lock of a run between its open and its flock. Each removal is
// reported; one that cannot be finished is left, with its lock file and the id in it, for a later run.
void sweep_dead_runs(const fs::path& dir) {
    std::vector<std::string> entries;
    if (!platform::list_directory(dir.string(), entries).ok()) return;
    const std::string prefix = run_prefix, suffix = run_lock_suffix;
    for (const std::string& entry : entries) {
        if (entry.size() <= prefix.size() + suffix.size() || entry.compare(0, prefix.size(), prefix) != 0 ||
            entry.compare(entry.size() - suffix.size(), suffix.size(), suffix) != 0) {
            continue;
        }
        const fs::path lock_path = dir / entry;
        std::string holder_id;
        if (!platform::read_file(lock_path.string(), 64, holder_id).ok() || holder_id.empty()) continue;
        platform::Lock dead;
        if (!platform::Lock::try_acquire(lock_path.string(), dead).ok()) continue;
        const fs::path root = dir / entry.substr(0, entry.size() - suffix.size());
        // A root left for a later run keeps an id in its lock file: closing without release() leaves this sweeper's
        // own id there, as a sweeper that died here would.
        if (!stop_dead_run_holders(root.string(), (root / "home" / ".nexus" / "core").string())) {
            std::fprintf(stderr, "sweep: %s still has a lock holder that is not its own or that would not stop; left "
                         "for a later run\n", root.string().c_str());
            dead.abandon_for_test();
            continue;
        }
        const platform::Status rs = platform::remove_tree(root.string());
        if (!rs.ok()) {
            std::fprintf(stderr, "sweep: removing %s: %s; left for a later run\n", root.string().c_str(), rs.what.c_str());
            dead.abandon_for_test();
            continue;
        }
        dead.release();
        (void)platform::remove_file(lock_path.string());
        std::printf("sweep: removed %s, left by a run that died\n", root.string().c_str());
    }
}

std::string new_run_name() {
    unsigned char r[4] = {};
    CHECK_OK(platform::random_bytes(r, sizeof r));
    char hex[2 * sizeof r + 1] = {};
    for (std::size_t i = 0; i < sizeof r; ++i) std::snprintf(hex + 2 * i, 3, "%02x", static_cast<unsigned>(r[i]));
    return run_prefix + std::to_string(platform::current_process_id()) + "-" + hex;
}

}  // namespace

int main() {
    const fs::path here = fs::current_path();
    const std::string run_name = new_run_name();
    const fs::path work = here / run_name;
    const std::string run_lock_path = (here / (run_name + run_lock_suffix)).string();
    platform::Lock run_lock;
    if (const platform::Status ls = platform::Lock::try_acquire(run_lock_path, run_lock); !ls.ok()) {
        std::fprintf(stderr, "packaging_cutover_test: cannot hold %s (%s); not run unlocked\n", run_lock_path.c_str(),
                     ls.what.c_str());
        return 1;
    }
    sweep_dead_runs(here);
    const std::string temp_home = (work / "home").string();
    const std::string core_home = temp_home + "/.nexus/core";
    CHECK_OK(platform::durable_make_directory(work.string()));
    CHECK_OK(platform::durable_make_directory(temp_home));

    const std::string cli_bin = NEXUS_CORE_CLI_BIN;
    const std::string app_mod = NEXUS_APP_MODULE_BIN;
    const std::string bad_v201 = NEXUS_BAD_CORE_V201_BIN;
    std::string v200_exe = cli_bin;

    std::string tmp_bytes;
    CHECK(file_nonempty(cli_bin));
    CHECK(file_nonempty(app_mod));
    CHECK(file_nonempty(bad_v201));

#if defined(__APPLE__) && !TARGET_OS_IPHONE
    phase("0. macOS Nexus.app bundle layout, zero-Prax linkage & codesign --verify --deep --strict");
    const std::string bundle_dir = NEXUS_APP_BUNDLE_DIR;
    const std::string plist_path = bundle_dir + "/Contents/Info.plist";
    const std::string bundle_exe = bundle_dir + "/Contents/MacOS/Nexus";
    const std::string icns_path = bundle_dir + "/Contents/Resources/nexus.icns";

    std::string plist_text, icns_bytes;
    CHECK(file_has(plist_path, plist_text));
    CHECK(plist_text.find("<string>Nexus</string>") != std::string::npos);
    CHECK(plist_text.find("<string>com.robotgamedevelopers.nexus</string>") != std::string::npos);
    CHECK(plist_text.find("<string>nexus</string>") != std::string::npos);
    CHECK(plist_text.find("<string>APPL</string>") != std::string::npos);
    CHECK(file_has(icns_path, icns_bytes) && icns_bytes.size() > 1024);
    CHECK(file_nonempty(bundle_exe));

    const auto base_env = make_isolated_env(temp_home, core_home);
    CmdResult cs = run_cmd({"/usr/bin/codesign", "--verify", "--deep", "--strict", bundle_dir}, base_env);
    if (cs.status.signaled || cs.status.code != 0) {
        std::fprintf(stderr, "codesign verify failed: %s\n", cs.err.c_str());
    }
    CHECK(!cs.status.signaled && cs.status.code == 0);

    CmdResult pl = run_cmd({"/usr/bin/plutil", "-lint", plist_path}, base_env);
    CHECK(!pl.status.signaled && pl.status.code == 0);

    CmdResult ot = run_cmd({"/usr/bin/otool", "-L", bundle_exe}, base_env);
    CHECK(!ot.status.signaled && ot.status.code == 0);
    CHECK(ot.out.find("prax") == std::string::npos && ot.out.find("Prax") == std::string::npos);

    v200_exe = bundle_exe;
#endif

    phase("1. fresh `nexus-core install` v2.0.0 + ML-DSA-65 signed application.{dylib,so,dll} + service descriptor");
    const std::string seeds =
        "cutover-root:"
        "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
        "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";
    const auto clean_env = make_isolated_env(temp_home, core_home);

    std::string tk_line;
    CHECK(nexus::core::crypto::format_trusted_key_from_seeds(seeds, tk_line).ok());
    const std::string tk_file = temp_home + "/trusted_keys.pub";
    CHECK(nexus::core::platform::durable_replace(tk_file, tk_line.data(), tk_line.size()).ok());
    std::vector<std::string> install_args = {
        cli_bin, "install", "--executable", v200_exe, "--install-boot",
        "--trusted-keys", tk_file, "--app", app_mod, "--sign-seeds", seeds};
#if !defined(_WIN32)
    install_args.push_back("--write-service");
#endif
    CmdResult inst1 = run_cmd(install_args, clean_env);
    if (inst1.status.signaled || inst1.status.code != 0) {
        std::fprintf(stderr, "install v2.0.0 failed: %s\n", inst1.err.c_str());
    }
    CHECK(!inst1.status.signaled && inst1.status.code == 0);

#if defined(_WIN32)
    const std::string boot_exe = core_home + "/boot.exe";
#else
    const std::string boot_exe = core_home + "/boot";
#endif
    CHECK(file_nonempty(boot_exe));

    std::string cur_text;
    CHECK(file_has(core_home + "/current", cur_text));
    const std::string v200_id = trim_line(cur_text);
    CHECK(v200_id.size() == 16);
    CHECK(!file_has(core_home + "/fallback", tmp_bytes));

    // Verify placed ML-DSA-65 + Ed25519 signed application.{dylib,so,dll} + manifest.bin under $NEXUS_CORE_HOME/apps/<hash>/
    supervisor::FileRecordStore store(core_home);
    supervisor::SupervisorRecord srec;
    CHECK_OK(store.load(srec));
    const std::string app_hash = srec.last_good;
    CHECK(supervisor::valid_build_id(app_hash));
    CHECK(store.is_placed(app_hash));
    CHECK_OK(store.verify_placed_package(app_hash, supervisor::default_verifier()));

    std::string manifest_text;
    CHECK(file_has(core_home + "/apps/" + app_hash + "/manifest.bin", manifest_text));
    CHECK(manifest_text.find("NXAPP1\n") == 0);
    CHECK(manifest_text.find("hash " + app_hash + "\n") != std::string::npos);
    CHECK(manifest_text.find("signature NXSIG1 cutover-root ") != std::string::npos);
    CHECK(file_nonempty(core_home + "/apps/" + app_hash + "/" + supervisor::application_library_name()));

    // Verify service descriptor points strictly at <core_home>/boot, NEVER inside apps/ or cores/!
    std::string bad_svc;
    CHECK_REFUSED(boot::service_text(boot::Service::launchd, "/opt/nexus/apps/0123456789abcdef/Nexus", "/opt/nexus", bad_svc),
                  platform::Code::invalid);
    CHECK_REFUSED(boot::service_text(boot::Service::systemd, "/opt/nexus/cores/0123456789abcdef/core", "/opt/nexus", bad_svc),
                  platform::Code::invalid);
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    const std::string svc_file = temp_home + "/Library/LaunchAgents/com.robotgamedevelopers.nexus-core.plist";
    std::string svc_text;
    CHECK(file_has(svc_file, svc_text));
    CHECK(svc_text.find("<string>" + boot_exe + "</string>\n\t\t<string>boot</string>\n\t\t<string>" + core_home + "</string>") !=
          std::string::npos);
    CHECK(svc_text.find("/apps/") == std::string::npos && svc_text.find("/cores/") == std::string::npos);
    CmdResult svc_lint = run_cmd({"/usr/bin/plutil", "-lint", svc_file}, clean_env);
    CHECK(!svc_lint.status.signaled && svc_lint.status.code == 0);
#elif !defined(_WIN32)
    const std::string svc_file = temp_home + "/.config/systemd/user/nexus-core.service";
    std::string svc_text;
    CHECK(file_has(svc_file, svc_text));
    CHECK(svc_text.find("ExecStart=\"" + boot_exe + "\" boot \"" + core_home + "\"") != std::string::npos);
    CHECK(svc_text.find("/apps/") == std::string::npos && svc_text.find("/cores/") == std::string::npos);
#endif

    // Boot v2.0.0 via the placed `boot` launcher -> starts `current`, runs placed `application.{dylib,so,dll}`, writes `good` mark, promotes `fallback`!
    {
        platform::SpawnOptions bsp{};
        bsp.argv = {boot_exe, "boot", core_home};
        bsp.inherit_environment = false;
        bsp.environment = clean_env;
        for (int fd : {1, 2}) {
            auto h = platform::standard_handle(fd);
            if (h != platform::invalid_handle) bsp.handles.push_back({fd, h});
        }
        platform::Process boot_proc;
        CHECK_OK(platform::Process::spawn(bsp, boot_proc));

        const bool ready = wait_until_ms(10000, [&]() {
            std::string g, fb, r_srv, r_win;
            return file_has(core_home + "/cores/" + v200_id + "/good", g) && g == "good\n" &&
                   file_has(core_home + "/fallback", fb) && trim_line(fb) == v200_id &&
                   file_has(core_home + "/app_ran.server", r_srv) && trim_line(r_srv) == app_hash &&
                   file_has(core_home + "/app_ran.window", r_win) && trim_line(r_win) == app_hash;
        });
        CHECK(stop_boot_graceful(boot_proc, core_home));
        for (const char* lk : {"/boot.lock", "/service.lock", "/supervisor.lock"}) {
            bool h = false; std::int64_t pid = 0;
            CHECK_OK(platform::read_lock_holder_pid(core_home + lk, h, pid));
            CHECK(!h);
        }
        CHECK(ready);
    }

    phase("2. origin safety guard refuses `core install` when NEXUS_SESSION / child-of-nexus env is set");
    for (const auto& blocked : std::vector<std::pair<std::string, std::string>>{
             {"NEXUS_SESSION", "sess-live-01"},
             {"NEXUS_CONNECTION", "ssp-peer-01"},
             {"NEXUS_CORE_HELD", "1-1-heldtok"},
             {"NEXUS_GIT_GRANT", "1"}}) {
        CmdResult refused = run_cmd({cli_bin, "install", "--executable", bad_v201},
                                    make_isolated_env(temp_home, core_home, {blocked}));
        CHECK(!refused.status.signaled && refused.status.code == 1);
        CHECK(refused.err.find("core install refused") != std::string::npos);
        std::string still_cur;
        CHECK(file_has(core_home + "/current", still_cur) && trim_line(still_cur) == v200_id);
    }

    phase("3. bad `core install` v2.0.1 crashes before first-start mark -> `boot` falls back to v2.0.0 and records refusal");
    CHECK_OK(platform::remove_file(core_home + "/app_ran.server"));
    CHECK_OK(platform::remove_file(core_home + "/app_ran.window"));

    CmdResult inst2 = run_cmd({cli_bin, "install", "--executable", bad_v201}, clean_env);
    CHECK(!inst2.status.signaled && inst2.status.code == 0);

    std::string v201_cur, fb_before;
    CHECK(file_has(core_home + "/current", v201_cur));
    const std::string v201_id = trim_line(v201_cur);
    CHECK(v201_id.size() == 16 && v201_id != v200_id);
    CHECK(file_has(core_home + "/fallback", fb_before) && trim_line(fb_before) == v200_id);

    {
        platform::SpawnOptions bsp{};
        bsp.argv = {boot_exe, "boot", core_home};
        bsp.inherit_environment = false;
        bsp.environment = clean_env;
        for (int fd : {1, 2}) {
            auto h = platform::standard_handle(fd);
            if (h != platform::invalid_handle) bsp.handles.push_back({fd, h});
        }
        platform::Process boot_proc;
        CHECK_OK(platform::Process::spawn(bsp, boot_proc));

        const bool recovered = wait_until_ms(10000, [&]() {
            std::string ref_why, r_srv, r_win;
            return file_has(core_home + "/cores/" + v201_id + "/refused", ref_why) &&
                   ref_why.find("before its first-start-good mark") != std::string::npos &&
                   file_has(core_home + "/app_ran.server", r_srv) && trim_line(r_srv) == app_hash &&
                   file_has(core_home + "/app_ran.window", r_win) && trim_line(r_win) == app_hash;
        });
        CHECK(stop_boot_graceful(boot_proc, core_home));
        for (const char* lk : {"/boot.lock", "/service.lock", "/supervisor.lock"}) {
            bool h = false; std::int64_t pid = 0;
            CHECK_OK(platform::read_lock_holder_pid(core_home + lk, h, pid));
            CHECK(!h);
        }
        CHECK(recovered);
    }

    CHECK(!file_has(core_home + "/cores/" + v201_id + "/good", tmp_bytes));
    std::string fb_after;
    CHECK(file_has(core_home + "/fallback", fb_after) && trim_line(fb_after) == v200_id);

    // Verify standalone `nexus-core place-app` and `nexus-core service-config` CLI verbs + origin refusal!
    {
        const std::string svc_out = (work / "explicit-svc.conf").string();
#if defined(_WIN32)
        const std::string svc_root = "/opt/nexus-cutover", svc_boot = "/opt/nexus-cutover/boot.exe";
#else
        const std::string& svc_root = core_home, &svc_boot = boot_exe;
#endif
        CmdResult sc = run_cmd({cli_bin, "service-config", "--root", svc_root, "--output", svc_out}, clean_env);
        CHECK(!sc.status.signaled && sc.status.code == 0);
        std::string sc_text;
        CHECK(file_has(svc_out, sc_text) && sc_text.find(svc_boot) != std::string::npos);
        CHECK(sc_text.find("/apps/") == std::string::npos && sc_text.find("/cores/") == std::string::npos);

        CmdResult pa = run_cmd({cli_bin, "place-app", "--root", core_home, "--app", app_mod, "--sign-seeds", seeds}, clean_env);
        if (pa.status.signaled || pa.status.code != 0 || trim_line(pa.out) != app_hash) {
            std::fprintf(stderr, "place-app failed (sig=%d code=%d out='%s' err='%s')\n",
                         pa.status.signaled ? 1 : 0, pa.status.code, trim_line(pa.out).c_str(), pa.err.c_str());
        }
        CHECK(!pa.status.signaled && pa.status.code == 0 && trim_line(pa.out) == app_hash);

        CmdResult pa_ref = run_cmd({cli_bin, "place-app", "--root", core_home, "--app", app_mod, "--sign-seeds", seeds},
                                   make_isolated_env(temp_home, core_home, {{"NEXUS_AGENT", "emma"}}));
        CHECK(!pa_ref.status.signaled && pa_ref.status.code == 1);
    }

    // Verify `nexus-core status` & `nexus-core logs` report the refused v2.0.1 and healthy fallback v2.0.0 + last_good app!
    CmdResult st = run_cmd({cli_bin, "status", core_home}, clean_env);
    std::printf("%s%s", st.out.c_str(), st.err.c_str());
    CHECK(!st.status.signaled && st.status.code == 0);
    CHECK(st.out.find("boot.current=" + v201_id + " (refused)") != std::string::npos);
    CHECK(st.out.find("boot.fallback=" + v200_id + " (good)") != std::string::npos);
    CHECK(st.out.find("app.last_good=" + app_hash) != std::string::npos);

    CmdResult lg = run_cmd({cli_bin, "logs", core_home}, clean_env);
    CHECK(!lg.status.signaled && lg.status.code == 0);
    CHECK(lg.out.find("core_refused " + v201_id + ":") != std::string::npos);

    // Re-installing the already-refused bad v2.0.1 build is refused by `core install`!
    CmdResult re_bad = run_cmd({cli_bin, "install", "--executable", bad_v201}, clean_env);
    CHECK(!re_bad.status.signaled && re_bad.status.code == 1);

    // The lock goes only with the root: a root left behind keeps its lock file, so a later run's sweep removes it.
    const bool removed = wait_until_ms(2000, [&]() { return platform::remove_tree(work.string()).ok(); });
    CHECK(removed);
    if (removed) {
        run_lock.release();
        // On Windows a sweeper reading or holding the file open makes the delete fail; an empty file is never swept.
        (void)platform::remove_file(run_lock_path);
    }
    return check::finish("packaging_cutover_test");
}
