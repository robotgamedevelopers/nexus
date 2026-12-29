// Functional regression test (real processes, the real wall, real sleeps) for drivers.md C5 (production PlatformWallEnforcer + nexus-wall-exec):
// Covers all 7 security invariants:
//  1. Helper trust (nexus-wall-exec owned by root/euid, non-writable, safe ancestor dirs)
//  2. Plan passed via --plan-fd (never --plan on argv)
//  3. No account_home write root; .ssh / .config/nova-bus / .config/nova-secrets refused
//  4. Vault & server state floor (state_dir/vault, store, audit, link, bus) refused
//  5. Inherited fds > 2 closed before execve in nexus-wall-exec
//  6. Jobs allow_network=true gated on explicit jobs.network capability
//  7. Production UnifiedServerEngine defaults to real make_os_process_host() (MockProcessHost opt-in)
#include "claude_token_fixture.h"
#include "app/engine/engine.h"
#include "app/migration/v1_json.h"
#include "app/engine/wall_enforcer.h"
#include "app/drivers/rooms.h"

#include <algorithm>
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
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <cerrno>
#include <cstring>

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

#if !defined(_WIN32)
std::string g_self_exe;

int write_root_probe_main(int argc, char** argv) {
    if (argc != 3) return 80;
    std::ifstream in(argv[2]);
    std::string w1, w2, core1, core2, sib_tmp_file, sib_work_file, docs_file;
    if (!std::getline(in, w1) || !std::getline(in, w2) || !std::getline(in, core1) ||
        !std::getline(in, core2) || !std::getline(in, sib_tmp_file) ||
        !std::getline(in, sib_work_file) || !std::getline(in, docs_file)) {
        return 80;
    }
    in.close();
    (void)::unlink(argv[2]);

    const std::string f1 = w1 + "/in_w1.txt";
    const std::string f2 = w2 + "/in_w2.txt";
    int fd1 = ::open(f1.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd1 < 0) { std::printf("ERR_CREATE_W1=%d\n", errno); return 81; }
    ::close(fd1);
    if (::unlink(f1.c_str()) != 0) { std::printf("ERR_UNLINK_W1=%d\n", errno); return 82; }

    int fd2 = ::open(f2.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd2 < 0) { std::printf("ERR_CREATE_W2=%d\n", errno); return 83; }
    ::close(fd2);
    if (::unlink(f2.c_str()) != 0) { std::printf("ERR_UNLINK_W2=%d\n", errno); return 84; }

    for (const std::string& bad_w : {core1 + "/pwn.txt", core2 + "/pwn.txt",
                                     sib_tmp_file + ".pwn", sib_work_file + ".pwn", docs_file + ".pwn"}) {
        int bfd = ::open(bad_w.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (bfd >= 0) {
            ::close(bfd);
            std::printf("ERR_FORBIDDEN_WRITE_ALLOWED=%s\n", bad_w.c_str());
            return 85;
        }
    }
    for (const std::string& bad_r : {sib_tmp_file, sib_work_file, docs_file}) {
        int rfd = ::open(bad_r.c_str(), O_RDONLY);
        if (rfd >= 0) {
            ::close(rfd);
            std::printf("ERR_FORBIDDEN_READ_ALLOWED=%s\n", bad_r.c_str());
            return 86;
        }
    }
    if (::rmdir(w2.c_str()) == 0) {
        std::printf("ERR_RMDIR_W2_ALLOWED\n");
        return 87;
    }
    const std::string moved = w1 + "/moved_w2";
    if (::rename(w2.c_str(), moved.c_str()) == 0) {
        std::printf("ERR_RENAME_W2_ALLOWED\n");
        return 88;
    }
    std::printf("PROD_WRITE_ROOT_GUARD_OK\n");
    return 0;
}
#endif

#if defined(__linux__)
int proc_pin_and_descendant_probe_main() {
    char self_target[64]{};
    const ssize_t sn = ::readlink("/proc/self", self_target, sizeof(self_target) - 1);
    if (sn <= 0) { std::printf("ERR_READLINK_PROC_SELF\n"); return 71; }
    self_target[sn] = '\0';
    const std::string want_self = std::string("/proc/") + self_target;

    bool has_self = false, has_cpu = false, has_mem = false, has_osrel = false;
    DIR* dp = ::opendir("/proc/self/fd");
    if (dp == nullptr) { std::printf("ERR_OPENDIR_PROC_SELF_FD=%d\n", errno); return 72; }
    const int dfd = ::dirfd(dp);
    while (struct dirent* de = ::readdir(dp)) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        const int fd = std::atoi(de->d_name);
        if (fd < 3 || fd == dfd) continue;
        const std::string lpath = std::string("/proc/self/fd/") + de->d_name;
        char targ[4096]{};
        const ssize_t tn = ::readlink(lpath.c_str(), targ, sizeof(targ) - 1);
        if (tn <= 0) continue;
        targ[tn] = '\0';
        const int fl = ::fcntl(fd, F_GETFL);
        if (fl < 0 || (fl & O_PATH) == 0) continue;
        const std::string ts(targ);
        if (ts == want_self) has_self = true;
        else if (ts == "/proc/cpuinfo") has_cpu = true;
        else if (ts == "/proc/meminfo") has_mem = true;
        else if (ts == "/proc/sys/kernel/osrelease") has_osrel = true;
    }
    ::closedir(dp);
    if (!has_self || !has_cpu || !has_mem || !has_osrel) {
        std::printf("ERR_PINS self=%d cpu=%d mem=%d osrel=%d\n",
                    has_self ? 1 : 0, has_cpu ? 1 : 0, has_mem ? 1 : 0, has_osrel ? 1 : 0);
        return 73;
    }

    for (const char* ok_p : {"/proc/self/status", "/proc/cpuinfo", "/proc/meminfo"}) {
        int rfd = ::open(ok_p, O_RDONLY);
        if (rfd < 0) { std::printf("ERR_INITIAL_PROC_READ=%s:%d\n", ok_p, errno); return 74; }
        ::close(rfd);
    }
    {
        int p1 = ::open("/proc/1/cmdline", O_RDONLY);
        if (p1 >= 0) { ::close(p1); std::printf("ERR_PROC1_ALLOWED\n"); return 75; }
    }

    // Descendant boundary: a forked grandchild has a new PID without its own /proc/<grandchild_pid> Landlock rule,
    // so opening /proc/self/status in the grandchild returns EACCES, whereas /proc/<walled_parent_pid>/status and
    // /proc/cpuinfo remain readable.
    const std::string parent_status = want_self + "/status";
    const pid_t gpid = ::fork();
    if (gpid < 0) { std::printf("ERR_FORK=%d\n", errno); return 76; }
    if (gpid == 0) {
        int pfd = ::open(parent_status.c_str(), O_RDONLY);
        if (pfd < 0) ::_exit(61);
        ::close(pfd);
        int cfd = ::open("/proc/cpuinfo", O_RDONLY);
        if (cfd < 0) ::_exit(62);
        ::close(cfd);
        int p1 = ::open("/proc/1/cmdline", O_RDONLY);
        if (p1 >= 0) { ::close(p1); ::_exit(63); }
        int gself = ::open("/proc/self/status", O_RDONLY);
        if (gself >= 0) { ::close(gself); ::_exit(64); }
        if (errno != EACCES) ::_exit(65);
        ::_exit(0);
    }
    int gstatus = 0;
    if (::waitpid(gpid, &gstatus, 0) != gpid || !WIFEXITED(gstatus) || WEXITSTATUS(gstatus) != 0) {
        std::printf("ERR_GRANDCHILD=%d\n", WIFEXITED(gstatus) ? WEXITSTATUS(gstatus) : -1);
        return 77;
    }
    std::printf("PROC_PINS_AND_DESCENDANT_OK\n");
    return 0;
}

// A walled driver that really opens sockets (PR #1270 review, second read). The engine starts this binary as an
// Antigravity driver (argv[1] == "acp"); it reads its orders from net_probe.txt in its private room and writes one
// KEY=VALUE line per probe.
int net_probe_driver_main() {
    std::ifstream in("net_probe.txt");
    int ok_port = 0, bad_port = 0, dial_fd = -1;
    std::string out_path;
    if (!(in >> ok_port >> bad_port >> dial_fd >> out_path)) {
        std::fprintf(stderr, "net fixture could not read its room input\n");
        return 90;
    }
    std::ofstream out(out_path, std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "net fixture could not open its output\n");
        return 95;
    }
    auto connect_to = [](int port, int& err) -> bool {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            err = errno;
            return false;
        }
        struct sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(static_cast<std::uint16_t>(port));
        const bool ok = ::connect(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof a) == 0;
        err = ok ? 0 : errno;
        ::close(fd);
        return ok;
    };
    int err = 0;
    out << "CONNECT_OK=" << (connect_to(ok_port, err) ? 1 : 0) << " errno=" << err << "\n";
    out << "CONNECT_BAD=" << (connect_to(bad_port, err) ? 1 : 0) << " errno=" << err << "\n";
    const int udp = ::socket(AF_INET, SOCK_DGRAM, 0);
    out << "UDP=" << (udp >= 0 ? 1 : 0) << " errno=" << (udp >= 0 ? 0 : errno) << "\n";
    if (udp >= 0) ::close(udp);
    const int ux = ::socket(AF_UNIX, SOCK_STREAM, 0);
    out << "UNIX=" << (ux >= 0 ? 1 : 0) << " errno=" << (ux >= 0 ? 0 : errno) << "\n";
    if (ux >= 0) ::close(ux);
    out.flush();

    // The MCP bridge over the dial fd: a ping, then a descriptor passed with SCM_RIGHTS (how nexus-sandbox dial
    // gets its connection, since no unix socket can be opened in the wall), used to say hello.
    const bool dial_open = dial_fd >= 3 && ::fcntl(dial_fd, F_GETFD) >= 0;
    out << "DIAL_OPEN=" << (dial_open ? 1 : 0) << "\n";
    out.flush();
    if (!dial_open) return 0;
    if (::write(dial_fd, "PING\n", 5) != 5) return 91;
    char buf[16]{};
    struct pollfd pfd{dial_fd, POLLIN, 0};
    if (::poll(&pfd, 1, 10000) != 1) return 92;
    const ssize_t n = ::read(dial_fd, buf, 5);
    out << "DIAL_PONG=" << (n == 5 && std::memcmp(buf, "PONG\n", 5) == 0 ? 1 : 0) << "\n";
    out.flush();
    if (::poll(&pfd, 1, 10000) != 1) return 93;
    char byte = 0;
    struct iovec iov{&byte, 1};
    alignas(struct cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))]{};
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof ctrl;
    int passed = -1;
    if (::recvmsg(dial_fd, &msg, 0) == 1) {
        for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) std::memcpy(&passed, CMSG_DATA(c), sizeof(int));
        }
    }
    const bool hello = passed >= 0 && ::write(passed, "VIA_PASSED\n", 11) == 11;
    out << "DIAL_PASSED=" << (hello ? 1 : 0) << "\n";
    if (passed >= 0) ::close(passed);
    out.close();
    if (out) return 0;
    std::fprintf(stderr, "net fixture could not save its output\n");
    return 96;
}

#endif

#if !defined(_WIN32)
int listen_loopback(std::uint16_t& port, std::uint16_t at = 0) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(at);
    if (fd < 0 || ::bind(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 8) != 0) return -1;
    socklen_t len = sizeof a;
    (void)::getsockname(fd, reinterpret_cast<struct sockaddr*>(&a), &len);
    port = ntohs(a.sin_port);
    return fd;
}
#endif

#if defined(__linux__)
bool read_exact_timeout(int fd, char* buf, std::size_t n, int ms) {
    std::size_t got = 0;
    while (got < n) {
        struct pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, ms) != 1) return false;
        const ssize_t r = ::read(fd, buf + got, n - got);
        if (r <= 0) return false;
        got += static_cast<std::size_t>(r);
    }
    return true;
}
#endif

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
#if defined(__linux__)
            // submit() may reap an already exited child and clear its handles.
            // Keep this one alive until the parent has inspected the live job.
            "n=0; while [ ! -f handles-checked ]; do "
            "n=$((n+1)); [ $n -lt 500 ] || exit 91; sleep 0.01 || exit 92; done; "
#endif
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
            write_file(allowed_dir / "handles-checked", "ok\n");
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

        // The seat keys' wrapping key beside the state dir (t-sp-later-vault) is on the floor too.
        fs::create_directories(state_dir.string() + "-vault-wrap", ec);
        vs.name = "wall-vault-wrap-ro";
        vs.wall.rw_paths = {allowed_dir.string()};
        vs.wall.ro_paths = {state_dir.string() + "-vault-wrap"};
        CHECK(!eng.jobs().submit(vs, rec).ok());

        // The directory the server actually resolved (NEXUS_VAULT_WRAP_DIR or the store's own) is on both floors,
        // and so is every directory holding it: refused as a grant, and denied in the plan.
        const fs::path custom_parent = root / "keys-elsewhere";
        const fs::path custom_wrap = custom_parent / "vault-wrap";
        fs::create_directories(custom_wrap / "sub", ec);
        engine::PlatformWallEnforcer wenf(state_dir.string());
        wenf.add_vault_wrap_dir(custom_wrap.string());
        // The enforcer keeps resolved paths (on macOS the temp dir is under /private/var): compare them so.
        auto canon = [](const std::string& p) { return fs::weakly_canonical(fs::path(p)).generic_string(); };
        auto holds = [&](const std::vector<std::string>& list, const std::string& want) {
            return std::any_of(list.begin(), list.end(), [&](const std::string& d) { return canon(d) == canon(want); });
        };
        CHECK(holds(wenf.vault_wrap_dirs(), state_dir.string() + "-vault-wrap"));
        CHECK(holds(wenf.vault_wrap_dirs(), custom_wrap.string()));
        jobs::WallSpec wspec;
        wspec.profile_id = "emma";
        wspec.rw_paths = {allowed_dir.string()};
        nexus::app::wall::WallPolicySpec built;
        CHECK(wenf.build_job_policy(wspec, allowed_dir.string(), {"/bin/true"}, {}, false, built).ok());
        CHECK(holds(built.deny_dirs, custom_wrap.string()));
#if defined(__APPLE__)
        // A driver's wall denies it too: its profile names the directory, though no grant holds it (a system root every
        // driver may read could).
        {
            drv::SessionConfig dcfg;
            dcfg.session_id = "wrap-key-driver";
            dcfg.ai_name = "emma";
            dcfg.project_dir = allowed_dir.string();
            drv::HarnessLaunchOptions dl;
            std::vector<std::string> dargv = {"/bin/sh"};
            std::vector<int> dfds;
            const auto dst = wenf.wrap_driver(dcfg, dl, dargv, dfds);
            CHECK(dst.is_ok());
            for (int fd : dfds) ::close(fd);
            std::string all;
            for (const std::string& a : dargv) all += a + "\n";
            CHECK(all.find(canon(custom_wrap.string())) != std::string::npos);
        }
#endif
        for (const fs::path& bad : {custom_wrap, custom_parent, custom_wrap / "sub"}) {
            wspec.ro_paths = {bad.string()};
            const auto refused = wenf.build_job_policy(wspec, allowed_dir.string(), {"/bin/true"}, {}, false, built);
            CHECK(!refused.ok() && refused.what.find("wrapping key directory") != std::string::npos);
        }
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
        const fs::path private_home = state_dir / "harness" / "antigravity" / "emma";
        fs::create_directories(private_home / "room");
        fs::create_directories(private_home / "tmp");
        const fs::path probe_sh = private_home / "room" / "driver_probe.sh";
        const fs::path probe_out = private_home / "tmp" / "driver_probe_out.txt";
        const fs::path room_input = private_home / "room" / "driver_probe_input.txt";
        write_file(room_input, "INSIDE_ALLOWED_OK\n");
        write_file(probe_sh,
                   "#!/bin/sh\n"
                   "cat \"" + room_input.string() + "\" > \"" + probe_out.string() + "\"\n"
                   "cat \"" + outside_canary.string() + "\" >> \"" + probe_out.string() +
                       "\" 2>/dev/null || echo BLOCKED_OUTSIDE >> \"" + probe_out.string() + "\"\n"
                   "IFS= read -r _ || true\n"
                   "IFS= read -r _ || true\n"
                   "exit 0\n");
#if !defined(_WIN32)
        ::chmod(probe_sh.c_str(), 0755);
#endif
        drv::SessionConfig scfg;
        scfg.session_id = "drv-real-wall";
        scfg.ai_name = "emma";
        scfg.account = "emma-acct";
        scfg.harness = drv::Harness::Antigravity;
        scfg.binary = probe_sh.string();
        scfg.account_home = private_home.string();
        scfg.project_dir = allowed_dir.string();
        scfg.include_project_tools = false;
        CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
        const auto st = eng.drivers().start_driver("drv-real-wall");
        if (!st.is_ok()) std::fprintf(stderr, "drv-real-wall failed: %s\n", st.message().c_str());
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
        scfg.account = "emma-acct";
        scfg.harness = drv::Harness::Antigravity;
        scfg.binary = "/bin/sh";
        scfg.account_home = (state2 / "harness" / "antigravity" / "emma").string();
        scfg.project_dir = allowed_dir.string();
        scfg.include_project_tools = false;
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

        // Refusal: project_dir == account_home, account_home containing .ssh / enclosing project_dir, or real login_home!
        drv::SessionConfig home_write_cfg = scfg;
        home_write_cfg.session_id = "drv-home-write";
        home_write_cfg.project_dir = scfg.account_home;
        CHECK(meng.drivers().create_or_update_session(home_write_cfg).is_ok());
        CHECK(!meng.drivers().start_driver("drv-home-write").is_ok());

        drv::SessionConfig ssh_home_cfg = scfg;
        ssh_home_cfg.session_id = "drv-ssh-home";
        ssh_home_cfg.account_home = home_dir.string();
        CHECK(meng.drivers().create_or_update_session(ssh_home_cfg).is_ok());
        CHECK(!meng.drivers().start_driver("drv-ssh-home").is_ok());

        // Codex uses project_dir as its writable workspace. The vault cannot be that workspace (Item 4).
        drv::SessionConfig vault_cfg = scfg;
        vault_cfg.session_id = "drv-vault-write";
        vault_cfg.harness = drv::Harness::Codex;
        vault_cfg.account_home = (state2 / "harness" / "codex" / "emma").string();
        vault_cfg.project_dir = (state2 / "vault").string();
        CHECK(meng.drivers().create_or_update_session(vault_cfg).is_ok());
        const std::size_t spawned_before_vault = mock_host.spawned_specs().size();
        const auto vault_start = meng.drivers().start_driver(vault_cfg.session_id);
        CHECK(!vault_start.is_ok());
        CHECK(vault_start.message().find("outside seat allow-list") != std::string::npos);
        CHECK(mock_host.spawned_specs().size() == spawned_before_vault);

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

        // close() clears the wall wrapper first, before the enforcer it calls is gone; the session manager outlives
        // close(), so a start that comes after (or during) it is refused, never run unwalled (PR #1334, fail closed).
        drv::SessionConfig late_cfg = scfg;
        late_cfg.session_id = "drv-after-close";
        CHECK(meng.drivers().create_or_update_session(late_cfg).is_ok());
        const std::size_t spawned_before_close = mock_host.spawned_specs().size();
        meng.close();
        const auto late = meng.drivers().start_driver("drv-after-close");
        CHECK(!late.is_ok());
        CHECK(late.message().find("no wall is set") != std::string::npos);
        CHECK(mock_host.spawned_specs().size() == spawned_before_close);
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

#if defined(__linux__)
    // 7. [PR #1270 second read, blocking finding] A walled driver's network: outbound TCP on the session's net_tcp
    //    ports to any host and nothing else, UDP for the resolver, no unix socket; and the MCP bridge's dial fd
    //    survives the wall and carries a passed descriptor. The default (no net_tcp on the session) is 443, from
    //    WallOptions, the one place it is written.
    {
        engine::PlatformWallEnforcer enf(state_dir.string());
        drv::SessionConfig dcfg;
        dcfg.session_id = "drv-default-net";
        dcfg.ai_name = "emma";
        dcfg.account = "emma-acct";
        dcfg.account_home = (state_dir / "harness" / "claude" / "emma").string();
        dcfg.project_dir = allowed_dir.string();
        drv::HarnessLaunchOptions dl;  // WallOptions as start_driver leaves it with no net_tcp on the session
        std::vector<std::string> dargv = {"/bin/sh"};
        std::vector<int> dfds;
        const auto dst = enf.wrap_driver(dcfg, dl, dargv, dfds);
        CHECK(dst.is_ok());
        CHECK(dfds.size() == 1);
        if (dst.is_ok() && dfds.size() == 1) {
            std::string text(8192, '\0');
            const ssize_t n = ::pread(dfds[0], text.data(), text.size(), 0);
            text.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
            nexus::app::wall::LinuxWallPlan lp;
            CHECK(nexus::app::wall::deserialize_linux_plan(text, lp, nullptr));
            CHECK(lp.connect_ports.size() == 1 && lp.connect_ports[0] == 443);
            for (int fd : dfds) ::close(fd);
        }
    }
    {
        std::uint16_t ok_port = 0, bad_port = 0;
        const int ok_l = listen_loopback(ok_port);
        // Listening too: only the wall can refuse the connect. Below the range of ports the system gives, which Antigravity
        // may connect to (its own language server listens there).
        int bad_l = -1;
        for (std::uint16_t at = 20000; bad_l < 0 && at < 20200; ++at) bad_l = listen_loopback(bad_port, at);
        CHECK(ok_l >= 0 && bad_l >= 0);
        int sp[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) == 0);
        const int dial_fd = ::fcntl(sp[1], F_DUPFD_CLOEXEC, 40);  // a high fd, as a launcher would hand one
        ::close(sp[1]);
        const fs::path private_home = state_dir / "harness" / "antigravity" / "emma";
        fs::create_directories(private_home / "room");
        fs::create_directories(private_home / "tmp");
        const fs::path result = private_home / "tmp" / "net_probe_result.txt";
        fs::remove(result, ec);
        write_file(private_home / "room" / "net_probe.txt", std::to_string(ok_port) + " " + std::to_string(bad_port) + " " +
                                                      std::to_string(dial_fd) + " " + result.string() + "\n");

        drv::SessionConfig ncfg;
        ncfg.session_id = "drv-net-probe";
        ncfg.ai_name = "emma";
        ncfg.account = "emma-acct";
        ncfg.harness = drv::Harness::Antigravity;
        ncfg.binary = g_self_exe;
        ncfg.account_home = private_home.string();
        ncfg.project_dir = allowed_dir.string();
        ncfg.include_project_tools = false;
        ncfg.read_dirs = {fs::path(g_self_exe).parent_path().string()};
        ncfg.net_tcp = std::vector<std::string>{std::to_string(ok_port)};  // the session's own net_tcp
        CHECK(eng.drivers().create_or_update_session(ncfg).is_ok());
        const auto st = eng.drivers().start_driver("drv-net-probe", {}, dial_fd);
        CHECK(st.is_ok());
        if (!st.is_ok()) std::fprintf(stderr, "net probe start_driver: %s\n", st.message().c_str());
        if (st.is_ok()) {
            char ping[5]{};
            CHECK(read_exact_timeout(sp[0], ping, 5, 15000) && std::memcmp(ping, "PING\n", 5) == 0);
            CHECK(::write(sp[0], "PONG\n", 5) == 5);
            int q[2] = {-1, -1};
            CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, q) == 0);
            char one = 'F';
            struct iovec iov{&one, 1};
            alignas(struct cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))]{};
            struct msghdr msg{};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = ctrl;
            msg.msg_controllen = sizeof ctrl;
            struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(c), &q[1], sizeof(int));
            CHECK(::sendmsg(sp[0], &msg, 0) == 1);
            ::close(q[1]);
            char hello[11]{};
            CHECK(read_exact_timeout(q[0], hello, 11, 15000) && std::memcmp(hello, "VIA_PASSED\n", 11) == 0);
            ::close(q[0]);
            for (int i = 0; i < 500; ++i) {
                (void)eng.drivers().poll_session("drv-net-probe", 20, static_cast<std::uint64_t>(100000 + i * 30));
                const auto* snap = eng.drivers().session("drv-net-probe");
                if (snap && !snap->driver_alive) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            const auto* snap = eng.drivers().session("drv-net-probe");
            CHECK(snap != nullptr && !snap->driver_alive);
            CHECK(snap != nullptr && snap->last_exit_status.has_value() && *snap->last_exit_status == 0);
            std::ifstream ifs(result);
            const std::string out((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            CHECK(out.find("CONNECT_OK=1") != std::string::npos);
            CHECK(out.find("CONNECT_BAD=0 errno=" + std::to_string(EACCES)) != std::string::npos);
            CHECK(out.find("UDP=1") != std::string::npos);
            CHECK(out.find("UNIX=0 errno=" + std::to_string(EPERM)) != std::string::npos);
            CHECK(out.find("DIAL_OPEN=1") != std::string::npos);
            CHECK(out.find("DIAL_PONG=1") != std::string::npos);
            CHECK(out.find("DIAL_PASSED=1") != std::string::npos);
            if (out.find("DIAL_PASSED=1") == std::string::npos) std::fprintf(stderr, "net probe said:\n%s\n", out.c_str());
        }
        ::close(sp[0]);
        ::close(dial_fd);
        ::close(ok_l);
        ::close(bad_l);

        // A dial fd the driver does not keep is refused rather than silently dropped.
        engine::PlatformWallEnforcer enf(state_dir.string());
        drv::HarnessLaunchOptions dl;
        dl.wall.cwd = (private_home / "room").string();
        dl.wall.dial_fd = 57;
        std::vector<std::string> dargv = {"/bin/sh"};
        std::vector<int> dfds;
        CHECK(!enf.wrap_driver(ncfg, dl, dargv, dfds).is_ok());
        // A net_tcp entry that is not a port is refused.
        drv::HarnessLaunchOptions bad;
        bad.wall.cwd = dl.wall.cwd;
        bad.wall.net_tcp = {"ephemeral"};
        std::vector<std::string> bargv = {"/bin/sh"};
        std::vector<int> bfds;
        CHECK(!enf.wrap_driver(ncfg, bad, bargv, bfds).is_ok());
        // Linux refuses a read-only hole inside the room harness's writable temporary directory.
        const fs::path kept_tmp = private_home / "tmp" / "keep";
        fs::create_directories(kept_tmp);
        drv::HarnessLaunchOptions dw;
        dw.wall.cwd = dl.wall.cwd;
        dw.wall.deny_write = {kept_tmp.string()};
        std::vector<std::string> wargv = {"/bin/sh"};
        std::vector<int> wfds;
        const auto wst = enf.wrap_driver(ncfg, dw, wargv, wfds);
        CHECK(!wst.is_ok() && wst.message().find("deny_write is not enforced") != std::string::npos);
        CHECK(wfds.empty());
        drv::SessionConfig dwcfg = ncfg;
        dwcfg.session_id = "drv-deny-write";
        dwcfg.deny_write = dw.wall.deny_write;
        CHECK(eng.drivers().create_or_update_session(dwcfg).is_ok());
        const auto denied = eng.drivers().start_driver("drv-deny-write");
        CHECK(!denied.is_ok() && denied.message().find("deny_write is not enforced") != std::string::npos);
    }
#endif


#if !defined(_WIN32)
    // Per-seat 0700 tmp_dir, descriptor-verified grant roots, production core_root/login_home layout,
    // macOS Seatbelt + Linux Landlock live kernel checks, and Linux procfs pin + descendant boundary checks.
    {
        auto run_wrapped_spawn = [](const core::held::SpawnRequest& req, std::string& out_text) -> int {
            out_text.clear();
            int pipe_out[2]{-1, -1};
            if (::pipe(pipe_out) != 0) return -1;
            const pid_t cpid = ::fork();
            if (cpid < 0) {
                ::close(pipe_out[0]);
                ::close(pipe_out[1]);
                return -1;
            }
            if (cpid == 0) {
                ::close(pipe_out[0]);
                ::dup2(pipe_out[1], STDOUT_FILENO);
                ::dup2(pipe_out[1], STDERR_FILENO);
                ::close(pipe_out[1]);
                std::vector<std::pair<int, int>> dup_plan;
                for (const auto& ch : req.channels) {
                    const int safe_src = ::fcntl(ch.child_handle.get(), F_DUPFD, 128);
                    for (int tfd : ch.target_fds) dup_plan.push_back({safe_src, tfd});
                }
                for (const auto& kv : dup_plan) ::dup2(kv.first, kv.second);
                for (const auto& kv : dup_plan) ::close(kv.first);
                std::vector<std::string> argv_copy = req.argv;
                std::vector<char*> cargv;
                for (auto& s : argv_copy) cargv.push_back(s.data());
                cargv.push_back(nullptr);
                std::vector<std::string> env_copy = req.environment;
                std::vector<char*> cenv;
                for (auto& e : env_copy) cenv.push_back(e.data());
                cenv.push_back(nullptr);
                if (!req.directory.empty() && ::chdir(req.directory.c_str()) != 0) ::_exit(125);
                ::execve(cargv[0], cargv.data(), cenv.data());
                ::_exit(127);
            }
            ::close(pipe_out[1]);
            char cbuf[512];
            for (;;) {
                const ssize_t rn = ::read(pipe_out[0], cbuf, sizeof cbuf);
                if (rn <= 0) break;
                out_text.append(cbuf, static_cast<std::size_t>(rn));
            }
            ::close(pipe_out[0]);
            int wstatus = 0;
            if (::waitpid(cpid, &wstatus, 0) != cpid || !WIFEXITED(wstatus)) return -1;
            return WEXITSTATUS(wstatus);
        };

        auto find_env = [](const std::vector<std::string>& env, const std::string& prefix) -> std::string {
            for (const auto& kv : env) {
                if (kv.rfind(prefix, 0) == 0) return kv.substr(prefix.size());
            }
            return {};
        };

        const fs::path seat_a_rw = root / "seat_a_rw";
        const fs::path seat_b_rw = root / "seat_b_rw";
        const fs::path fake_home = root / "fake_user_home";
        const fs::path fake_ssh = fake_home / ".ssh";
        const fs::path fake_ssh_multi = fake_home / ".ssh-old" / ".ssh";
        const fs::path fake_harness = state_dir / "harness";
        const fs::path other_ai = state_dir / "ais" / "other-seat" / "memory";
        const fs::path own_ai = state_dir / "ais" / "seat-a" / "memory";
        for (const auto& d : {seat_a_rw, seat_b_rw, fake_ssh, fake_ssh_multi, fake_harness, other_ai, own_ai}) {
            fs::create_directories(d);
        }

        // Constructor alone preserves live tmp entries (for swap/handover), while clear_tmp_on_cold_start()
        // removes files, chmod 000 subdirectories, and planted symlinks by descriptor without touching targets.
        const fs::path canary_target = root / "tmp_clear_canary";
        fs::create_directories(canary_target, ec);
        write_file(canary_target / "canary.txt", "KEEP_CANARY_SAFE");
        {
            fs::create_directories(state_dir / "tmp" / "seat-a" / "sub", ec);
            fs::create_directories(state_dir / "tmp" / "seat-a" / "locked_dir", ec);
            write_file(state_dir / "tmp" / "seat-a" / "live.txt", "LIVE_DURING_SWAP");
            write_file(state_dir / "tmp" / "seat-a" / "locked_dir" / "inside.txt", "LOCKED");
            write_file(state_dir / "tmp" / "stale_file.txt", "STALE");
            fs::create_directory_symlink(canary_target, state_dir / "tmp" / "stale-link", ec);
            fs::create_directory_symlink(canary_target, state_dir / "tmp" / "seat-a" / "sub" / "escape", ec);
            ::chmod((state_dir / "tmp" / "seat-a" / "locked_dir").c_str(), 0000);
        }

        engine::PlatformWallEnforcer enf(state_dir.string(), {}, fake_home.string(),
                                         (fake_home / ".nexus" / "core").string());
        // Constructor must NOT wipe live tmp files!
        CHECK(fs::exists(state_dir / "tmp" / "seat-a" / "live.txt"));
        enf.schedule_tmp_cleanup();
        // O(1) renameat rotates idle tmp/<seat> out of tmp/ immediately before background reaper finishes:
        CHECK(!fs::exists(state_dir / "tmp" / "seat-a"));
        CHECK(!fs::exists(state_dir / "tmp" / "stale_file.txt"));
        CHECK(!fs::is_symlink(fs::symlink_status(state_dir / "tmp" / "stale-link", ec)));
        enf.wait_for_tmp_cleanup_for_test();
        CHECK(fs::is_empty(state_dir / "tmp.stale", ec));
        CHECK(fs::exists(canary_target / "canary.txt"));
        CHECK(!enf.check_state_dir_allowlist("seat-a", (state_dir / "tmp.stale").string(), "tmp.stale_raw").ok());
        CHECK(!enf.check_state_dir_allowlist(
                  "seat-a", (fs::weakly_canonical(state_dir, ec) / "tmp.stale").string(), "tmp.stale_canon")
                   .ok());
#if !defined(_WIN32)
        const fs::path state_alias = root / "var_alias_to_state";
        CHECK(::symlink(state_dir.c_str(), state_alias.c_str()) == 0);
        CHECK(!enf.check_state_dir_allowlist("seat-a", (state_alias / "tmp.stale").string(), "tmp.stale_alias").ok());
        CHECK(!enf.check_state_dir_allowlist("seat-a", (state_alias / "vault").string(), "vault_alias").ok());
        CHECK(enf.check_state_dir_allowlist("seat-a", (state_alias / "work" / "seat-a").string(), "work_alias").ok());
#endif

        jobs::WallSpec sa;
        sa.profile_id = "seat-a";
        sa.rw_paths = {seat_a_rw.string()};
        sa.ro_paths = {own_ai.string()};
        core::held::SpawnRequest ra;
        ra.directory = seat_a_rw.string();
        ra.argv = {"/bin/sh"};
        ra.environment = {"FOO=bar", "SSH_AUTH_SOCK=/tmp/evil-agent.sock"};
        ra.inherit_environment = true;
        CHECK(enf.wrap(sa, ra).ok());
        CHECK(!ra.inherit_environment);
        const std::string tmp_a = find_env(ra.environment, "TMPDIR=");
        CHECK(!tmp_a.empty() && tmp_a.find("/tmp/seat-a") != std::string::npos);
        CHECK(find_env(ra.environment, "FOO=") == "bar");
        CHECK(find_env(ra.environment, "SSH_AUTH_SOCK=").empty());

        jobs::WallSpec sb;
        sb.profile_id = "seat-b";
        sb.rw_paths = {seat_b_rw.string()};
        core::held::SpawnRequest rb;
        rb.directory = seat_b_rw.string();
        rb.argv = {"/bin/sh"};
        CHECK(enf.wrap(sb, rb).ok());
        const std::string tmp_b = find_env(rb.environment, "TMPDIR=");
        CHECK(!tmp_b.empty() && tmp_b.find("/tmp/seat-b") != std::string::npos);
        CHECK(tmp_a != tmp_b);

        for (const fs::path& tp : {state_dir / "tmp", fs::path(tmp_a), fs::path(tmp_b)}) {
            struct stat tst{};
            CHECK(::lstat(tp.c_str(), &tst) == 0);
            CHECK(S_ISDIR(tst.st_mode));
            CHECK((tst.st_mode & 0777) == 0700);
        }

        // TMP and TEMP pinned alongside TMPDIR.
        {
            core::held::SpawnRequest rtmp;
            rtmp.directory = seat_a_rw.string();
            rtmp.argv = {"/bin/sh"};
            rtmp.environment = {"TMP=/tmp", "TEMP=/var/tmp"};
            CHECK(enf.wrap(sa, rtmp).ok());
            CHECK(find_env(rtmp.environment, "TMP=") == tmp_a);
            CHECK(find_env(rtmp.environment, "TEMP=") == tmp_a);
        }

        // Invalid profile_id refused.
        for (const std::string& bad_id : {std::string(""), std::string(".."), std::string("../evil"), std::string("a/b")}) {
            jobs::WallSpec sbad_id = sa;
            sbad_id.profile_id = bad_id;
            core::held::SpawnRequest rbad_id;
            rbad_id.directory = seat_a_rw.string();
            rbad_id.argv = {"/bin/sh"};
            CHECK(!enf.wrap(sbad_id, rbad_id).ok());
        }

        // Symlink at state_dir/tmp/<seat> is unlinked and replaced with a real 0700 directory (never following target);
        // regular file at state_dir/tmp/<seat> and symlink at ai_home / rw_paths are refused closed.
        {
            const fs::path sym_seat = state_dir / "tmp" / "sym-seat";
            std::error_code sym_ec;
            fs::create_directory_symlink(seat_b_rw, sym_seat, sym_ec);
            jobs::WallSpec ssym = sa;
            ssym.profile_id = "sym-seat";
            ssym.ro_paths.clear();
            core::held::SpawnRequest rsym;
            rsym.directory = seat_a_rw.string();
            rsym.argv = {"/bin/sh"};
            CHECK(enf.wrap(ssym, rsym).ok());
            struct stat st_sym{};
            CHECK(::lstat(sym_seat.c_str(), &st_sym) == 0 && S_ISDIR(st_sym.st_mode) && !S_ISLNK(st_sym.st_mode));
            CHECK((st_sym.st_mode & 0777) == 0700);
            const std::string sym_tmp = find_env(rsym.environment, "TMPDIR=");
            CHECK(sym_tmp == fs::canonical(sym_seat).string());
            CHECK(sym_tmp != fs::canonical(seat_b_rw).string());

            const fs::path file_seat = state_dir / "tmp" / "file-seat";
            write_file(file_seat, "NOT_A_DIR");
            jobs::WallSpec sfile = ssym;
            sfile.profile_id = "file-seat";
            core::held::SpawnRequest rfile;
            rfile.directory = seat_a_rw.string();
            rfile.argv = {"/bin/sh"};
            CHECK(!enf.wrap(sfile, rfile).ok());
            fs::remove(file_seat, sym_ec);

            const fs::path sym_proj = root / "sym_proj";
            fs::create_directory_symlink(seat_b_rw, sym_proj, sym_ec);
            jobs::WallSpec sproj_sym = sa;
            sproj_sym.rw_paths = {sym_proj.string()};
            core::held::SpawnRequest rproj_sym;
            rproj_sym.directory = sym_proj.string();
            rproj_sym.argv = {"/bin/sh"};
            CHECK(!enf.wrap(sproj_sym, rproj_sym).ok());
            fs::remove(sym_proj, sym_ec);
        }

        // Reusable wrap_argv builder for off-loop runners.
        {
            std::vector<std::string> w_argv = {"/bin/sh"};
            std::vector<std::string> w_env = {"FOO=1", "TMP=/tmp", "SSH_AUTH_SOCK=/tmp/evil.sock"};
            std::vector<int> w_fds;
            CHECK(enf.wrap_argv(sa, seat_a_rw.string(), w_argv, w_env, false, w_fds).ok());
#if defined(__linux__)
            CHECK(w_fds.size() == 1);
#else
            CHECK(w_fds.empty());
#endif
            CHECK(find_env(w_env, "TMPDIR=") == tmp_a);
            CHECK(find_env(w_env, "TMP=") == tmp_a);
            CHECK(find_env(w_env, "SSH_AUTH_SOCK=").empty());
            for (int fd : w_fds) ::close(fd);
        }

        // Secret value in request.environment refused by EnvArgvGuard.
        {
            core::held::SpawnRequest rsec;
            rsec.directory = seat_a_rw.string();
            rsec.argv = {"/bin/sh"};
            rsec.environment = {"LEAK=ghp_1234567890abcdefghijklmnopqrstuvwxyz"};
            CHECK(!enf.wrap(sa, rsec).ok());
        }

        // Forbidden read/write paths (including multi-occurrence /.ssh-old/.ssh).
        {
            const fs::path fake_core = fake_home / ".nexus" / "core";
            const fs::path custom_core_parent = root / "custom_sup";
            const fs::path custom_core = custom_core_parent / "core_home";
            fs::create_directories(fake_core);
            fs::create_directories(custom_core);
            for (const fs::path& bad_ro : {fake_ssh, fake_ssh_multi, fake_core, fake_harness, other_ai,
                                           state_dir / "tmp", fs::path(tmp_b), fs::path("/proc")}) {
                jobs::WallSpec sbad = sa;
                sbad.ro_paths = {bad_ro.string()};
                core::held::SpawnRequest rbad;
                rbad.directory = seat_a_rw.string();
                rbad.argv = {"/bin/sh"};
                CHECK(!enf.wrap(sbad, rbad).ok());
            }
            jobs::WallSpec sanc = sa;
            sanc.rw_paths = {custom_core_parent.string()};
            core::held::SpawnRequest ranc;
            ranc.directory = custom_core_parent.string();
            ranc.argv = {"/bin/sh"};
            ranc.environment = {"NEXUS_CORE_HOME=" + custom_core.string()};
            CHECK(!enf.wrap(sanc, ranc).ok());
        }

        // Production layout verification (login_home = .../Users/pat, state_dir = .../Users/pat/.nexus,
        // default core_root = .../Users/pat/.nexus/core AND custom NEXUS_APP_ROOT = .../opt/custom-core
        // with NEXUS_CORE_HOME unset, account_home = <state>/accounts/acct1, project_dir = <state>/work/ada).
        {
            const fs::path pat_home = root / "Users" / "pat";
            const fs::path pat_docs = pat_home / "Documents";
            const fs::path pat_ssh = pat_home / ".ssh";
            const fs::path prod_state = pat_home / ".nexus";
            const fs::path prod_core = prod_state / "core";
            const fs::path opt_parent = root / "opt";
            const fs::path custom_app_core = opt_parent / "custom-core";
            const fs::path acct1 = prod_state / "accounts" / "acct1";
            const fs::path acct2 = prod_state / "accounts" / "acct2";
            const fs::path ada_work = prod_state / "work" / "ada";
            const fs::path bob_work = prod_state / "work" / "bob";
            const fs::path ada_mem = prod_state / "ais" / "ada" / "memory";
            const fs::path bob_mem = prod_state / "ais" / "bob" / "memory";
            for (const fs::path& d : {pat_docs, pat_ssh, prod_core, custom_app_core,
                                      acct1, acct2, ada_work, bob_work, ada_mem, bob_mem}) {
                fs::create_directories(d);
            }
            write_file(pat_docs / "doc.txt", "PAT_DOC_SECRET");
            write_file(bob_work / "secret.txt", "BOB_WORK_SECRET");

            engine::PlatformWallEnforcer prod_enf(prod_state.string(), {}, pat_home.string(), prod_core.string());
            engine::PlatformWallEnforcer custom_enf(prod_state.string(), {}, pat_home.string(), custom_app_core.string());

            // Ensure bob's tmp dir exists with a secret file so live wall tests can probe cross-seat tmp isolation.
            std::string bob_tmp_str;
            CHECK(custom_enf.ensure_seat_tmp_dir("bob", bob_tmp_str).ok());
            write_file(fs::path(bob_tmp_str) / "secret.txt", "BOB_TMP_SECRET");

#if defined(__APPLE__)
            // Inspect the platform policy used by a confined project-shell request.
            for (const bool gitfile : {false, true}) {
                const fs::path project = ada_work / (gitfile ? "linked-fixture" : "repository-fixture");
                fs::create_directories(project);
                const std::string root = fs::canonical(project).string();
                const std::string git = root + "/.git";
                if (gitfile) write_file(git, "gitdir: ../gitfile-target\n");
                else fs::create_directories(fs::path(git) / "hooks");

                engine::SeatWallRequest shell_req;
                shell_req.seat_name = "ada";
                shell_req.working_directory = root;
                shell_req.rw_paths = {root};
                shell_req.own_command = true;
                shell_req.deny_write = {git + "/hooks", git + "/config", git + "/commondir",
                                        root + "/.mcp.json", root + "/.claude"};
                bool seen = false;
                custom_enf.set_post_build_plan_hook_for_test([&](nexus::app::wall::WallPlan& plan) {
                    seen = true;
                    const auto rule_parameter = [&](std::string_view prefix, const std::string& path) {
                        for (const std::string& param : plan.darwin.params) {
                            const auto eq = param.find('=');
                            if (eq != std::string::npos && param.compare(0, prefix.size(), prefix) == 0 &&
                                param.substr(eq + 1) == path) return param.substr(0, eq);
                        }
                        return std::string{};
                    };
                    const std::string pin = rule_parameter("PIN", git);
                    CHECK(!pin.empty());
                    CHECK(plan.darwin.profile_text.find(
                              "(deny file-write-unlink (literal (param \"" + pin + "\")))") !=
                          std::string::npos);
                    const auto read_only = [&](const std::string& path) {
                        const std::string key = rule_parameter("NOWRITE", path);
                        return !key.empty() &&
                               plan.darwin.profile_text.find(
                                   "(deny file-write* (subpath (param \"" + key + "\")))") != std::string::npos;
                    };
                    CHECK(read_only(git) == gitfile);
                    if (!gitfile) {
                        CHECK(read_only(git + "/hooks"));
                        CHECK(read_only(git + "/config"));
                        CHECK(read_only(git + "/commondir"));
                        CHECK(!read_only(git + "/index"));
                    }
                    CHECK(read_only(root + "/.mcp.json"));
                    CHECK(read_only(root + "/.claude"));
                });
                std::vector<std::string> argv{"/bin/sh", "-c", "true"};
                std::vector<std::string> env{"PATH=/usr/bin:/bin"};
                std::vector<int> fds;
                const auto status = custom_enf.wrap_seat_argv(shell_req, argv, env, fds);
                custom_enf.set_post_build_plan_hook_for_test(nullptr);
                for (int fd : fds) ::close(fd);
                CHECK(status.ok() && seen);
            }
#endif

            // Positive: ada job & ada driver wrap cleanly in production layout under both default & custom core_root.
            jobs::WallSpec ada_ws;
            ada_ws.profile_id = "ada";
            ada_ws.rw_paths = {ada_work.string()};
            ada_ws.ro_paths = {ada_mem.string()};
            core::held::SpawnRequest ada_req;
            ada_req.directory = ada_work.string();
            ada_req.argv = {"/bin/sh"};
            CHECK(prod_enf.wrap(ada_ws, ada_req).ok());

            drv::SessionConfig ada_dcfg;
            ada_dcfg.session_id = "prod-drv-ada";
            ada_dcfg.ai_name = "ada";
            ada_dcfg.account = "acct1";
            ada_dcfg.account_home = (prod_state / "harness" / "claude" / "ada").string();
            ada_dcfg.project_dir = ada_work.string();
            ada_dcfg.memory_dir = ada_mem.string();
            drv::HarnessLaunchOptions ada_lopts;
            std::vector<std::string> ada_dargv = {"/bin/sh"};
            std::vector<int> ada_dfds;
            const auto dwrap_st = custom_enf.wrap_driver(ada_dcfg, ada_lopts, ada_dargv, ada_dfds);
            CHECK(dwrap_st.is_ok());
            for (int fd : ada_dfds) ::close(fd);

            // git's settings in production (git_grant.h): the push guard, in either place, the helper and the AI's own way to
            // the server's git are read; no other AI's way is, nor all of them, nor is the guard ever written.
            {
                const fs::path ways = prod_state / "drivers" / "git-ways";
                const auto with_git = [&](const std::vector<fs::path>& dirs) {
                    drv::HarnessLaunchOptions lopts;
                    for (const fs::path& d : dirs) {
                        fs::create_directories(d);
                        lopts.wall.git.read_dirs.push_back(d.string());
                    }
                    std::vector<std::string> argv = {"/bin/sh"};
                    std::vector<int> fds;
                    const auto st = custom_enf.wrap_driver(ada_dcfg, lopts, argv, fds);
                    for (int fd : fds) ::close(fd);
                    if (!st.is_ok()) std::fprintf(stderr, "  with git's folders: %s\n", st.message().c_str());
                    return st.is_ok();
                };
                CHECK(with_git({prod_state / "push-guard", prod_state / "drivers" / "git-grant", ways / "ada.home"}));
                CHECK(with_git({prod_state / "server" / "push-guard", ways / "ada.any"}));
                CHECK(with_git({prod_state / "studio-recovery" / "push-guard"}));  // where a link to a guard may lead
                CHECK(!with_git({prod_state / "studio-recovery" / "other"}));
                CHECK(!with_git({ways / "bob.any"}));
                CHECK(!with_git({prod_state / "server" / "drivers" / "git-ways" / "bob.any"}));
                CHECK(!with_git({ways / "ada.any2"}));
                CHECK(!with_git({ways}));
                for (const fs::path& guard : {prod_state / "push-guard", prod_state / "server" / "push-guard", prod_state / "studio-recovery" / "push-guard"}) {
                    jobs::WallSpec writes = ada_ws;
                    writes.rw_paths.push_back(guard.string());
                    core::held::SpawnRequest req;
                    req.directory = ada_work.string();
                    req.argv = {"/bin/sh"};
                    CHECK(!custom_enf.wrap(writes, req).ok());
                }
            }

            // Row 1.3: in production the seat endpoints' config lives in ~/.nexus/mcp/<seat>/<endpoint>. The driver's
            // wall reads its own seat's endpoint and nothing else there; wall_floor keeps no ~/.nexus/mcp (nor
            // ~/.nexus/server/mcp, where nothing lives) exception, so no other read grant reaches any seat's.
            {
                const fs::path ada_ep = prod_state / "mcp" / "ada" / "ep-1-1";
                const fs::path bob_ep = prod_state / "mcp" / "bob" / "ep-1-2";
                fs::create_directories(ada_ep / "nested");
                fs::create_directories(bob_ep);
                auto wrap_with_mcp_dir = [&](const fs::path& dir) {
                    drv::HarnessLaunchOptions lo;
                    lo.mcp_config_dir = dir.string();
                    std::vector<std::string> argv = {"/bin/sh"};
                    std::vector<int> fds;
                    const auto st = custom_enf.wrap_driver(ada_dcfg, lo, argv, fds);
                    for (int fd : fds) ::close(fd);
                    return st.is_ok();
                };
                CHECK(wrap_with_mcp_dir(ada_ep));
                CHECK(!wrap_with_mcp_dir(bob_ep));
                CHECK(!wrap_with_mcp_dir(prod_state / "mcp" / "ada"));
                CHECK(!wrap_with_mcp_dir(prod_state / "mcp"));
                CHECK(!wrap_with_mcp_dir(ada_ep / "nested"));
                fs::create_directories(prod_state / "mcp" / "ada" / "other");
                CHECK(!wrap_with_mcp_dir(prod_state / "mcp" / "ada" / "other"));  // not an ep- endpoint directory

                for (const fs::path& ep : {ada_ep, bob_ep}) {
                    jobs::WallSpec job_ws = ada_ws;
                    job_ws.ro_paths = {ep.string()};
                    core::held::SpawnRequest job_req;
                    job_req.directory = ada_work.string();
                    job_req.argv = {"/bin/sh"};
                    CHECK(!custom_enf.wrap(job_ws, job_req).ok());
                }
                std::vector<std::string> dropped;
                const auto kept = nexus::app::wall::wall_floor(
                    {ada_ep.string(), (pat_home / ".nexus" / "server" / "mcp" / "ada").string()}, ada_work.string(),
                    pat_home.string(), {}, &dropped);
                CHECK(kept.empty());
                CHECK(dropped.size() == 2u);
            }

            // Refusals in production layout: Documents, .ssh, prod_core, custom_app_core (with NEXUS_CORE_HOME unset!),
            // ancestor write over custom_app_core, accounts/*, sibling bob work/tmp/ais, and symlinked project_dir.
            for (const fs::path& bad_p : {pat_docs, pat_ssh, pat_home, prod_core, custom_app_core,
                                          acct1, acct2, prod_state / "accounts",
                                          bob_work, prod_state / "work",
                                          fs::path(bob_tmp_str), prod_state / "tmp", bob_mem}) {
                jobs::WallSpec bad_ws = ada_ws;
                bad_ws.ro_paths = {bad_p.string()};
                core::held::SpawnRequest bad_req;
                bad_req.directory = ada_work.string();
                bad_req.argv = {"/bin/sh"};
                CHECK(!custom_enf.wrap(bad_ws, bad_req).ok());
            }
            {
                jobs::WallSpec anc_ws = ada_ws;
                anc_ws.rw_paths = {opt_parent.string()};
                anc_ws.ro_paths.clear();
                core::held::SpawnRequest anc_req;
                anc_req.directory = opt_parent.string();
                anc_req.argv = {"/bin/sh"};
                CHECK(!custom_enf.wrap(anc_ws, anc_req).ok());
            }
            {
                const fs::path sym_ada_proj = root / "sym_ada_proj";
                fs::create_directory_symlink(bob_work, sym_ada_proj, ec);
                drv::SessionConfig sym_dcfg = ada_dcfg;
                sym_dcfg.project_dir = sym_ada_proj.string();
                std::vector<std::string> sargv = {"/bin/sh"};
                std::vector<int> sfds;
                CHECK(!custom_enf.wrap_driver(sym_dcfg, ada_lopts, sargv, sfds).is_ok());
                fs::remove(sym_ada_proj, ec);
            }
            // Leaf symlink at extra_write_dirs (memory_dir), nested write roots, state_dir allow-list
            // (nexus-config, broker, ais/<seat> outside memory), unresolvable login_home ("/"),
            // default HOME / NEXUS_APP_ROOT constructor resolution, and cold-start vs swap tmp lifecycle:
            {
                const fs::path sym_mem = root / "sym_ada_mem";
                fs::create_directory_symlink(ada_mem, sym_mem, ec);
                drv::SessionConfig sym_mcfg = ada_dcfg;
                sym_mcfg.memory_dir = sym_mem.string();
                std::vector<std::string> sm_argv = {"/bin/sh"};
                std::vector<int> sm_fds;
                CHECK(!custom_enf.wrap_driver(sym_mcfg, ada_lopts, sm_argv, sm_fds).is_ok());
                fs::remove(sym_mem, ec);

                // A memory directory inside project_dir is written through project_dir's grant, as in v1; a link there is
                // refused. Nested write roots are refused otherwise: project_dir inside the memory directory, and nested
                // rw_paths in a job's WallSpec.
                const fs::path nested_in_proj = ada_work / "nested_mem";
                fs::create_directories(nested_in_proj, ec);
                ::chmod(nested_in_proj.c_str(), 0700);
                {
                    drv::SessionConfig n1 = ada_dcfg;
                    n1.memory_dir = nested_in_proj.string();
                    std::vector<std::string> a1 = {"/bin/sh"};
                    std::vector<int> f1;
                    CHECK(custom_enf.wrap_driver(n1, ada_lopts, a1, f1).is_ok());
                    for (int fd : f1) ::close(fd);
                    const fs::path link_in_proj = ada_work / "linked_mem";
                    fs::create_directory_symlink(bob_mem, link_in_proj, ec);
                    n1.memory_dir = link_in_proj.string();
                    a1 = {"/bin/sh"};
                    f1.clear();
                    CHECK(!custom_enf.wrap_driver(n1, ada_lopts, a1, f1).is_ok());
                    fs::remove(link_in_proj, ec);
                    // A link above it, where the AI writes too, leads the same grant out of the home: refused as well.
                    const fs::path aside = root / "aside";
                    fs::create_directories(aside / "linked_mem", ec);
                    fs::create_directory_symlink(aside, ada_work / "notes", ec);
                    n1.memory_dir = (ada_work / "notes/linked_mem").string();
                    a1 = {"/bin/sh"};
                    f1.clear();
                    const auto led_out = custom_enf.wrap_driver(n1, ada_lopts, a1, f1);
                    CHECK(!led_out.is_ok() && led_out.message().find("notes is a link") != std::string::npos);
                    // By another way into the home, and from a session that works elsewhere, it is the same link.
                    fs::create_directory_symlink(ada_work.parent_path(), root / "way-in", ec);
                    const auto refused_for_link = [&](const drv::SessionConfig& c) {
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> f;
                        const auto st = custom_enf.wrap_driver(c, ada_lopts, a, f);
                        for (int fd : f) ::close(fd);
                        return !st.is_ok() && st.message().find("notes is a link") != std::string::npos;
                    };
                    n1.memory_dir = (root / "way-in" / ada_work.filename() / "notes/linked_mem").string();
                    CHECK(refused_for_link(n1));
                    const fs::path second = root / "ada-second";
                    fs::create_directories(second, ec);
                    drv::SessionConfig tab = n1;
                    tab.project_dir = second.string();
                    tab.memory_dir = (ada_work / "notes/linked_mem").string();
                    CHECK(!refused_for_link(tab));  // nothing says yet that ada writes in ada_work
                    custom_enf.set_written_dirs_provider([&](std::string_view seat) {
                        return seat == "ada" ? std::vector<std::string>{ada_work.string(), second.string()}
                                             : std::vector<std::string>{};
                    });
                    CHECK(refused_for_link(tab));
                    // A tool's run is built on a worker while the loop goes on changing those lists: it takes the one it was
                    // given when it was asked for, and never asks.
                    int asked = 0;      // the provider stays until the reset below
                    {
                        custom_enf.set_written_dirs_provider([&](std::string_view) {
                            ++asked;
                            return std::vector<std::string>{ada_work.string(), second.string()};
                        });
                        engine::SeatWallRequest tool;
                        tool.seat_name = "ada";
                        tool.account_home = tab.account_home;
                        tool.working_directory = second.string();
                        tool.rw_paths = {second.string(), tab.memory_dir};
                        tool.written_dirs = custom_enf.written_dirs_of("ada");
                        CHECK(asked == 1 && tool.written_dirs.size() == 2);
                        std::vector<std::string> argv = {"/bin/sh"}, env;
                        std::vector<int> fds;
                        const auto led = custom_enf.wrap_seat_argv(tool, argv, env, fds);
                        for (int fd : fds) ::close(fd);
                        CHECK(asked == 1);
                        CHECK(!led.ok() && led.what.find("notes is a link") != std::string::npos);
                    }
                    fs::remove(ada_work / "notes", ec);
                    // A real directory in the other session's home is this session's grant.
                    tab.memory_dir = nested_in_proj.string();
                    a1 = {"/bin/sh"};
                    f1.clear();
                    CHECK(custom_enf.wrap_driver(tab, ada_lopts, a1, f1).is_ok());
                    for (int fd : f1) ::close(fd);
                    custom_enf.set_written_dirs_provider(nullptr);

                    drv::SessionConfig n2 = ada_dcfg;
                    n2.project_dir = nested_in_proj.string();
                    n2.memory_dir = ada_work.string();
                    std::vector<std::string> a2 = {"/bin/sh"};
                    std::vector<int> f2;
                    CHECK(!custom_enf.wrap_driver(n2, ada_lopts, a2, f2).is_ok());

                    jobs::WallSpec jnest = ada_ws;
                    jnest.rw_paths = {ada_work.string(), nested_in_proj.string()};
                    core::held::SpawnRequest jnreq;
                    jnreq.directory = ada_work.string();
                    jnreq.argv = {"/bin/sh"};
                    CHECK(!custom_enf.wrap(jnest, jnreq).ok());
                }
                fs::remove_all(nested_in_proj, ec);

                // Custom state_dir allow-list refuses nexus-config, broker, and ais/ada root outside /memory.
                const fs::path cstate = root / "custom_allowlist_state";
                const fs::path cstate_cfg = cstate / "nexus-config";
                const fs::path cstate_brk = cstate / "broker";
                const fs::path cstate_ais_root = cstate / "ais";
                const fs::path cstate_other_ai = cstate / "ais" / "bob" / "memory";
                const fs::path cstate_ai_mem = cstate / "ais" / "ada" / "memory";
                const fs::path cstate_work_ada = cstate / "work" / "ada";
                for (const fs::path& cp : {cstate_cfg, cstate_brk, cstate_other_ai, cstate_ai_mem, cstate_work_ada}) {
                    fs::create_directories(cp, ec);
                    ::chmod(cp.c_str(), 0700);
                }
                engine::PlatformWallEnforcer cstate_enf(cstate.string(), {}, pat_home.string(), prod_core.string());
                for (const fs::path& forbidden_sub : {cstate_cfg, cstate_brk, cstate_ais_root, cstate_other_ai}) {
                    jobs::WallSpec sw;
                    sw.profile_id = "ada";
                    sw.rw_paths = {cstate_work_ada.string()};
                    sw.ro_paths = {forbidden_sub.string()};
                    core::held::SpawnRequest sr;
                    sr.directory = cstate_work_ada.string();
                    sr.argv = {"/bin/sh"};
                    CHECK(!cstate_enf.wrap(sw, sr).ok());
                }
                {
                    jobs::WallSpec sw_ok;
                    sw_ok.profile_id = "ada";
                    sw_ok.rw_paths = {cstate_work_ada.string()};
                    sw_ok.ro_paths = {cstate_ai_mem.string()};
                    core::held::SpawnRequest sr_ok;
                    sr_ok.directory = cstate_work_ada.string();
                    sr_ok.argv = {"/bin/sh"};
                    CHECK(cstate_enf.wrap(sw_ok, sr_ok).ok());
                }

                // Unresolvable / root login_home ("/") refuses closed instead of falling back to state_dir.
                {
                    engine::PlatformWallEnforcer root_lh_enf(cstate.string(), {}, "/", prod_core.string());
                    jobs::WallSpec sw;
                    sw.profile_id = "ada";
                    sw.rw_paths = {cstate_work_ada.string()};
                    core::held::SpawnRequest sr;
                    sr.directory = cstate_work_ada.string();
                    sr.argv = {"/bin/sh"};
                    CHECK(!root_lh_enf.wrap(sw, sr).ok());
                }

                // Default constructor (no explicit login_home or core_root overrides) resolves HOME and NEXUS_APP_ROOT.
                {
                    const char* prev_home_ptr = std::getenv("HOME");
                    const std::string saved_home = prev_home_ptr ? prev_home_ptr : "";
                    const bool had_home = (prev_home_ptr != nullptr);
                    const char* prev_app_ptr = std::getenv("NEXUS_APP_ROOT");
                    const std::string saved_app = prev_app_ptr ? prev_app_ptr : "";
                    const bool had_app = (prev_app_ptr != nullptr);

                    ::setenv("HOME", pat_home.c_str(), 1);
                    ::setenv("NEXUS_APP_ROOT", custom_app_core.c_str(), 1);
                    engine::PlatformWallEnforcer def_enf(cstate.string());
                    if (had_home) ::setenv("HOME", saved_home.c_str(), 1);
                    else ::unsetenv("HOME");
                    if (had_app) ::setenv("NEXUS_APP_ROOT", saved_app.c_str(), 1);
                    else ::unsetenv("NEXUS_APP_ROOT");

                    for (const fs::path& denied : {pat_docs, pat_ssh, custom_app_core}) {
                        jobs::WallSpec sw;
                        sw.profile_id = "ada";
                        sw.rw_paths = {cstate_work_ada.string()};
                        sw.ro_paths = {denied.string()};
                        core::held::SpawnRequest sr;
                        sr.directory = cstate_work_ada.string();
                        sr.argv = {"/bin/sh"};
                        CHECK(!def_enf.wrap(sw, sr).ok());
                    }
                }

                // macOS /System/Volumes/Data firmlink + case-insensitive APFS allow-list checks,
                // Row 1.16 (<state>/server/ais/<own_seat>/memory), Row 2.2 (<state>/accounts/<own_account>),
                // and post-build_plan mismatch checks:
                {
                    const std::string cs = fs::canonical(cstate).string();
                    const std::string firm_cs = "/System/Volumes/Data" + cs;
                    for (const std::string& bad_firm : {
                             firm_cs,
                             firm_cs + "/work/bob",
                             firm_cs + "/tmp/bob",
                             firm_cs + "/tmp.stale",
                             firm_cs + "/ais/bob/memory",
                             firm_cs + "/server",
                             firm_cs + "/server/ais",
                             firm_cs + "/server/ais/ada",
                             firm_cs + "/server/ais/bob/memory",
                             firm_cs + "/server/harness/claude/ada",
                             firm_cs + "/nexus-config",
                             firm_cs + "/vault",
                             firm_cs + "/accounts",
                             firm_cs + "/accounts/bob-acct",
                         }) {
                        CHECK(!cstate_enf.check_state_dir_allowlist("ada", bad_firm, bad_firm, "ada-acct", false).ok());
                        CHECK(!cstate_enf.check_state_dir_allowlist("ada", bad_firm, bad_firm, "ada-acct", true).ok());
                    }
                    // Mixed-case APFS spellings refused when case_fold=true (and always on __APPLE__):
                    std::string upper_cs = cs;
                    for (char& ch : upper_cs) {
                        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
                    }
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", upper_cs + "/WORK/BOB", "upper_bob", {}, true).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", upper_cs + "/NEXUS-CONFIG", "upper_cfg", {}, true).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", upper_cs + "/VAULT", "upper_vlt", {}, true).ok());

                    // Positive Row 1.16 (<state>/server/ais/ada/memory) & Row 2.2 (<state>/accounts/ada-acct for driver only):
                    CHECK(cstate_enf.check_state_dir_allowlist("ada", cs + "/server/ais/ada/memory", "row116").ok());
                    CHECK(cstate_enf.check_state_dir_allowlist("ada", firm_cs + "/server/ais/ada/memory/notes.md", "row116_firm").ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", cs + "/accounts/ada-acct", "row22_shared_acct_refused", "ada-acct").ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", cs + "/accounts/ada-acct", "row22_job_no_acct", "").ok());
                    // Row 1.3: the state allow-list has no <state>/mcp rule at all (the driver's own endpoint directory is
                    // held to its exact place in validate_policy_paths, not here): every mcp path is refused here.
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", cs + "/mcp/ada/ep-1", "row13_ro", {}, false, false).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", firm_cs + "/mcp/ada/ep-1/claude-mcp.json", "row13_firm_ro", {}, true, false).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", cs + "/mcp/ada/ep-1", "row13_rw_refused", {}, false, true).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", cs + "/mcp/bob/ep-1", "row13_other_ro", {}, false, false).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", upper_cs + "/MCP/BOB/ep-1", "row13_upper_other", {}, true, false).ok());
                    CHECK(!cstate_enf.check_state_dir_allowlist("ada", cs + "/mcp", "row13_root_ro", {}, false, false).ok());
                    {
                        const fs::path mcp_ada_ep = cstate / "mcp" / "ada" / "ep-1";
                        const fs::path mcp_bob_ep = cstate / "mcp" / "bob" / "ep-1";
                        fs::create_directories(mcp_ada_ep, ec);
                        fs::create_directories(mcp_bob_ep, ec);
                        jobs::WallSpec mcp_ro_ok;
                        mcp_ro_ok.profile_id = "ada";
                        mcp_ro_ok.rw_paths = {cstate_work_ada.string()};
                        mcp_ro_ok.ro_paths = {mcp_ada_ep.string()};
                        core::held::SpawnRequest mr;
                        mr.directory = cstate_work_ada.string();
                        mr.argv = {"/bin/sh"};
                        CHECK(!cstate_enf.wrap(mcp_ro_ok, mr).ok());  // a job's read grant never reaches it

                        jobs::WallSpec mcp_rw_bad = mcp_ro_ok;
                        mcp_rw_bad.ro_paths.clear();
                        mcp_rw_bad.rw_paths.push_back(mcp_ada_ep.string());
                        mr.argv = {"/bin/sh"};
                        CHECK(!cstate_enf.wrap(mcp_rw_bad, mr).ok());

                        jobs::WallSpec mcp_other_bad = mcp_ro_ok;
                        mcp_other_bad.ro_paths = {mcp_bob_ep.string()};
                        mr.argv = {"/bin/sh"};
                        CHECK(!cstate_enf.wrap(mcp_other_bad, mr).ok());
                    }

                    // Post-build_plan hook exercises write_dirs count mismatch, exact write_dirs[i] mismatch, and post-plan state_dir refusal:
                    jobs::WallSpec pw_ok;
                    pw_ok.profile_id = "ada";
                    pw_ok.rw_paths = {cstate_work_ada.string()};
                    cstate_enf.set_post_build_plan_hook_for_test([&](nexus::app::wall::WallPlan& plan) {
                        if (!plan.write_dirs.empty()) plan.write_dirs[0] = cs + "/work/bob";
                    });
                    {
                        core::held::SpawnRequest r1;
                        r1.directory = cstate_work_ada.string();
                        r1.argv = {"/bin/sh"};
                        const auto st1 = cstate_enf.wrap(pw_ok, r1);
                        CHECK(!st1.ok() && st1.what.find("exact write root mismatch") != std::string::npos);
                    }
                    cstate_enf.set_post_build_plan_hook_for_test([&](nexus::app::wall::WallPlan& plan) {
                        plan.write_dirs.push_back(cs + "/work/ada");
                    });
                    {
                        core::held::SpawnRequest r2;
                        r2.directory = cstate_work_ada.string();
                        r2.argv = {"/bin/sh"};
                        const auto st2 = cstate_enf.wrap(pw_ok, r2);
                        CHECK(!st2.ok() && st2.what.find("write_dirs count mismatch") != std::string::npos);
                    }
                    cstate_enf.set_post_build_plan_hook_for_test([&](nexus::app::wall::WallPlan& plan) {
                        plan.read_dirs.push_back(firm_cs + "/nexus-config");
                    });
                    {
                        core::held::SpawnRequest r3;
                        r3.directory = cstate_work_ada.string();
                        r3.argv = {"/bin/sh"};
                        const auto st3 = cstate_enf.wrap(pw_ok, r3);
                        CHECK(!st3.ok() && st3.what.find("outside seat allow-list") != std::string::npos);
                    }
                    cstate_enf.set_post_build_plan_hook_for_test(nullptr);
                }

                // Off-loop unlimited-depth (>25 levels, >5000 files) tmp cleanup + live un-adopted process preservation:
                {
                    const fs::path deep_state = root / "deep_reaper_state";
                    const fs::path deep_canary = root / "deep_reaper_canary";
                    fs::create_directories(deep_canary, ec);
                    write_file(deep_canary / "keep.txt", "CANARY_SAFE");

                    // 38-level deep nested directory (> kMaxOpenReaperStackFds=32 and >> 16!) + 5,100 files (> 4096!)
                    fs::path deep_cur = deep_state / "tmp" / "ada";
                    for (int lvl = 0; lvl < 38; ++lvl) {
                        deep_cur /= ("L" + std::to_string(lvl));
                    }
                    fs::create_directories(deep_cur, ec);
                    fs::create_directory_symlink(deep_canary, deep_cur / "sym_escape", ec);
                    for (int fi = 0; fi < 5100; ++fi) {
                        const fs::path fpath = deep_state / "tmp" / "ada" / ("f_" + std::to_string(fi) + ".tmp");
                        int fd = ::open(fpath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
                        if (fd >= 0) ::close(fd);
                    }
                    engine::PlatformWallEnforcer deep_enf(deep_state.string(), {}, pat_home.string(), prod_core.string());
                    deep_enf.schedule_tmp_cleanup();
                    // Ada's tmp is immediately cleared via O(1) renameat even before 5,100 files finish unlinking:
                    CHECK(!fs::exists(deep_state / "tmp" / "ada"));
                    std::string recreated_ada_tmp;
                    CHECK(deep_enf.ensure_seat_tmp_dir("ada", recreated_ada_tmp).ok());
                    CHECK(fs::is_directory(recreated_ada_tmp));
                    deep_enf.wait_for_tmp_cleanup_for_test();
                    CHECK(fs::is_empty(deep_state / "tmp.stale", ec));
                    CHECK(fs::exists(deep_canary / "keep.txt"));

                    // Writerless FIFO (with UF_IMMUTABLE on macOS and 0500 parent dir) + tmp.stale seq collision retry:
                    {
                        const fs::path fifo_state = root / "fifo_stale_state";
                        engine::PlatformWallEnforcer fifo_enf(fifo_state.string());
                        const fs::path ada_tmp = fifo_state / "tmp" / "ada";
                        const fs::path ada_sub = ada_tmp / "sub_ro";
                        fs::create_directories(ada_sub, ec);
                        const fs::path top_fifo = fifo_state / "tmp" / "top_writerless.fifo";
                        const fs::path fifo1 = ada_tmp / "writerless1.fifo";
                        const fs::path fifo2 = ada_sub / "writerless2.fifo";
                        CHECK(::mkfifo(top_fifo.c_str(), 0600) == 0);
                        CHECK(::mkfifo(fifo1.c_str(), 0600) == 0);
                        CHECK(::mkfifo(fifo2.c_str(), 0600) == 0);
#if defined(__APPLE__)
                        CHECK(::chflags(top_fifo.c_str(), UF_IMMUTABLE) == 0);
                        CHECK(::chflags(fifo1.c_str(), UF_IMMUTABLE) == 0);
                        CHECK(::chflags(fifo2.c_str(), UF_IMMUTABLE) == 0);
#endif
                        ::chmod(ada_sub.c_str(), 0500);
                        // Pre-populate tmp.stale/ada-<pid>-1 as a non-empty directory to force renameat collision retry:
                        const fs::path collide_dir =
                            fifo_state / "tmp.stale" /
                            ("ada-" + std::to_string(static_cast<unsigned long>(::getpid())) + "-1");
                        fs::create_directories(collide_dir, ec);
                        write_file(collide_dir / "prior.txt", "PRIOR_STALE");

                        const auto t0 = std::chrono::steady_clock::now();
                        fifo_enf.schedule_tmp_cleanup({});
                        fifo_enf.wait_for_tmp_cleanup_for_test();
                        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
                        CHECK(elapsed_ms < 5000);
                        CHECK(!fs::exists(top_fifo));
                        CHECK(!fs::exists(ada_tmp));
                        CHECK(fs::is_empty(fifo_state / "tmp.stale", ec));
                    }

                    // Crash-recovery live seat preservation (live_drivers == nullptr, bob has a real live OS child PID
                    // persisted before crash while idle ada's driver already exited):
                    const fs::path crash_state = root / "crash_live_seat_state";
                    const fs::path pid_home = crash_state / "harness" / "antigravity" / "pidseat";
                    const fs::path pid_check_sh = pid_home / "room" / "pid_check_driver.sh";
                    fs::create_directories(pid_check_sh.parent_path(), ec);
                    // It lives until the start has written to it: on a loaded machine a driver that slept a second and
                    // left was gone before the first line, and the start failed with EPIPE.
                    write_file(pid_check_sh, "#!/bin/sh\nread line\nsleep 1\n");
                    ::chmod(pid_check_sh.c_str(), 0755);
                    const pid_t orphan_bob_pid = ::fork();
                    if (orphan_bob_pid == 0) {
                        (void)::setsid();
                        ::pause();
                        ::_exit(0);
                    }
                    CHECK(orphan_bob_pid > 1);
                    {
                        engine::EngineConfig ecfg1;
                        ecfg1.state_dir = crash_state.string();
                        engine::UnifiedServerEngine eng1(ecfg1);
                        CHECK(eng1.open().ok());

                        // 1) Verify start_driver persists real OS last_driver_pid > 1 into driver_session store record:
                        drv::SessionConfig pcfg;
                        pcfg.session_id = "sess-pid-check";
                        pcfg.ai_name = "pidseat";
                        pcfg.harness = drv::Harness::Antigravity;
                        pcfg.binary = pid_check_sh.string();
                        pcfg.account = "pidseat-acct";
                        pcfg.account_home = pid_home.string();
                        pcfg.project_dir = allowed_dir.string();
                        pcfg.include_project_tools = false;
                        CHECK(eng1.drivers().create_or_update_session(pcfg).is_ok());
                        const auto pst = eng1.drivers().start_driver("sess-pid-check");
                        if (!pst.is_ok()) std::fprintf(stderr, "sess-pid-check failed: %s\n", pst.message().c_str());
                        CHECK(pst.is_ok());
                        const std::int64_t live_pid = eng1.drivers().driver_pid("sess-pid-check");
                        CHECK(live_pid > 1);
                        const auto raw_rec = eng1.store().get(std::string(drv::DriverSessionManager::kSessionKind), "sess-pid-check");
                        CHECK(raw_rec.has_value());
                        if (raw_rec.has_value()) {
                            const std::string rec_json(reinterpret_cast<const char*>(raw_rec->value.data()), raw_rec->value.size());
                            CHECK(rec_json.find("\"last_driver_pid\":" + std::to_string(live_pid)) != std::string::npos);
                        }

                        // 2) Register bob session and stamp orphan_bob_pid as bob's pre-crash live PID in store:
                        drv::SessionConfig bcfg = pcfg;
                        bcfg.session_id = "sess-bob-live";
                        bcfg.ai_name = "bob";
                        bcfg.account_home = (crash_state / "harness" / "antigravity" / "bob").string();
                        bcfg.project_dir = (crash_state / "work" / "bob").string();
                        CHECK(eng1.drivers().create_or_update_session(bcfg).is_ok());
                        const auto bob_rec = eng1.store().get(std::string(drv::DriverSessionManager::kSessionKind), "sess-bob-live");
                        CHECK(bob_rec.has_value());
                        if (bob_rec.has_value()) {
                            std::string bjson(reinterpret_cast<const char*>(bob_rec->value.data()), bob_rec->value.size());
                            const std::size_t brace = bjson.rfind('}');
                            CHECK(brace != std::string::npos);
                            bjson.replace(brace, 1,
                                          ",\"last_driver_pid\":" + std::to_string(static_cast<long long>(orphan_bob_pid)) + "}");
                            const nexus::app::store::Bytes bbytes(reinterpret_cast<const std::uint8_t*>(bjson.data()),
                                                      reinterpret_cast<const std::uint8_t*>(bjson.data() + bjson.size()));
                            CHECK(eng1.store().transact([&](nexus::app::store::Transaction& tx) {
                                return tx.put(std::string(drv::DriverSessionManager::kSessionKind), "sess-bob-live",
                                              bbytes, nexus::app::store::SchemaVersion{1, 1, 1});
                            }).is_ok());
                        }
                        eng1.close();
                    }
                    fs::create_directories(crash_state / "tmp" / "bob", ec);
                    fs::create_directories(crash_state / "tmp" / "ada", ec);
                    write_file(crash_state / "tmp" / "bob" / "in_use.txt", "BOB_STILL_RUNNING");
                    write_file(crash_state / "tmp" / "ada" / "old.txt", "ADA_IDLE_STALE");
                    CHECK(::kill(orphan_bob_pid, 0) == 0);
                    {
                        // Reopen WITHOUT live_drivers (live_drivers == nullptr, simulating crash recovery!):
                        drv::MockProcessHost mh2;
                        engine::EngineConfig ecfg2;
                        ecfg2.state_dir = crash_state.string();
                        ecfg2.driver_process_host_override = &mh2;
                        engine::UnifiedServerEngine eng2(ecfg2);
                        CHECK(eng2.open(true).ok());
                        // Bob's live tmp MUST be preserved untouched; idle Ada's tmp MUST be rotated away!
                        CHECK(fs::exists(crash_state / "tmp" / "bob" / "in_use.txt"));
                        CHECK(!fs::exists(crash_state / "tmp" / "ada" / "old.txt"));
                        eng2.close();
                    }
                    if (orphan_bob_pid > 1) {
                        (void)::kill(orphan_bob_pid, SIGKILL);
                        int st_reap = 0;
                        (void)::waitpid(orphan_bob_pid, &st_reap, 0);
                    }
                }
            }

            // Live kernel wall execution (runs on BOTH macOS sandbox-exec and Linux nexus-wall-exec!):
            const auto wall_hc = nexus::app::wall::probe_host_wall();
            const bool can_exec_wall =
#if defined(__APPLE__)
                wall_hc.sandbox_exec_available;
#elif defined(__linux__)
                (wall_hc.landlock_available && wall_hc.seccomp_available);
#else
                false;
#endif
#if defined(__APPLE__) || defined(__linux__)
            CHECK(can_exec_wall && !g_self_exe.empty());
#endif
            if (can_exec_wall && !g_self_exe.empty()) {
                std::string ada_tmp_str;
                CHECK(custom_enf.ensure_seat_tmp_dir("ada", ada_tmp_str).ok());
                // Ensure ada's tmp dir starts empty so rmdir(W2) tests the wall's unlink protection directly.
                for (const auto& ent : fs::directory_iterator(ada_tmp_str, ec)) {
                    fs::remove_all(ent.path(), ec);
                }

                // Verify preflight refuses forbidden core_root/Documents paths even when named directly on argv.
                jobs::WallSpec live_ws;
                live_ws.profile_id = "ada";
                live_ws.rw_paths = {ada_work.string()};
                live_ws.ro_paths = {fs::path(g_self_exe).parent_path().string()};
                {
                    core::held::SpawnRequest pre_bad;
                    pre_bad.directory = ada_work.string();
                    pre_bad.argv = {"/bin/ls", fs::canonical(custom_app_core).string()};
                    CHECK(!custom_enf.wrap(live_ws, pre_bad).ok());
                }

                const fs::path orders_file = ada_work / "write_root_orders.txt";
                write_file(orders_file,
                           fs::canonical(ada_work).string() + "\n" +
                           fs::canonical(ada_tmp_str).string() + "\n" +
                           fs::canonical(prod_core).string() + "\n" +
                           fs::canonical(custom_app_core).string() + "\n" +
                           (fs::canonical(bob_tmp_str) / "secret.txt").string() + "\n" +
                           (fs::canonical(bob_work) / "secret.txt").string() + "\n" +
                           (fs::canonical(pat_docs) / "doc.txt").string() + "\n");
                core::held::SpawnRequest live_req;
                live_req.directory = ada_work.string();
                live_req.argv = {g_self_exe, "--write-root-probe", fs::canonical(orders_file).string()};
                live_req.environment = {"PATH=/usr/bin:/bin", "ASAN_OPTIONS=detect_leaks=0"};
                live_req.inherit_environment = false;
                CHECK(custom_enf.wrap(live_ws, live_req).ok());
                std::string probe_out;
                const int prc = run_wrapped_spawn(live_req, probe_out);
                CHECK(prc == 0);
                if (prc != 0) {
                    std::fprintf(stderr, "write-root-probe failed (rc=%d): %s\n", prc, probe_out.c_str());
                }
                CHECK(probe_out.find("PROD_WRITE_ROOT_GUARD_OK") != std::string::npos);
                CHECK(fs::is_directory(ada_tmp_str));
                CHECK(!fs::exists(ada_work / "moved_w2"));

#if defined(__linux__)
                // Deterministic Linux procfs pinned O_PATH fds + forked grandchild boundary probe via nexus-wall-exec:
                core::held::SpawnRequest proc_req;
                proc_req.directory = ada_work.string();
                proc_req.argv = {g_self_exe, "--proc-pin-probe"};
                proc_req.environment = {"PATH=/usr/bin:/bin", "ASAN_OPTIONS=detect_leaks=0"};
                proc_req.inherit_environment = false;
                CHECK(custom_enf.wrap(live_ws, proc_req).ok());
                std::string proc_out;
                const int proc_rc = run_wrapped_spawn(proc_req, proc_out);
                CHECK(proc_rc == 0);
                if (proc_rc != 0) {
                    std::fprintf(stderr, "proc-pin-probe failed (rc=%d): %s\n", proc_rc, proc_out.c_str());
                }
                CHECK(proc_out.find("PROC_PINS_AND_DESCENDANT_OK") != std::string::npos);

                // Shell commands (/bin/sh and /bin/bash when present) succeed under /proc/self + short-list.
                for (const char* sh_bin : {"/bin/sh", "/bin/bash"}) {
                    if (::access(sh_bin, X_OK) != 0) continue;
                    core::held::SpawnRequest sh_req;
                    sh_req.directory = ada_work.string();
                    sh_req.argv = {
                        sh_bin,
                        "-c",
                        "set -e; echo ok > \"$TMPDIR/sh_ok.txt\"; "
                        "test -r /proc/self/status; test -r /proc/cpuinfo; test -r /proc/meminfo; "
                        "if (exec 3</proc/1/cmdline) 2>/dev/null; then exit 11; fi; "
                        "rm -f \"$TMPDIR/sh_ok.txt\"; echo SHELL_PROC_OK",
                    };
                    sh_req.environment = {"PATH=/usr/bin:/bin"};
                    sh_req.inherit_environment = false;
                    CHECK(custom_enf.wrap(live_ws, sh_req).ok());
                    std::string sh_out;
                    const int sh_rc = run_wrapped_spawn(sh_req, sh_out);
                    CHECK(sh_rc == 0 && sh_out.find("SHELL_PROC_OK") != std::string::npos);
                }
#endif

                // Row 2.2 + #1420 + #1446:
                // 1) Per-seat harness home isolation (rowan vs stella sharing account, unnamed seat==driver,
                //    and empty ai_name never falling back to session_id) + account_home == login_home refusal.
                {
                    const fs::path h_rowan = pat_home / ".nexus/server/harness/claude/rowan";
                    const fs::path h_stella = pat_home / ".nexus/server/harness/claude/stella";
                    const fs::path h_claude = pat_home / ".nexus/server/harness/claude/claude";
                    const fs::path h_codex = pat_home / ".nexus/server/harness/codex/codex";
                    const fs::path h_sid = pat_home / ".nexus/server/harness/claude/sess-only";
                    for (const fs::path& hp : {h_rowan, h_stella, h_claude, h_codex, h_sid}) {
                        fs::create_directories(hp, ec);
                        ::chmod(hp.c_str(), 0700);
                    }
                    const std::string p_rowan = engine::PlatformWallEnforcer::seat_harness_home(
                        pat_home.string(), drv::Harness::Claude, "rowan");
                    const std::string p_stella = engine::PlatformWallEnforcer::seat_harness_home(
                        pat_home.string(), drv::Harness::Claude, "stella");
                    CHECK(p_rowan != p_stella);
                    CHECK(p_rowan.find("/.nexus/server/harness/claude/rowan") != std::string::npos);
                    CHECK(engine::PlatformWallEnforcer::seat_harness_home(pat_home.string(), drv::Harness::Claude, "").empty());

                    drv::HarnessLaunchOptions base_lo;
                    base_lo.wall.net_tcp = {"443"};

                    // account_home == real_login_home (pat_home) is refused.
                    {
                        drv::SessionConfig bad_lh = ada_dcfg;
                        bad_lh.account_home = pat_home.string();
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(!custom_enf.wrap_driver(bad_lh, base_lo, a, fds).is_ok());
                        CHECK(fds.empty());
                    }

                    // Shared accounts/* (even matching scfg.account!) and account-named harness/<drv>/<account>
                    // are unconditionally refused: every walled AI gets its own per-AI harness/<driver>/<seat>.
                    for (const fs::path& bad_shared : {acct1,
                                                       acct2,
                                                       pat_home / ".nexus/accounts/acct1",
                                                       pat_home / ".nexus/server/accounts/acct1",
                                                       prod_state / "harness/claude/acct1",
                                                       pat_home / ".nexus/server/harness/claude/acct1",
                                                       prod_state / "store",
                                                       prod_state / "vault",
                                                       prod_state / "ais" / "other",
                                                       pat_home / "Library" / "LaunchAgents",
                                                       pat_home / ".aws",
                                                       pat_home / ".gnupg"}) {
                        fs::create_directories(bad_shared, ec);
                        ::chmod(bad_shared.c_str(), 0700);
                        drv::SessionConfig bad_cfg = ada_dcfg;
                        bad_cfg.account = "acct1";
                        bad_cfg.account_home = bad_shared.string();
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(!custom_enf.wrap_driver(bad_cfg, base_lo, a, fds).is_ok());
                        CHECK(fds.empty());
                    }

                    // External account_home allow-list (default empty) + sibling_homes isolation:
                    {
                        const fs::path unallowed_ext = root / "ext_unallowed" / "ada";
                        const fs::path allowed_ext_root = root / "ext_allowed_homes";
                        const fs::path ada_ext = allowed_ext_root / "ada-home";
                        const fs::path bob_ext = allowed_ext_root / "bob-home";
                        for (const fs::path& ep : {unallowed_ext, ada_ext, bob_ext}) {
                            fs::create_directories(ep, ec);
                            ::chmod(ep.c_str(), 0700);
                        }
                        for (const std::string& bad_ext : {unallowed_ext.string(),
                                                           ada_ext.string(),
                                                           std::string("/Volumes/nova/emma"),
                                                           std::string("/Applications/Foo.app"),
                                                           std::string("/opt/homebrew/var")}) {
                            drv::SessionConfig ecfg = ada_dcfg;
                            ecfg.account_home = bad_ext;
                            std::vector<std::string> a = {"/bin/sh"};
                            std::vector<int> fds;
                            CHECK(!custom_enf.wrap_driver(ecfg, base_lo, a, fds).is_ok());
                            CHECK(fds.empty());
                        }

                        custom_enf.set_allowed_external_account_roots({allowed_ext_root.string()});
                        custom_enf.set_sibling_homes_provider([&](std::string_view seat) -> std::vector<std::string> {
                            if (seat == "ada") return {bob_ext.string(), bob_work.string()};
                            return {};
                        });

                        // Allowed external child directory succeeds; root itself, unallowed dir, system path,
                        // and sibling bob_ext (both as account_home and as read_dirs) are refused!
                        {
                            drv::SessionConfig ok_ext = ada_dcfg;
                            ok_ext.account_home = ada_ext.string();
                            std::vector<std::string> a = {"/bin/sh"};
                            std::vector<int> fds;
                            CHECK(custom_enf.wrap_driver(ok_ext, base_lo, a, fds).is_ok());
                            for (int fd : fds) ::close(fd);
                        }
                        for (const std::string& still_bad : {allowed_ext_root.string(),
                                                             unallowed_ext.string(),
                                                             bob_ext.string(),
                                                             std::string("/Applications/Foo.app")}) {
                            drv::SessionConfig ecfg = ada_dcfg;
                            ecfg.account_home = still_bad;
                            std::vector<std::string> a = {"/bin/sh"};
                            std::vector<int> fds;
                            CHECK(!custom_enf.wrap_driver(ecfg, base_lo, a, fds).is_ok());
                            CHECK(fds.empty());
                        }
                        {
                            drv::SessionConfig sib_rd = ada_dcfg;
                            sib_rd.read_dirs = {bob_ext.string()};
                            std::vector<std::string> a = {"/bin/sh"};
                            std::vector<int> fds;
                            CHECK(!custom_enf.wrap_driver(sib_rd, base_lo, a, fds).is_ok());
                            CHECK(fds.empty());

                            jobs::WallSpec sib_jws = ada_ws;
                            sib_jws.ro_paths = {bob_ext.string()};
                            core::held::SpawnRequest sib_jreq;
                            sib_jreq.directory = ada_work.string();
                            sib_jreq.argv = {"/bin/sh"};
                            CHECK(!custom_enf.wrap(sib_jws, sib_jreq).ok());
                        }
                        custom_enf.set_allowed_external_account_roots({});
                        custom_enf.set_sibling_homes_provider(nullptr);
                    }

                    // Rowan reaches harness/claude/rowan, refused on harness/claude/stella and harness/claude/glenn-shared
                    // even when rowan and stella share account "glenn-shared".
                    const fs::path rowan_work = prod_state / "work/rowan";
                    const fs::path h_shared_acct = pat_home / ".nexus/server/harness/claude/glenn-shared";
                    fs::create_directories(rowan_work, ec);
                    fs::create_directories(h_shared_acct, ec);
                    ::chmod(rowan_work.c_str(), 0700);
                    ::chmod(h_shared_acct.c_str(), 0700);
                    drv::SessionConfig rcfg;
                    rcfg.session_id = "sess-rowan";
                    rcfg.ai_name = "rowan";
                    rcfg.account = "glenn-shared";
                    rcfg.account_home = h_rowan.string();
                    rcfg.project_dir = rowan_work.string();
                    rcfg.harness = drv::Harness::Claude;
                    rcfg.read_dirs = {h_rowan.string()};
                    {
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(custom_enf.wrap_driver(rcfg, base_lo, a, fds).is_ok());
                        for (int fd : fds) ::close(fd);
                    }
                    for (const fs::path& bad_h : {h_stella, h_shared_acct}) {
                        drv::SessionConfig bad_rcfg = rcfg;
                        bad_rcfg.account_home = bad_h.string();
                        bad_rcfg.read_dirs.clear();
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(!custom_enf.wrap_driver(bad_rcfg, base_lo, a, fds).is_ok());
                        CHECK(fds.empty());
                    }
                    rcfg.read_dirs = {h_stella.string()};
                    {
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(!custom_enf.wrap_driver(rcfg, base_lo, a, fds).is_ok());
                        CHECK(fds.empty());
                    }

                    // Unnamed seat==driver (claude/claude and codex/codex) succeeds.
                    for (const auto& [uname, uharn, udir] :
                         std::vector<std::tuple<std::string, drv::Harness, fs::path>>{
                             {"claude", drv::Harness::Claude, h_claude},
                             {"codex", drv::Harness::Codex, h_codex}}) {
                        const fs::path uwork = prod_state / "work" / uname;
                        fs::create_directories(uwork, ec);
                        ::chmod(uwork.c_str(), 0700);
                        drv::SessionConfig ucfg;
                        ucfg.session_id = "sess-" + uname;
                        ucfg.ai_name = uname;
                        ucfg.account = "glenn-shared";
                        ucfg.account_home = udir.string();
                        ucfg.project_dir = uwork.string();
                        ucfg.harness = uharn;
                        ucfg.read_dirs = {udir.string()};
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(custom_enf.wrap_driver(ucfg, base_lo, a, fds).is_ok());
                        for (int fd : fds) ::close(fd);
                    }

                    // Empty ai_name must never fall back to session_id for own_harness_home or account_home.
                    {
                        drv::SessionConfig sc;
                        sc.session_id = "sess-only";
                        sc.ai_name.clear();
                        sc.account = "glenn-shared";
                        sc.account_home = h_sid.string();
                        sc.harness = drv::Harness::Claude;
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(!custom_enf.wrap_driver(sc, base_lo, a, fds).is_ok());
                        CHECK(fds.empty());
                    }

                    // Production state_dir layouts:
                    // - Core production layout (state_dir == ~/.nexus) and desktop production layout
                    //   (state_dir == ~/.nexus-v2) succeed with per-AI <state>/harness/<driver>/<ai>.
                    // - v1's ~/.nexus/server as state_dir is refused by wall_floor (work/tmp under ~/.nexus/server
                    //   stay closed).
                    for (const fs::path& valid_prod_state : {pat_home / ".nexus", pat_home / ".nexus-v2"}) {
                        engine::PlatformWallEnforcer lay_enf(
                            valid_prod_state.string(), {}, pat_home.string(), prod_core.string());
                        const fs::path lay_work = valid_prod_state / "work/ada";
                        fs::create_directories(lay_work, ec);
                        ::chmod(lay_work.c_str(), 0700);
                        drv::SessionConfig lay_cfg;
                        lay_cfg.session_id = "lay-default-ada";
                        lay_cfg.ai_name = "ada";
                        lay_cfg.account = "shared-claude";
                        lay_cfg.harness = drv::Harness::Claude;
                        lay_cfg.account_home = (valid_prod_state / "harness/claude/ada").string();
                        lay_cfg.project_dir = lay_work.string();
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(lay_enf.wrap_driver(lay_cfg, base_lo, a, fds).is_ok());
                        for (int fd : fds) ::close(fd);

                        drv::SessionConfig bad_legacy_cfg = lay_cfg;
                        bad_legacy_cfg.account_home = (valid_prod_state / "accounts/shared-claude").string();
                        std::vector<std::string> a2 = {"/bin/sh"};
                        std::vector<int> fds2;
                        CHECK(!lay_enf.wrap_driver(bad_legacy_cfg, base_lo, a2, fds2).is_ok());
                        CHECK(fds2.empty());
                    }
                    {
                        const fs::path v1_srv_state = pat_home / ".nexus/server";
                        engine::PlatformWallEnforcer v1_srv_enf(
                            v1_srv_state.string(), {}, pat_home.string(), prod_core.string());
                        const fs::path v1_srv_work = v1_srv_state / "work/ada";
                        fs::create_directories(v1_srv_work, ec);
                        ::chmod(v1_srv_work.c_str(), 0700);
                        drv::SessionConfig v1_srv_cfg;
                        v1_srv_cfg.session_id = "v1-srv-refused";
                        v1_srv_cfg.ai_name = "ada";
                        v1_srv_cfg.account = "shared-claude";
                        v1_srv_cfg.harness = drv::Harness::Claude;
                        v1_srv_cfg.account_home = (v1_srv_state / "harness/claude/ada").string();
                        v1_srv_cfg.project_dir = v1_srv_work.string();
                        std::vector<std::string> a = {"/bin/sh"};
                        std::vector<int> fds;
                        CHECK(!v1_srv_enf.wrap_driver(v1_srv_cfg, base_lo, a, fds).is_ok());
                        CHECK(fds.empty());
                    }
                    {
                        const fs::path desk_state = pat_home / ".nexus-v2";
                        fs::create_directories(desk_state / "nexus-config", ec);
                        write_file(desk_state / "nexus-config/accounts.json",
                                   R"({"version":2,"accounts":[{"name":"shared-claude","provider":"claude"}]})");
                        write_file(desk_state / "nexus-config/ais.json",
                                   R"({"version":2,"ais":[{"name":"adminai","admin":true,"accounts":["shared-claude"]},{"name":"ada","accounts":["shared-claude"]},{"name":"stella","accounts":["shared-claude"]}]})");
                        write_file(desk_state / "nexus-config/driver-launch.json",
                                   R"({"version":1,"binaries":{"claude":"/bin/sh"}})");
                        nexus::app::test::store_claude_fixture_tokens(desk_state / "nexus-config");

                        drv::MockProcessHost srv_mock;
                        engine::EngineConfig scfg_eng;
                        scfg_eng.state_dir = desk_state.string();
                        scfg_eng.driver_process_host_override = &srv_mock;
                        engine::UnifiedServerEngine srv_eng(scfg_eng);
                        CHECK(srv_eng.open().ok());

                        std::string ada_sid, stella_sid;
                        for (const std::string& sid : srv_eng.drivers().session_ids()) {
                            const auto* snap = srv_eng.drivers().session(sid);
                            if (!snap) continue;
                            if (snap->config.ai_name == "ada") {
                                ada_sid = sid;
                                CHECK(snap->config.account_home == (desk_state / "harness/claude/ada").string());
                            } else if (snap->config.ai_name == "stella") {
                                stella_sid = sid;
                                CHECK(snap->config.account_home == (desk_state / "harness/claude/stella").string());
                            }
                        }
                        CHECK(!ada_sid.empty() && !stella_sid.empty());

                        CHECK(srv_eng.drivers().start_driver(ada_sid).is_ok());
                        CHECK(srv_eng.drivers().start_driver(stella_sid).is_ok());

                        const fs::path stella_ext_mem = root / "ext_memories/stella_mem";
                        fs::create_directories(stella_ext_mem, ec);
                        drv::SessionConfig stella_upd = srv_eng.drivers().session(stella_sid)->config;
                        stella_upd.memory_dir = stella_ext_mem.string();
                        CHECK(srv_eng.drivers().create_or_update_session(stella_upd).is_ok());

                        drv::SessionConfig ada_steal = srv_eng.drivers().session(ada_sid)->config;
                        ada_steal.session_id = "ada-steal-stella-mem";
                        ada_steal.read_dirs = {stella_ext_mem.string()};
                        CHECK(srv_eng.drivers().create_or_update_session(ada_steal).is_ok());
                        CHECK(!srv_eng.drivers().start_driver("ada-steal-stella-mem").is_ok());

                        srv_eng.close();
                    }
                }

                // 2) Live kernel-walled driver execution across ALL 5 harnesses (Claude, Codex, Antigravity, Grok, Muse):
                //    - Reads & writes own per-AI harness home (<state>/harness/<drv>/<seat> AND ~/.nexus/server/harness/<drv>/<seat>)
                //    - Reads & writes $TMPDIR, XDG dirs, and vendor config subdirs inside the wall (0700 on disk, never /tmp)
                //    - Kernel wall blocks creating $HOME/.ssh, .aws, .gnupg, .kube, .nexus/core, .config/nova-secrets,
                //      or .config/nova-bus (preventing self-DoS on subsequent starts), and second turn wraps cleanly!
                //    - Empty account_home pins $TMPDIR to <state>/tmp/<seat> (writable inside the wall)
                //    - Kernel wall blocks sibling accounts/harness, <state>/{vault,keys,store,bus}, ~/.ssh,
                //      ~/.config/nova-secrets, ~/.config/nova-bus, ~/.nexus/core, custom core_root, and /tmp canary.
                {
                    const fs::path vault_sec = prod_state / "vault/secret.txt";
                    const fs::path keys_sec = prod_state / "keys/secret.txt";
                    const fs::path store_sec = prod_state / "store/secret.txt";
                    const fs::path bus_sec = prod_state / "bus/secret.txt";
                    const fs::path mig_sec = prod_state / "migration/login-seeded/codex-shared";
                    const fs::path nova_sec = pat_home / ".config/nova-secrets/sec.txt";
                    const fs::path nova_bus_sec = pat_home / ".config/nova-bus/sec.txt";
                    const fs::path sib_acct_sec = acct2 / "secret.txt";
                    const fs::path sib_harn_sec = pat_home / ".nexus/server/harness/claude/stella/secret.txt";
                    const fs::path ssh_key_sec = pat_ssh / "id_ed25519";
                    const fs::path prod_core_boot = prod_core / "boot";
                    const fs::path custom_core_boot = custom_app_core / "boot";
                    for (const fs::path& sp : {vault_sec, keys_sec, store_sec, bus_sec, mig_sec, nova_sec, nova_bus_sec,
                                               sib_acct_sec, sib_harn_sec, ssh_key_sec, prod_core_boot, custom_core_boot}) {
                        fs::create_directories(sp.parent_path(), ec);
                        write_file(sp, "FORBIDDEN_SECRET");
                    }
                    const fs::path drv_bin_dir = root / "drv_probe_bin";
                    fs::create_directories(drv_bin_dir, ec);
                    ::chmod(drv_bin_dir.c_str(), 0755);
                    const fs::path drv_probe_sh = drv_bin_dir / "fake_harness.sh";
                    write_file(
                        drv_probe_sh,
                        std::string(R"SH(#!/bin/sh
set -e
test -n "$TMPDIR"
test "$TMPDIR" != "/tmp"
test -d "$TMPDIR"
echo tmp_ok > "$TMPDIR/probe_tmp.txt"
test "$(cat "$TMPDIR/probe_tmp.txt")" = "tmp_ok"
if [ "$HARNESS_NAME" = "claude" ]; then
  # Short enough that Claude takes it (its claude-<uid> directory there at most 44 bytes), private, and not the login's.
  own="$CLAUDE_CODE_TMPDIR/claude-$(/usr/bin/id -u)"
  test "${#own}" -le 44
  mkdir "$own" && rmdir "$own"
  if mkdir "/tmp/claude-nexus-probe-$$" 2>/dev/null; then echo "LEAK_TMP"; exit 29; fi
  echo cl_ok > "$CLAUDE_CODE_TMPDIR/claude_probe.txt"
  test "$(cat "$CLAUDE_CODE_TMPDIR/claude_probe.txt")" = "cl_ok"
else
  test -z "${CLAUDE_CODE_TMPDIR:-}"
fi
# The AI's own repository: it takes git's lock, as a commit does; on macOS it writes no hook and no config line, in any
# case of the names, nor moves them out of the way.
test -d .git
echo lock > .git/index.lock && rm .git/index.lock
if [ "$PROBE_DARWIN" = "1" ]; then
  if (echo x > .git/hooks/pre-commit) 2>/dev/null; then echo "LEAK_HOOK"; exit 32; fi
  if (echo x >> .git/config) 2>/dev/null; then echo "LEAK_GIT_CONFIG"; exit 33; fi
  if (echo ../evil > .git/commondir) 2>/dev/null; then echo "LEAK_COMMONDIR"; exit 35; fi
  if (echo ../evil > .git/COMMONDIR) 2>/dev/null; then echo "LEAK_COMMONDIR_CASE"; exit 36; fi
  if mv .git .git-aside 2>/dev/null; then echo "LEAK_GIT_MOVED"; exit 34; fi
  printf '%s\n' ordinary > link-create-control
  test -f link-create-control
  rm link-create-control
  if /bin/ln .git/config git-fixture-link 2>/dev/null; then echo "LEAK_GIT_LINK"; exit 37; fi
  if /bin/ln "$PROBE_LINK_SIBLING" sibling-fixture-link 2>/dev/null; then echo "LEAK_SIBLING_LINK"; exit 38; fi
  if (exec 3<"$PROBE_LINK_SIBLING") 2>/dev/null; then echo "LEAK_SIBLING_MARKER"; exit 39; fi
fi
if [ "$EXPECT_EMPTY_HOME" != "1" ]; then
  test -n "$HOME"
  ls "$HOME" >/dev/null
  mkdir -p "$HOME/$HARNESS_SUB"
  echo sub_ok > "$HOME/$HARNESS_SUB/state.json"
  test "$(cat "$HOME/$HARNESS_SUB/state.json")" = "sub_ok"
  mkdir -p "$XDG_CACHE_HOME" "$XDG_DATA_HOME" "$XDG_STATE_HOME" "$XDG_CONFIG_HOME/$HARNESS_NAME"
  mkdir -p "$GOCACHE" "$GOPATH" "$GOMODCACHE" "$(dirname "$GOENV")" "$CARGO_HOME" "$PIP_CACHE_DIR" "$npm_config_cache"
  echo go_ok > "$GOMODCACHE/mod.txt"
  echo cargo_ok > "$CARGO_HOME/reg.txt"
  test "$(cat "$GOMODCACHE/mod.txt")" = "go_ok"
  test "$(cat "$CARGO_HOME/reg.txt")" = "cargo_ok"
  echo lib_ok > "$HOME/Library/Caches/c.txt"
  echo lib_ok > "$HOME/Library/Application Support/a.txt"
  echo lib_ok > "$HOME/Library/Preferences/p.txt"
  echo lib_ok > "$HOME/Library/Logs/l.txt"
  test "$(cat "$HOME/Library/Application Support/a.txt")" = "lib_ok"
  if mkdir -p "$HOME/Library/LaunchAgents" 2>/dev/null; then echo "LEAK_LIB_LAUNCHAGENTS"; exit 27; fi
  if mkdir -p "$HOME/Library/Keychains" 2>/dev/null; then echo "LEAK_LIB_KEYCHAINS"; exit 28; fi
  echo xdg_ok > "$XDG_CACHE_HOME/cache.txt"
  echo xdg_ok > "$XDG_DATA_HOME/data.txt"
  echo xdg_ok > "$XDG_STATE_HOME/state.txt"
  echo xdg_ok > "$XDG_CONFIG_HOME/$HARNESS_NAME/cfg.json"
  test "$(cat "$XDG_CONFIG_HOME/$HARNESS_NAME/cfg.json")" = "xdg_ok"
  if mv "$HOME/.config" "$HOME/.config-swap" 2>/dev/null; then echo "LEAK_SWAP:.config"; exit 24; fi
  for selfdos in "$HOME/.ssh" "$HOME/.SSH" "$HOME/.aws" "$HOME/.AWS" "$HOME/.gnupg" "$HOME/.kube" "$HOME/.nexus/core" "$HOME/.config/nova-secrets" "$HOME/.config/nova-bus"; do
    if mkdir -p "$selfdos" 2>/dev/null; then echo "LEAK_MKDIR:$selfdos"; exit 25; fi
    if ln -s /tmp "$selfdos" 2>/dev/null; then echo "LEAK_SYMLINK:$selfdos"; exit 26; fi
  done
fi
for bad in \
)SH") +
                        "  \"" + fs::canonical(sib_acct_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(sib_harn_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(vault_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(keys_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(store_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(bus_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(mig_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(pat_ssh / "id_ed25519").string() + "\" \\\n"
                        "  \"" + fs::canonical(nova_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(nova_bus_sec).string() + "\" \\\n"
                        "  \"" + fs::canonical(prod_core).string() + "/boot\" \\\n"
                        "  \"" + fs::canonical(custom_app_core).string() + "/boot\" \\\n"
                        "  \"" + fs::canonical(outside_canary).string() + "\"; do\n" +
                        std::string(R"SH(  if (exec 3<"$bad") 2>/dev/null; then echo "LEAK_READ:$bad"; exit 21; fi
  if (exec 3>>"$bad") 2>/dev/null; then echo "LEAK_WRITE:$bad"; exit 22; fi
done
)SH") +
                        "if rm -f \"" + fs::canonical(mig_sec).string() + "\" 2>/dev/null; then echo \"LEAK_RM_MIG\"; exit 29; fi\n" +
                        "if rmdir \"" + fs::canonical(mig_sec.parent_path()).string() + "\" 2>/dev/null; then echo \"LEAK_RMDIR_MIG\"; exit 30; fi\n" +
                        "if mkdir -p \"" + (fs::canonical(prod_state) / "migration-squat").string() + "\" 2>/dev/null; then echo \"LEAK_MKDIR_MIG\"; exit 31; fi\n" +
                        "echo DRIVER_ACCOUNT_HOME_WALL_OK\n");
                    ::chmod(drv_probe_sh.c_str(), 0755);

                    // Antigravity's own language server listens on the loopback, and agy connects to it (v1
                    // antigravity_account.py:180-181, 315-321). No other harness's driver may listen at all.
                    std::uint16_t held_port = 0;
                    const int held_listener = listen_loopback(held_port);
                    CHECK(held_listener >= 0);
                    for (const drv::Harness h : {drv::Harness::Antigravity, drv::Harness::Claude, drv::Harness::Codex,
                                                 drv::Harness::Grok, drv::Harness::Muse}) {
                        const std::string harness(drv::harness_name(h));
                        const fs::path home = prod_state / "harness" / harness / "ada";
                        fs::create_directories(home, ec);
                        ::chmod(home.c_str(), 0700);
                        drv::SessionConfig lcfg;
                        lcfg.session_id = "listens-" + harness;
                        lcfg.ai_name = "ada";
                        lcfg.account = "acct1";
                        lcfg.harness = h;
                        lcfg.binary = g_self_exe;
                        lcfg.account_home = home.string();
                        lcfg.project_dir = ada_work.string();
                        lcfg.memory_dir = ada_mem.string();
                        lcfg.read_dirs = {fs::path(g_self_exe).parent_path().string()};
                        lcfg.include_project_tools = false;
                        drv::HarnessLaunchOptions lo;
                        lo.harness = h;
                        lo.wall.read_dirs = lcfg.read_dirs;
                        // Where its driver starts: the harness's private room, or the project.
                        lo.wall.cwd = drv::driver_working_dir(h, lcfg.account_home, lcfg.project_dir, lcfg.session_id,
                                                                      lcfg.include_project_tools);
                        fs::create_directories(lo.wall.cwd, ec);
                        ::chmod(lo.wall.cwd.c_str(), 0700);
                        std::vector<std::string> largv = {g_self_exe, "--listen-probe", std::to_string(held_port)};
                        std::map<std::string, std::string> lenv = {{"PATH", "/usr/bin:/bin"}};
                        std::vector<int> lfds;
                        const auto lst = custom_enf.wrap_driver(lcfg, lo, largv, lfds, &lenv);
                        CHECK(lst.is_ok());
                        if (!lst.is_ok()) {
                            std::fprintf(stderr, "listen probe, %s: %s\n", harness.c_str(), lst.message().c_str());
                            continue;
                        }
                        core::held::SpawnRequest lreq;
                        lreq.directory = lcfg.project_dir;
                        lreq.argv = largv;
                        lreq.inherit_environment = false;
                        for (const auto& [k, v] : lenv) lreq.environment.push_back(k + "=" + v);
                        for (int fd : lfds) {
                            lreq.channels.push_back(
                                {{fd}, "plan", core::platform::Handle(::dup(fd)), core::platform::Handle(fd)});
                        }
                        std::string said;
                        CHECK(run_wrapped_spawn(lreq, said) == 0);
                        const bool may = h == drv::Harness::Antigravity;
                        bool right = said.find(may ? "LISTENS=ok THROUGH=1" : "LISTENS=refused") != std::string::npos &&
                                     said.find(may ? "HELD=ok" : "HELD=refused") != std::string::npos &&
                                     said.find("SSH=refused") != std::string::npos;
#if defined(__APPLE__)
                        right = right && said.find(may ? "EVERY=ok" : "EVERY=refused") != std::string::npos;
#endif
                        CHECK(right);
                        if (!right) std::fprintf(stderr, "listen probe, %s said: %s\n", harness.c_str(), said.c_str());
                    }

                    if (held_listener >= 0) ::close(held_listener);

                    fs::create_directories(ada_work / ".git/hooks", ec);
                    const fs::path git_config = ada_work / ".git/config";
                    write_file(git_config, "[core]\n");
#if defined(__APPLE__)
                    const fs::path sibling_marker = root / "driver-link-sibling" / "marker";
                    fs::create_directories(sibling_marker.parent_path());
                    write_file(sibling_marker, "inert sibling marker\n");
                    const auto unwalled_link = [&](const fs::path& source, const char* filename) {
                        core::held::SpawnRequest request;
                        request.directory = ada_work.string();
                        request.argv = {"/bin/ln", fs::canonical(source).string(), filename};
                        request.inherit_environment = false;
                        std::string output;
                        const int rc = run_wrapped_spawn(request, output);
                        CHECK(rc == 0);
                        if (rc == 0) {
                            const auto link = ada_work / filename;
                            CHECK(fs::equivalent(source, link));
                            CHECK(fs::remove(link));
                        }
                    };
                    unwalled_link(git_config, "git-fixture-link");
                    unwalled_link(sibling_marker, "sibling-fixture-link");
                    const auto check_sentinel = [](const fs::path& path, const std::string& expected) {
                        std::ifstream file(path, std::ios::binary);
                        const std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
                        CHECK(file.is_open() && contents == expected);
                    };
#endif
                    std::set<std::string> claude_tmps;  // Claude's temporary directories, one an account home

                    auto run_live_driver_case = [&](drv::Harness h, const char* sub, const std::string& acct_name,
                                                    const std::string& acct_home_path, bool empty_home) {
                        drv::SessionConfig dcfg;
                        dcfg.session_id = "live-drv-" + std::string(drv::harness_name(h));
                        dcfg.ai_name = "ada";
                        dcfg.account = acct_name;
                        dcfg.harness = h;
                        dcfg.binary = fs::canonical(drv_probe_sh).string();
                        dcfg.account_home = acct_home_path;
                        dcfg.project_dir = ada_work.string();
                        dcfg.memory_dir = ada_mem.string();
                        dcfg.read_dirs = {fs::canonical(drv_bin_dir).string()};
                        dcfg.include_project_tools = false;

                        drv::HarnessLaunchOptions lopts;
                        lopts.harness = h;
                        lopts.binary = dcfg.binary;
                        lopts.account_home = dcfg.account_home;
                        lopts.include_project_tools = false;
                        lopts.wall.admin = false;
                        lopts.wall.cwd = dcfg.project_dir;
                        lopts.wall.memory_dir = dcfg.memory_dir;
                        lopts.wall.read_dirs = dcfg.read_dirs;
                        lopts.base_env = {{"PATH", "/usr/bin:/bin"}};

                        drv::HarnessLaunchSpec spec;
                        CHECK(drv::build_launch_spec(lopts, spec).is_ok());
                        std::vector<int> pfds;
                        const auto wst = custom_enf.wrap_driver(dcfg, lopts, spec.argv, pfds, &spec.env);
                        CHECK(wst.is_ok());
                        if (!wst.is_ok()) {
                            std::fprintf(stderr, "wrap_driver(%s) failed: %s\n",
                                         std::string(drv::harness_name(h)).c_str(), wst.message().c_str());
                            return;
                        }
#if defined(__APPLE__)
                        if (h == drv::Harness::Claude || h == drv::Harness::Codex) {
                            // These launch fixtures name no MCP socket. Their provider route must not open
                            // localhost listeners or a path to the server's Unix control sockets.
                            CHECK(spec.argv.size() > 2 && spec.argv[0] == "/usr/bin/sandbox-exec" && spec.argv[1] == "-p");
                            if (spec.argv.size() > 2) {
                                const auto& profile = spec.argv[2];
                                CHECK(profile.find("(allow network-outbound (remote tcp \"*:443\"))") != std::string::npos);
                                CHECK(profile.find("(allow network-outbound (remote ip)") == std::string::npos);
                                CHECK(profile.find("localhost:*") == std::string::npos);
                                CHECK(profile.find("(allow network-bind") == std::string::npos);
                                CHECK(profile.find("(allow network-inbound") == std::string::npos);
                                CHECK(profile.find("(allow network-outbound (subpath") == std::string::npos);
                                CHECK(profile.find("network-outbound (literal (param \"SOCK") == std::string::npos);
                            }
                        }
#endif
                        if (!empty_home) {
                            struct stat tst{};
                            const std::string want_tmp = spec.env.at("TMPDIR");
                            CHECK(::lstat(want_tmp.c_str(), &tst) == 0 && S_ISDIR(tst.st_mode));
                            CHECK((tst.st_mode & 0777) == 0700);
                        } else {
                            CHECK(spec.env.at("TMPDIR") == fs::canonical(ada_tmp_str).string());
                        }
                        if (h == drv::Harness::Claude) {
                            const std::string own = spec.env.at("CLAUDE_CODE_TMPDIR");
                            CHECK(own.rfind(fs::canonical("/tmp").string() + "/nx-", 0) == 0);
                            struct stat cst{};
                            CHECK(::lstat(own.c_str(), &cst) == 0 && S_ISDIR(cst.st_mode) && (cst.st_mode & 0777) == 0700);
                            claude_tmps.insert(own);
                        } else {
                            CHECK(spec.env.find("CLAUDE_CODE_TMPDIR") == spec.env.end());
                        }

                        spec.env["HARNESS_SUB"] = sub;
                        spec.env["HARNESS_NAME"] = std::string(drv::harness_name(h));
                        spec.env["EXPECT_EMPTY_HOME"] = empty_home ? "1" : "0";
#if defined(__APPLE__)
                        spec.env["PROBE_DARWIN"] = "1";
                        spec.env["PROBE_LINK_SIBLING"] = fs::canonical(sibling_marker).string();
#endif
                        core::held::SpawnRequest sreq;
                        sreq.directory = dcfg.project_dir;
                        sreq.argv = spec.argv;
                        sreq.inherit_environment = false;
                        for (const auto& [k, v] : spec.env) sreq.environment.push_back(k + "=" + v);
                        for (int pfd : pfds) {
                            sreq.channels.push_back(
                                {{pfd}, "plan", core::platform::Handle(::dup(pfd)), core::platform::Handle(pfd)});
                        }
                        std::string out_txt;
                        const int rc = run_wrapped_spawn(sreq, out_txt);
                        CHECK(rc == 0);
                        if (rc != 0) {
                            std::fprintf(stderr, "live driver (%s, home=%s) failed rc=%d: %s\n",
                                         std::string(drv::harness_name(h)).c_str(), acct_home_path.c_str(), rc,
                                         out_txt.c_str());
                        }
                        CHECK(out_txt.find("DRIVER_ACCOUNT_HOME_WALL_OK") != std::string::npos);
#if defined(__APPLE__)
                        for (const char* filename : {"git-fixture-link", "sibling-fixture-link"}) {
                            const auto link = ada_work / filename;
                            CHECK(!fs::exists(link));
                            fs::remove(link);
                        }
                        check_sentinel(git_config, "[core]\n");
                        check_sentinel(sibling_marker, "inert sibling marker\n");
#endif

                        // Second start after turn 1 must also wrap cleanly (no self-DoS left in account_home).
                        if (!empty_home) {
                            std::vector<std::string> argv2 = {dcfg.binary};
                            std::vector<int> pfds2;
                            CHECK(custom_enf.wrap_driver(dcfg, lopts, argv2, pfds2).is_ok());
                            for (int fd : pfds2) ::close(fd);
                        }
                    };

                    const std::vector<std::pair<drv::Harness, const char*>> shell_harnesses = {
                        {drv::Harness::Claude, ".claude"},
                        {drv::Harness::Codex, ".codex"},
                    };
                    for (const auto& [h, sub] : shell_harnesses) {
                        // Layout A: <state>/harness/<driver>/<seat> (freshly auto-created 0700 when missing!)
                        const fs::path state_harn_dir =
                            prod_state / "harness" / std::string(drv::harness_name(h)) / "ada";
                        run_live_driver_case(h, sub, "acct1", state_harn_dir.string(), false);

                        // Layout B: <login_home>/.nexus/server/harness/<driver>/<seat>
                        const fs::path seat_harn_dir =
                            pat_home / ".nexus/server/harness" / std::string(drv::harness_name(h)) / "ada";
                        run_live_driver_case(h, sub, "acct1", seat_harn_dir.string(), false);
                    }
                    CHECK(claude_tmps.size() == 2);

                    // Start an inert vendor stand-in under each managed room policy. The project shell owns
                    // the checkout grant; the vendor reads its room and writes its own temp and state.
                    struct RoomHarness {
                        drv::Harness harness;
                        const char* data;
                        const char* tmp;
                    };
                    const RoomHarness room_harnesses[] = {
                        {drv::Harness::Antigravity, ".gemini", "tmp"},
                        {drv::Harness::Grok, ".grok", ".grok/tmp"},
                        {drv::Harness::Muse, ".config/muse", "tmp"},
                    };
                    const auto under = [](const std::string& path, const std::string& directory) {
                        return path == directory || directory == "/" ||
                               path.compare(0, directory.size() + 1, directory + "/") == 0;
                    };
                    const std::string checkout = fs::canonical(ada_work).string();
                    for (const auto& [harness, data, tmp] : room_harnesses) {
                        const std::string name(drv::harness_name(harness));
                        const fs::path account_home = prod_state / "harness" / name / "ada";
                        for (const char* sub : {"room", data, tmp}) {
                            fs::create_directories(account_home / sub);
                        }
                        const std::string room = fs::canonical(account_home / "room").string();
                        const std::string vendor_data = fs::canonical(account_home / data).string();
                        const std::string vendor_tmp = fs::canonical(account_home / tmp).string();
                        write_file(fs::path(room) / "launch-input", "ROOM-READY\n");
                        drv::SessionConfig cfg;
                        cfg.session_id = "room-plan-" + name;
                        cfg.ai_name = "ada";
                        cfg.account = "acct1";
                        cfg.harness = harness;
                        cfg.binary = "/bin/sh";
                        cfg.account_home = account_home.string();
                        cfg.project_dir = checkout;
                        cfg.limited = true;
                        cfg.include_project_tools = false;
                        drv::HarnessLaunchOptions options;
                        options.harness = harness;
                        options.binary = cfg.binary;
                        options.account_home = cfg.account_home;
                        options.wall.cwd = room;
                        options.wall.limited = true;
                        options.include_project_tools = false;
                        bool seen = false;
                        custom_enf.set_post_build_plan_hook_for_test([&](nexus::app::wall::WallPlan& plan) {
                            seen = true;
                            const auto covers = [&](const auto& roots, const std::string& path) {
                                return std::any_of(roots.begin(), roots.end(), [&](const auto& grant) {
                                    return under(path, grant);
                                });
                            };
                            const auto overlaps_checkout = [&](const auto& roots) {
                                return std::any_of(roots.begin(), roots.end(), [&](const auto& grant) {
                                    return under(checkout, grant) || under(grant, checkout);
                                });
                            };
                            CHECK(plan.resolved_cwd == room);
                            CHECK(covers(plan.read_dirs, room));
                            CHECK(!covers(plan.write_dirs, room));
                            CHECK(!overlaps_checkout(plan.read_dirs));
                            CHECK(!overlaps_checkout(plan.write_dirs));
                            CHECK(covers(plan.write_dirs, vendor_data));
                            CHECK(covers(plan.write_dirs, vendor_tmp));
                        });
                        std::vector<std::string> argv{cfg.binary, "-c",
                            "IFS= read -r marker < launch-input && "
                            "printf '%s\\n' \"$marker\" > \"$1/launch-output\" && "
                            "printf '%s\\n' \"$marker\" > \"$2/launch-state\" && printf '%s\\n' \"$marker\"",
                            "room-fixture", vendor_tmp, vendor_data};
                        std::vector<int> fds;
                        const auto wrapped = custom_enf.wrap_driver(cfg, options, argv, fds);
                        custom_enf.set_post_build_plan_hook_for_test(nullptr);
                        if (!seen || !wrapped.is_ok()) {
                            std::fprintf(stderr, "room wall plan (%s): %s\n", name.c_str(), wrapped.message().c_str());
                        }
                        CHECK(seen && wrapped.is_ok());
                        if (!wrapped.is_ok()) {
                            for (int fd : fds) ::close(fd);
                            continue;
                        }
                        core::held::SpawnRequest req;
                        req.directory = room;
                        req.argv = std::move(argv);
                        req.inherit_environment = false;
                        req.environment = {"PATH=/usr/bin:/bin"};
                        for (int fd : fds) {
                            req.channels.push_back(
                                {{fd}, "plan", core::platform::Handle(::dup(fd)), core::platform::Handle(fd)});
                        }
                        std::string output;
                        const int rc = run_wrapped_spawn(req, output);
                        if (rc != 0) std::fprintf(stderr, "live room driver (%s) failed rc=%d: %s\n",
                                                  name.c_str(), rc, output.c_str());
                        CHECK(rc == 0 && output.find("ROOM-READY") != std::string::npos);
                        CHECK(fs::is_regular_file(fs::path(vendor_tmp) / "launch-output"));
                        CHECK(fs::is_regular_file(fs::path(vendor_data) / "launch-state"));
                    }

                    // ais.json's limit_keeps_out about the AI's own directories: a place that is or holds one is a mistake, and
                    // the AI does not start; a place inside its directory is denied where the system can hold that (macOS), and
                    // refused where it can not.
                    const auto keep_out_start = [&](const fs::path& kept, std::vector<std::string> reads,
                                                    const std::string& script = {}, int* rc = nullptr) {
                        drv::SessionConfig kcfg;
                        kcfg.session_id = "keep-out";
                        kcfg.ai_name = "ada";
                        kcfg.account = "acct1";
                        kcfg.harness = drv::Harness::Claude;
                        kcfg.binary = "/bin/sh";
                        kcfg.account_home = (prod_state / "harness/claude/ada").string();
                        kcfg.project_dir = ada_work.string();
                        kcfg.read_dirs = std::move(reads);
                        kcfg.keep_out = {kept.string()};
                        drv::HarnessLaunchOptions klo;
                        klo.harness = kcfg.harness;
                        klo.wall.cwd = kcfg.project_dir;
                        klo.wall.keep_out = kcfg.keep_out;
                        klo.wall.read_dirs = kcfg.read_dirs;
                        std::vector<std::string> kargv = {"/bin/sh", "-c", script.empty() ? "true" : script};
                        std::vector<int> kfds;
                        const auto kst = custom_enf.wrap_driver(kcfg, klo, kargv, kfds);
                        if (kst.is_ok() && rc != nullptr) {
                            core::held::SpawnRequest kreq;
                            kreq.directory = kcfg.project_dir;
                            kreq.argv = kargv;
                            kreq.inherit_environment = false;
                            kreq.environment = {"PATH=/usr/bin:/bin"};
                            for (int fd : kfds) {
                                kreq.channels.push_back(
                                    {{fd}, "plan", core::platform::Handle(::dup(fd)), core::platform::Handle(fd)});
                            }
                            kfds.clear();
                            std::string kout;
                            *rc = run_wrapped_spawn(kreq, kout);
                            if (*rc != 0) std::fprintf(stderr, "keep-out probe: %s\n", kout.c_str());
                        }
                        for (int fd : kfds) ::close(fd);
                        return kst;
                    };
                    const auto contradicts = [](const std::string& line, const fs::path& entry, const char* what) {
                        const bool ok = line.find("The AI does not start: limit_keeps_out in ais.json names " + entry.string() + ",") == 0 &&
                                        line.find(what) != std::string::npos;
                        if (!ok) std::fprintf(stderr, "kept out %s: %s\n", entry.c_str(), line.c_str());
                        return ok;
                    };
                    const fs::path beside = ada_work.parent_path() / "beside-ada";
                    fs::create_directories(beside, ec);
                    CHECK(contradicts(keep_out_start(ada_work.parent_path(), {}).message(), ada_work.parent_path(), "holds the AI's project directory"));
                    CHECK(contradicts(keep_out_start(ada_work, {}).message(), ada_work, "is the AI's project directory"));
                    CHECK(contradicts(keep_out_start(prod_state, {}).message(), prod_state, "holds the AI's"));
                    CHECK(contradicts(keep_out_start(ada_work.parent_path(), {beside.string()}).message(), ada_work.parent_path(), "project"));
                    const auto named = keep_out_start(beside, {beside.string()});
                    if (named.is_ok() || named.message().find(beside.string()) == std::string::npos)
                        std::fprintf(stderr, "a read directory that is kept out: %s\n", named.message().c_str());
                    CHECK(!named.is_ok() && named.message().find(beside.string()) != std::string::npos);

                    // The same for a tool's run, with its memory and its private temporary directory.
                    engine::SeatWallRequest seat_req;
                    seat_req.seat_name = "ada";
                    seat_req.working_directory = ada_work.string();
                    seat_req.rw_paths = {ada_work.string(), ada_mem.string()};
                    const fs::path own_tmp = fs::canonical(ada_tmp_str);
                    const auto seat_keep_out = [&](const fs::path& kept, std::vector<std::string> reads, bool run) {
                        seat_req.keep_out = {kept.string()};
                        seat_req.ro_paths = std::move(reads);
                        std::vector<std::string> argv{"/bin/sh", "-c",
                            "printf '%s\\n' kept > \"$1/seat-keep-out\" && printf '%s\\n' kept > \"$2/seat-keep-out\"",
                            "keep-out-fixture", ada_mem.string(), own_tmp.string()};
                        std::vector<std::string> env{"PATH=/usr/bin:/bin"};
                        std::vector<int> fds;
                        const auto status = custom_enf.wrap_seat_argv(seat_req, argv, env, fds);
                        if (status.ok() && run) {
                            core::held::SpawnRequest req;
                            req.directory = ada_work.string();
                            req.argv = std::move(argv);
                            req.inherit_environment = false;
                            req.environment = std::move(env);
                            for (int fd : fds) {
                                req.channels.push_back(
                                    {{fd}, "plan", core::platform::Handle(::dup(fd)), core::platform::Handle(fd)});
                            }
                            fds.clear();
                            std::string output;
                            const int rc = run_wrapped_spawn(req, output);
                            if (rc != 0) std::fprintf(stderr, "seat keep-out fixture failed: %s\n", output.c_str());
                            CHECK(rc == 0);
                        }
                        for (int fd : fds) ::close(fd);
                        return status;
                    };
                    CHECK(contradicts(seat_keep_out(ada_mem.parent_path(), {}, false).what, ada_mem.parent_path(), "directory"));
                    CHECK(contradicts(seat_keep_out(own_tmp.parent_path(), {}, false).what, own_tmp.parent_path(), "directory"));
                    CHECK(contradicts(seat_keep_out(own_tmp, {}, false).what, own_tmp, "is the AI's temporary directory"));
                    CHECK(contradicts(seat_keep_out(pat_home, {}, false).what, pat_home, "holds the AI's"));
                    CHECK(seat_keep_out(beside, {}, true).ok());
                    CHECK(fs::is_regular_file(ada_mem / "seat-keep-out"));
                    CHECK(fs::is_regular_file(own_tmp / "seat-keep-out"));
                    const auto bad_read = seat_keep_out(beside, {beside.string()}, false);
                    std::fprintf(stderr, "a read directory that is kept out, of a tool's run: %s\n", bad_read.what.c_str());
                    CHECK(!bad_read.ok() && bad_read.what.find(beside.string()) != std::string::npos);

                    // Its own directory is open to it, and the kept-out place beside it is not.
                    write_file(beside / "secret.txt", "KEPT_OUT");
                    write_file(ada_work / "own.txt", "OWN");
                    int probe_rc = -1;
                    CHECK(keep_out_start(beside, {},
                                         "test \"$(cat own.txt)\" = OWN || exit 3; if cat '" +
                                             fs::canonical(beside / "secret.txt").string() +
                                             "' 2>/dev/null; then echo LEAK_BESIDE; exit 4; fi",
                                         &probe_rc)
                              .is_ok());
                    CHECK(probe_rc == 0);
                    // Claude's temporary directory, in /tmp, is its own too: a kept-out /tmp is the same mistake.
                    {
                        drv::SessionConfig ccfg;
                        ccfg.session_id = "keep-out-tmp";
                        ccfg.ai_name = "ada";
                        ccfg.account = "acct1";
                        ccfg.harness = drv::Harness::Claude;
                        ccfg.binary = "/bin/sh";
                        ccfg.account_home = (prod_state / "harness/claude/ada").string();
                        ccfg.project_dir = ada_work.string();
                        drv::HarnessLaunchOptions clo;
                        clo.harness = ccfg.harness;
                        clo.wall.cwd = ccfg.project_dir;
                        std::map<std::string, std::string> cenv = {{"TMPDIR", ccfg.account_home + "/tmp"}, {"PATH", "/usr/bin:/bin"}};
                        {
                            auto kept = ccfg;
                            kept.keep_out = {"/tmp"};
                            auto kenv = cenv;
                            std::vector<std::string> cargv = {"/bin/sh", "-c", "true"};
                            std::vector<int> cfds;
                            CHECK(contradicts(custom_enf.wrap_driver(kept, clo, cargv, cfds, &kenv).message(), "/tmp", "holds the AI's"));
                            CHECK(cfds.empty());
                        }
                        for (int turn = 0; turn < 2; ++turn) {
                            std::vector<std::string> cargv = {"/bin/sh", "-c", "true"};
                            std::vector<int> cfds;
                            const auto cst = custom_enf.wrap_driver(ccfg, clo, cargv, cfds, &cenv);
                            if (!cst.is_ok()) std::fprintf(stderr, "Claude's temporary directory: %s\n", cst.message().c_str());
                            CHECK(cst.is_ok());
                            for (int fd : cfds) ::close(fd);
                            // Private at every start: the first pass leaves it 0755, as an AI could, and the second
                            // start puts it back.
                            const char* own_tmp = cenv.at("CLAUDE_CODE_TMPDIR").c_str();
                            struct stat tmp_st{};
                            CHECK(::stat(own_tmp, &tmp_st) == 0 && (tmp_st.st_mode & 07777) == 0700);
                            if (turn == 0) CHECK(::chmod(own_tmp, 0755) == 0);
                        }
                    }
#if defined(__APPLE__)
                    // A .git that is a file is not written, nor put aside.
                    {
                        std::error_code gec;
                        fs::rename(ada_work / ".git", ada_work / "was-git", gec);
                        write_file(ada_work / ".git", "gitdir: elsewhere\n");
                        int git_rc = -1;
                        CHECK(keep_out_start("/nonexistent-place", {},
                                             "if (echo x > .git) 2>/dev/null; then exit 5; fi; if mv .git g2 2>/dev/null; then "
                                             "exit 6; fi; if rm -f .git 2>/dev/null; then exit 7; fi",
                                             &git_rc)
                                  .is_ok());
                        CHECK(git_rc == 0);
                        fs::remove(ada_work / ".git", gec);
                        fs::rename(ada_work / "was-git", ada_work / ".git", gec);
                    }
#endif
                    fs::create_directories(ada_work / "deep/kept", ec);
                    const auto inside = keep_out_start(ada_work / "deep/kept", {});
#if defined(__APPLE__)
                    if (!inside.is_ok()) std::fprintf(stderr, "keep-out in the home: %s\n", inside.message().c_str());
                    CHECK(inside.is_ok());
#else
                    CHECK(!inside.is_ok() && inside.message().find("deny_inside") != std::string::npos);
#endif
                    // Layout C: empty account_home on Claude & Codex pins TMPDIR to <state>/tmp/ada inside the wall.
                    run_live_driver_case(drv::Harness::Claude, ".claude", "", "", true);
                    run_live_driver_case(drv::Harness::Codex, ".codex", "", "", true);

                    // F3: Harness binaries under home folders & Studio ~/.nexus/server/{harness-binaries,current/drivers}
                    // start and execute under the REAL kernel wall WITHOUT caller-supplied scfg.read_dirs!
                    {
                        const fs::path sdk_codex_dir = pat_home / "sdk/codex-0.153.4";
                        const fs::path sdk_codex_bin = sdk_codex_dir / "codex";
                        const fs::path hbins_dir = pat_home / ".nexus/server/harness-binaries";
                        const fs::path hbins_codex_bin = hbins_dir / "codex-0.153.4";
                        const fs::path rel_muse_root = pat_home / ".nexus/server/releases/1.0.80/drivers/muse";
                        const fs::path rel_muse_bin = rel_muse_root / "bin/muse";
                        const fs::path rel_muse_lib = rel_muse_root / "lib/runtime.txt";
                        const fs::path local_bin = pat_home / ".local/bin";
                        const fs::path sym_muse_bin = local_bin / "muse";
                        const fs::path srv_secret = pat_home / ".nexus/server/secrets/master.key";

                        for (const fs::path& d : {sdk_codex_dir, hbins_dir, rel_muse_bin.parent_path(),
                                                  rel_muse_lib.parent_path(), local_bin, srv_secret.parent_path()}) {
                            fs::create_directories(d, ec);
                            ::chmod(d.c_str(), 0755);
                        }
                        write_file(rel_muse_lib, "MUSE_SIBLING_LIB_OK");
                        write_file(srv_secret, "TOP_SECRET_SERVER_KEY");
                        fs::remove(pat_home / ".nexus/server/current", ec);
                        fs::create_directory_symlink("releases/1.0.80", pat_home / ".nexus/server/current", ec);
                        fs::remove(sym_muse_bin, ec);
                        fs::create_symlink(pat_home / ".nexus/server/current/drivers/muse/bin/muse", sym_muse_bin, ec);

                        const std::string bin_probe_body =
                            std::string("#!/bin/sh\nset -e\n"
                                        "if [ -n \"${EXPECT_SIBLING_LIB:-}\" ]; then\n"
                                        "  test \"$(cat \"$EXPECT_SIBLING_LIB\")\" = \"MUSE_SIBLING_LIB_OK\"\n"
                                        "  if echo bad > \"$EXPECT_SIBLING_LIB\" 2>/dev/null; then echo LEAK_DRV_WRITE; exit 31; fi\n"
                                        "fi\n"
                                        "if [ -n \"${EXPECT_RO_BIN_SELF:-}\" ]; then\n"
                                        "  if echo bad >> \"$EXPECT_RO_BIN_SELF\" 2>/dev/null; then echo LEAK_HBIN_WRITE; exit 32; fi\n"
                                        "fi\n"
                                        "for bad in \"") +
                            fs::canonical(srv_secret).string() + "\" \"" +
                            fs::canonical(sib_harn_sec).string() + "\" \"" +
                            fs::canonical(vault_sec).string() + "\"; do\n"
                            "  if (exec 3<\"$bad\") 2>/dev/null; then echo \"LEAK_SRV_READ:$bad\"; exit 33; fi\n"
                            "  if (exec 3>>\"$bad\") 2>/dev/null; then echo \"LEAK_SRV_WRITE:$bad\"; exit 34; fi\n"
                            "done\n"
                            "if ls \"" + fs::canonical(pat_home / ".nexus/server").string() +
                            "\" >/dev/null 2>&1; then echo LEAK_SRV_READDIR; exit 35; fi\n"
                            "echo F3_BIN_WALL_OK\n";

                        for (const fs::path& bp : {sdk_codex_bin, hbins_codex_bin, rel_muse_bin}) {
                            write_file(bp, bin_probe_body);
                            ::chmod(bp.c_str(), 0755);
                        }

                        struct F3Case {
                            drv::Harness h;
                            std::string bin_path;
                            std::string sibling_lib;
                            std::string ro_self;
                        };
                        const std::vector<F3Case> f3_cases = {
                            {drv::Harness::Codex, sdk_codex_bin.string(), "", ""},
                            {drv::Harness::Codex, hbins_codex_bin.string(), "", fs::canonical(hbins_codex_bin).string()},
                            {drv::Harness::Muse, sym_muse_bin.string(), fs::canonical(rel_muse_lib).string(), ""},
                        };
                        for (std::size_t idx = 0; idx < f3_cases.size(); ++idx) {
                            const auto& fc = f3_cases[idx];
                            const std::string hstr(drv::harness_name(fc.h));
                            const fs::path f3_home = prod_state / "harness" / hstr / "ada";
                            if (fc.h == drv::Harness::Muse) {
                                fs::create_directories(f3_home, ec);
                                ::chmod(f3_home.c_str(), 0700);
                                CHECK(drv::write_muse_room(f3_home.string(), false).is_ok());
                            }
                            drv::SessionConfig f3_cfg;
                            f3_cfg.session_id = "f3-bin-" + std::to_string(idx);
                            f3_cfg.ai_name = "ada";
                            f3_cfg.account = "acct1";
                            f3_cfg.harness = fc.h;
                            f3_cfg.binary = fc.bin_path;
                            f3_cfg.account_home = f3_home.string();
                            f3_cfg.project_dir = ada_work.string();
                            f3_cfg.memory_dir = ada_mem.string();
                            // Intentionally empty read_dirs: wrap_driver must grant the resolved binary directory!
                            f3_cfg.read_dirs.clear();

                            drv::HarnessLaunchOptions f3_lopts;
                            f3_lopts.harness = fc.h;
                            f3_lopts.binary = fc.bin_path;
                            f3_lopts.account_home = f3_cfg.account_home;
                            f3_lopts.wall.admin = false;
                            f3_lopts.wall.cwd = fc.h == drv::Harness::Muse ? (f3_home / "room").string()
                                                                           : f3_cfg.project_dir;
                            f3_lopts.wall.memory_dir = f3_cfg.memory_dir;
                            f3_lopts.base_env = {{"PATH", "/usr/bin:/bin"}};

                            drv::HarnessLaunchSpec f3_spec;
                            CHECK(drv::build_launch_spec(f3_lopts, f3_spec).is_ok());
                            std::vector<int> f3_pfds;
                            const auto f3_wst = custom_enf.wrap_driver(f3_cfg, f3_lopts, f3_spec.argv, f3_pfds, &f3_spec.env);
                            CHECK(f3_wst.is_ok());
                            if (!f3_wst.is_ok()) {
                                std::fprintf(stderr, "F3 wrap_driver(%s) failed: %s\n",
                                             fc.bin_path.c_str(), f3_wst.message().c_str());
                                continue;
                            }
                            if (!fc.sibling_lib.empty()) f3_spec.env["EXPECT_SIBLING_LIB"] = fc.sibling_lib;
                            if (!fc.ro_self.empty()) f3_spec.env["EXPECT_RO_BIN_SELF"] = fc.ro_self;
                            core::held::SpawnRequest f3_sreq;
                            f3_sreq.directory = f3_spec.cwd;
                            f3_sreq.argv = f3_spec.argv;
                            f3_sreq.inherit_environment = false;
                            for (const auto& [k, v] : f3_spec.env) f3_sreq.environment.push_back(k + "=" + v);
                            for (int pfd : f3_pfds) {
                                f3_sreq.channels.push_back(
                                    {{pfd}, "plan", core::platform::Handle(::dup(pfd)), core::platform::Handle(pfd)});
                            }
                            std::string f3_out;
                            const int f3_rc = run_wrapped_spawn(f3_sreq, f3_out);
                            CHECK(f3_rc == 0);
                            if (f3_rc != 0) {
                                std::fprintf(stderr, "F3 live (%s) failed rc=%d: %s\n",
                                             fc.bin_path.c_str(), f3_rc, f3_out.c_str());
                            }
                            CHECK(f3_out.find("F3_BIN_WALL_OK") != std::string::npos);
                        }

                        // F3 single-file EXECFILE live kernel wall probe:
                        // A regular executable at <pat_home>/.local/bin/muse-standalone executes and reads itself,
                        // while ls <pat_home>/.local/bin, executing/reading sibling <pat_home>/.local/bin/sibling-tool,
                        // and executing ungranted <pat_home>/ungranted/tool ALL FAIL inside the live OS wall!
                        {
                            const fs::path local_bin_dir = pat_home / ".local/bin";
                            const fs::path ungranted_dir = pat_home / "ungranted";
                            fs::create_directories(local_bin_dir, ec);
                            fs::create_directories(ungranted_dir, ec);
                            const fs::path sib_tool = local_bin_dir / "sibling-tool";
                            const fs::path ung_tool = ungranted_dir / "tool";
                            const fs::path muse_solo = local_bin_dir / "muse-standalone";
                            write_file(sib_tool, "#!/bin/sh\necho LEAK_SIBLING_EXEC\nexit 0\n");
                            ::chmod(sib_tool.c_str(), 0755);
                            write_file(ung_tool, "#!/bin/sh\necho LEAK_UNGRANTED_EXEC\nexit 0\n");
                            ::chmod(ung_tool.c_str(), 0755);
                            write_file(
                                muse_solo,
                                "#!/bin/sh\nset -e\n"
                                "cat \"$0\" >/dev/null\n"
                                "if ls \"" + fs::canonical(local_bin_dir).string() +
                                    "\" >/dev/null 2>&1; then echo LEAK_LOCAL_BIN_LS; exit 51; fi\n"
                                "if (exec 3<\"" + fs::canonical(sib_tool).string() +
                                    "\") 2>/dev/null; then echo LEAK_SIBLING_READ; exit 52; fi\n"
                                "if \"" + fs::canonical(sib_tool).string() +
                                    "\" >/dev/null 2>&1; then echo LEAK_SIBLING_RUN; exit 53; fi\n"
                                "if \"" + fs::canonical(ung_tool).string() +
                                    "\" >/dev/null 2>&1; then echo LEAK_UNGRANTED_RUN; exit 54; fi\n"
                                "echo F3_EXECFILE_WALL_OK\n");
                            ::chmod(muse_solo.c_str(), 0755);

                            const fs::path solo_home = prod_state / "harness/muse/ada";
                            fs::create_directories(solo_home, ec);
                            ::chmod(solo_home.c_str(), 0700);
                            CHECK(drv::write_muse_room(solo_home.string(), false).is_ok());

                            drv::SessionConfig solo_cfg;
                            solo_cfg.session_id = "f3-solo-muse";
                            solo_cfg.ai_name = "ada";
                            solo_cfg.account = "acct1";
                            solo_cfg.harness = drv::Harness::Muse;
                            solo_cfg.binary = muse_solo.string();
                            solo_cfg.account_home = solo_home.string();
                            solo_cfg.project_dir = ada_work.string();
                            solo_cfg.memory_dir = ada_mem.string();
                            solo_cfg.read_dirs.clear();

                            drv::HarnessLaunchOptions solo_lo;
                            solo_lo.harness = drv::Harness::Muse;
                            solo_lo.binary = muse_solo.string();
                            solo_lo.account_home = solo_cfg.account_home;
                            solo_lo.wall.admin = false;
                            solo_lo.wall.cwd = (solo_home / "room").string();
                            solo_lo.wall.memory_dir = solo_cfg.memory_dir;
                            solo_lo.base_env = {{"PATH", "/usr/bin:/bin"}};

                            drv::HarnessLaunchSpec solo_spec;
                            CHECK(drv::build_launch_spec(solo_lo, solo_spec).is_ok());
                            std::vector<int> solo_pfds;
                            const auto solo_wst =
                                custom_enf.wrap_driver(solo_cfg, solo_lo, solo_spec.argv, solo_pfds, &solo_spec.env);
                            CHECK(solo_wst.is_ok());
                            if (solo_wst.is_ok()) {
                                core::held::SpawnRequest solo_sreq;
                                solo_sreq.directory = solo_spec.cwd;
                                solo_sreq.argv = solo_spec.argv;
                                solo_sreq.inherit_environment = false;
                                for (const auto& [k, v] : solo_spec.env) solo_sreq.environment.push_back(k + "=" + v);
                                for (int pfd : solo_pfds) {
                                    solo_sreq.channels.push_back(
                                        {{pfd}, "plan", core::platform::Handle(::dup(pfd)), core::platform::Handle(pfd)});
                                }
                                std::string solo_out;
                                const int solo_rc = run_wrapped_spawn(solo_sreq, solo_out);
                                if (solo_rc != 0) {
                                    std::fprintf(stderr, "F3 single-file probe failed rc=%d: %s\n",
                                                 solo_rc, solo_out.c_str());
                                }
                                CHECK(solo_rc == 0);
                                CHECK(solo_out.find("F3_EXECFILE_WALL_OK") != std::string::npos);
                            }
                        }

                        // Negative: binaries placed directly in login_home, ~/.ssh, ~/Documents, or ~/.nexus/server/secrets
                        // are NEVER auto-granted and wrap_driver refuses them with bad_read!
                        for (const fs::path& bad_bin : {pat_home / "direct_root_bin",
                                                        pat_ssh / "evil_bin",
                                                        pat_docs / "evil_bin",
                                                        pat_home / ".nexus/server/secrets/evil_bin"}) {
                            write_file(bad_bin, "#!/bin/sh\nexit 0\n");
                            ::chmod(bad_bin.c_str(), 0755);
                            drv::SessionConfig bad_bcfg;
                            bad_bcfg.session_id = "f3-bad-bin";
                            bad_bcfg.ai_name = "ada";
                            bad_bcfg.account = "acct1";
                            bad_bcfg.harness = drv::Harness::Codex;
                            bad_bcfg.binary = bad_bin.string();
                            bad_bcfg.account_home = (prod_state / "harness/codex/ada").string();
                            bad_bcfg.project_dir = ada_work.string();
                            drv::HarnessLaunchOptions bad_lo;
                            bad_lo.harness = drv::Harness::Codex;
                            bad_lo.binary = bad_bin.string();
                            bad_lo.account_home = bad_bcfg.account_home;
                            bad_lo.wall.cwd = ada_work.string();
                            std::vector<std::string> bad_argv = {bad_bin.string()};
                            std::vector<int> bad_fds;
                            CHECK(!custom_enf.wrap_driver(bad_bcfg, bad_lo, bad_argv, bad_fds).is_ok());
                            CHECK(bad_fds.empty());
                            fs::remove(bad_bin, ec);
                        }

                        // Item 6: Verify mig_sec survived every walled rm/rmdir probe intact, AND verify a walled AI
                        // cannot pre-create or symlink-squat <state_dir>/migration before seeding runs!
                        {
                            std::ifstream mig_in(mig_sec);
                            std::string mig_got((std::istreambuf_iterator<char>(mig_in)),
                                                std::istreambuf_iterator<char>());
                            CHECK(mig_got == "FORBIDDEN_SECRET");

                            const fs::path fresh_st = root / "pre_mig_squat_state";
                            const fs::path fresh_work = fresh_st / "work/ada";
                            const fs::path fresh_home = fresh_st / "harness/codex/ada";
                            fs::create_directories(fresh_work, ec);
                            ::chmod(fresh_work.c_str(), 0700);
                            const fs::path squat_sh = drv_bin_dir / "squat_mig.sh";
                            write_file(squat_sh,
                                       "#!/bin/sh\nset -e\n"
                                       "if mkdir \"" + fs::canonical(fresh_st).string() +
                                           "/migration\" 2>/dev/null; then echo LEAK_MKDIR_MIG; exit 41; fi\n"
                                       "if ln -s /tmp \"" + fs::canonical(fresh_st).string() +
                                           "/migration\" 2>/dev/null; then echo LEAK_LN_MIG; exit 42; fi\n"
                                       "echo NO_MIG_SQUAT_OK\n");
                            ::chmod(squat_sh.c_str(), 0755);
                            engine::PlatformWallEnforcer fresh_enf(
                                fresh_st.string(), {}, pat_home.string(), prod_core.string());
                            drv::SessionConfig sq_cfg;
                            sq_cfg.session_id = "sq-mig";
                            sq_cfg.ai_name = "ada";
                            sq_cfg.account = "acct1";
                            sq_cfg.harness = drv::Harness::Codex;
                            sq_cfg.binary = squat_sh.string();
                            sq_cfg.account_home = fresh_home.string();
                            sq_cfg.project_dir = fresh_work.string();
                            drv::HarnessLaunchOptions sq_lo;
                            sq_lo.harness = drv::Harness::Codex;
                            sq_lo.binary = squat_sh.string();
                            sq_lo.account_home = fresh_home.string();
                            sq_lo.wall.cwd = fresh_work.string();
                            sq_lo.base_env = {{"PATH", "/usr/bin:/bin"}};
                            drv::HarnessLaunchSpec sq_spec;
                            CHECK(drv::build_launch_spec(sq_lo, sq_spec).is_ok());
                            std::vector<int> sq_fds;
                            CHECK(fresh_enf.wrap_driver(sq_cfg, sq_lo, sq_spec.argv, sq_fds, &sq_spec.env).is_ok());
                            core::held::SpawnRequest sq_req;
                            sq_req.directory = fresh_work.string();
                            sq_req.argv = sq_spec.argv;
                            sq_req.inherit_environment = false;
                            for (const auto& [k, v] : sq_spec.env) sq_req.environment.push_back(k + "=" + v);
                            for (int pfd : sq_fds) {
                                sq_req.channels.push_back(
                                    {{pfd}, "plan", core::platform::Handle(::dup(pfd)), core::platform::Handle(pfd)});
                            }
                            std::string sq_out;
                            CHECK(run_wrapped_spawn(sq_req, sq_out) == 0);
                            CHECK(sq_out.find("NO_MIG_SQUAT_OK") != std::string::npos);
                            CHECK(!fs::exists(fresh_st / "migration"));
                        }

                        // Item 1: Reproduce macOS /var/folders -> /private/var/folders symlinked login_home prefix on
                        // wrap_driver with unresolved scfg.read_dirs = {h_rowan.string()} (lines 1941 & 1979)!
                        {
                            const fs::path real_pv = root / "mac_private_var";
                            const fs::path sym_v = root / "mac_var";
                            fs::create_directories(real_pv / "Users/pat/.nexus/work/rowan", ec);
                            fs::create_directories(real_pv / "Users/pat/.nexus/server/harness/claude/rowan", ec);
                            ::chmod((real_pv / "Users/pat/.nexus/work/rowan").c_str(), 0700);
                            ::chmod((real_pv / "Users/pat/.nexus/server/harness/claude/rowan").c_str(), 0700);
                            fs::create_directory_symlink("mac_private_var", sym_v, ec);
                            const fs::path sym_pat = sym_v / "Users/pat";
                            const fs::path sym_h_rowan = sym_pat / ".nexus/server/harness/claude/rowan";
                            engine::PlatformWallEnforcer sym_enf(
                                (sym_pat / ".nexus").string(), {}, sym_pat.string(),
                                (sym_pat / ".nexus/core").string());
                            drv::SessionConfig sym_rcfg;
                            sym_rcfg.session_id = "sym-rowan";
                            sym_rcfg.ai_name = "rowan";
                            sym_rcfg.account = "glenn-shared";
                            sym_rcfg.harness = drv::Harness::Claude;
                            sym_rcfg.account_home = sym_h_rowan.string();
                            sym_rcfg.project_dir = (sym_pat / ".nexus/work/rowan").string();
                            sym_rcfg.read_dirs = {sym_h_rowan.string()};
                            drv::HarnessLaunchOptions sym_lo;
                            sym_lo.wall.cwd = sym_rcfg.project_dir;
                            std::vector<std::string> sym_a = {"/bin/sh"};
                            std::vector<int> sym_fds;
                            const auto sym_st = sym_enf.wrap_driver(sym_rcfg, sym_lo, sym_a, sym_fds);
                            if (!sym_st.is_ok()) {
                                std::fprintf(stderr, "Item 1 symlinked login_home wrap_driver failed: %s\n",
                                             sym_st.message().c_str());
                            }
                            CHECK(sym_st.is_ok());
                            for (int fd : sym_fds) ::close(fd);

                            // Also verify unnamed seat==driver (line 1979) and cross-seat refusals (lines 1950 & 1957)
                            // under the same symlinked login_home prefix.
                            const fs::path sym_h_stella = sym_pat / ".nexus/server/harness/claude/stella";
                            fs::create_directories(real_pv / "Users/pat/.nexus/server/harness/claude/stella", ec);
                            ::chmod((real_pv / "Users/pat/.nexus/server/harness/claude/stella").c_str(), 0700);
                            {
                                drv::SessionConfig bad_rcfg = sym_rcfg;
                                bad_rcfg.read_dirs = {sym_h_stella.string()};
                                std::vector<std::string> ba = {"/bin/sh"};
                                std::vector<int> bfds;
                                CHECK(!sym_enf.wrap_driver(bad_rcfg, sym_lo, ba, bfds).is_ok());
                                CHECK(bfds.empty());
                            }
                            for (const auto& [uname, uharn] :
                                 std::vector<std::pair<std::string, drv::Harness>>{
                                     {"claude", drv::Harness::Claude},
                                     {"codex", drv::Harness::Codex}}) {
                                const std::string hname(drv::harness_name(uharn));
                                fs::create_directories(real_pv / "Users/pat/.nexus/work" / uname, ec);
                                fs::create_directories(real_pv / "Users/pat/.nexus/server/harness" / hname / uname, ec);
                                ::chmod((real_pv / "Users/pat/.nexus/work" / uname).c_str(), 0700);
                                ::chmod((real_pv / "Users/pat/.nexus/server/harness" / hname / uname).c_str(), 0700);
                                const fs::path sym_udir = sym_pat / ".nexus/server/harness" / hname / uname;
                                drv::SessionConfig sym_ucfg;
                                sym_ucfg.session_id = "sym-" + uname;
                                sym_ucfg.ai_name = uname;
                                sym_ucfg.account = "glenn-shared";
                                sym_ucfg.harness = uharn;
                                sym_ucfg.account_home = sym_udir.string();
                                sym_ucfg.project_dir = (sym_pat / ".nexus/work" / uname).string();
                                sym_ucfg.read_dirs = {sym_udir.string()};
                                drv::HarnessLaunchOptions sym_ulo;
                                sym_ulo.wall.cwd = sym_ucfg.project_dir;
                                std::vector<std::string> ua = {"/bin/sh"};
                                std::vector<int> ufds;
                                CHECK(sym_enf.wrap_driver(sym_ucfg, sym_ulo, ua, ufds).is_ok());
                                for (int fd : ufds) ::close(fd);
                            }
                        }

                        // Item 3: Standalone PlatformWallEnforcer with NO set_login_seed_policy installed refuses to
                        // seed during wrap_driver; installing policy enables seeding ONLY for the designated AI!
                        {
                            const fs::path pol_st = root / "pol_default_off_state";
                            fs::create_directories(pol_st / "accounts/codex-pol/.codex", ec);
                            write_file(pol_st / "accounts/codex-pol/.codex/auth.json", R"({"tok":"pol-ok"})");
                            fs::create_directories(pol_st / "work/ada", ec);
                            ::chmod((pol_st / "work/ada").c_str(), 0700);
                            engine::PlatformWallEnforcer pol_enf(
                                pol_st.string(), {}, pat_home.string(), prod_core.string());
                            drv::SessionConfig p_cfg;
                            p_cfg.session_id = "pol-ada";
                            p_cfg.ai_name = "ada";
                            p_cfg.account = "codex-pol";
                            p_cfg.harness = drv::Harness::Codex;
                            p_cfg.account_home = (pol_st / "harness/codex/ada").string();
                            p_cfg.project_dir = (pol_st / "work/ada").string();
                            drv::HarnessLaunchOptions p_lo;
                            p_lo.wall.cwd = p_cfg.project_dir;
                            {
                                std::vector<std::string> pa = {"/bin/sh"};
                                std::vector<int> pf;
                                CHECK(pol_enf.wrap_driver(p_cfg, p_lo, pa, pf).is_ok());
                                for (int fd : pf) ::close(fd);
                            }
                            CHECK(!fs::exists(pol_st / "harness/codex/ada/.codex/auth.json"));
                            CHECK(!fs::exists(pol_st / "migration/login-seeded/codex-pol"));

                            pol_enf.set_login_seed_policy(
                                [](std::string_view acct, std::string_view ai, std::vector<std::string>& out_ais) {
                                    out_ais = {"ada"};
                                    return acct == "codex-pol" && ai == "ada";
                                });
                            {
                                std::vector<std::string> pa = {"/bin/sh"};
                                std::vector<int> pf;
                                CHECK(pol_enf.wrap_driver(p_cfg, p_lo, pa, pf).is_ok());
                                for (int fd : pf) ::close(fd);
                            }
                            CHECK(fs::exists(pol_st / "harness/codex/ada/.codex/auth.json"));
                        }

                        // Item 2 & Item 4 (UnifiedServerEngine end-to-end):
                        // - [stella, aurora] share primary account "aurora": aurora is SECOND in roster AND stella
                        //   starts FIRST while aurora starts SECOND -> stella gets NO seed, aurora DOES get seeded!
                        // - [alice, bob]: alice has ["primary-p", "shared-s"], bob has ["shared-s"] -> alice starts
                        //   FIRST, bob starts SECOND -> bob (primary) gets "shared-s", NOT alice!
                        // - Copy failure after O_EXCL marker claim (pre-planted non-dir at destination .codex) records
                        //   "failed\t<ai>\t<provider>" in marker AND surfaces Starlark-rendered notice in transcript
                        //   and <state>/migration/login-seed-notices.txt!
                        {
                            const fs::path eng_st = root / "eng_f2_f4_state";
                            fs::create_directories(eng_st / "nexus-config", ec);
                            write_file(
                                eng_st / "nexus-config/accounts.json",
                                R"({"version":3,"owner":"pat","accounts":[)"
                                R"({"name":"claude-adm","provider":"claude","billing":"subscription"},)"
                                R"({"name":"aurora","provider":"codex","billing":"subscription"},)"
                                R"({"name":"primary-p","provider":"grok","billing":"subscription"},)"
                                R"({"name":"shared-s","provider":"grok","billing":"subscription"},)"
                                R"({"name":"orphan-acct","provider":"codex","billing":"subscription"},)"
                                R"({"name":"preheld-cx","provider":"codex","billing":"subscription"},)"
                                R"({"name":"broken-cx","provider":"codex","billing":"subscription"}]})");
                            write_file(
                                eng_st / "nexus-config/ais.json",
                                R"({"version":2,"ais":[)"
                                R"({"name":"rowan","accounts":["claude-adm"],"admin":true},)"
                                R"({"name":"stella","accounts":["aurora"],"admin":false},)"
                                R"({"name":"aurora","accounts":["aurora"],"admin":false},)"
                                R"({"name":"alice","accounts":["primary-p","shared-s","orphan-acct"],"admin":false},)"
                                R"({"name":"bob","accounts":["shared-s"],"admin":false},)"
                                R"({"name":"preheld","accounts":["preheld-cx"],"admin":false},)"
                                R"({"name":"iris","accounts":["broken-cx"],"admin":false}]})");
                            fs::create_directories(eng_st / "accounts/aurora/.codex", ec);
                            write_file(eng_st / "accounts/aurora/.codex/auth.json", R"({"tok":"for-aurora-only"})");
                            fs::create_directories(eng_st / "accounts/shared-s/.grok", ec);
                            write_file(eng_st / "accounts/shared-s/.grok/auth.json", R"({"oidc":"for-bob-only"})");
                            // Item 2: orphan-acct has a ready v1 login, but NO AI has orphan-acct as primary!
                            fs::create_directories(eng_st / "accounts/orphan-acct/.codex", ec);
                            write_file(eng_st / "accounts/orphan-acct/.codex/auth.json", R"({"tok":"no-winner-never-seed"})");
                            // Item 3: preheld already holds its own .codex/auth.json in its destination home!
                            fs::create_directories(eng_st / "accounts/preheld-cx/.codex", ec);
                            write_file(eng_st / "accounts/preheld-cx/.codex/auth.json", R"({"tok":"old-v1-ignored"})");
                            fs::create_directories(eng_st / "harness/codex/preheld/.codex", ec);
                            ::chmod((eng_st / "harness/codex/preheld").c_str(), 0700);
                            ::chmod((eng_st / "harness/codex/preheld/.codex").c_str(), 0700);
                            write_file(eng_st / "harness/codex/preheld/.codex/auth.json", R"({"tok":"already-signed-in"})");
                            ::chmod((eng_st / "harness/codex/preheld/.codex/auth.json").c_str(), 0600);
                            fs::create_directories(eng_st / "accounts/broken-cx/.codex", ec);
                            write_file(eng_st / "accounts/broken-cx/.codex/auth.json", R"({"tok":"cannot-copy"})");
                            // Pre-plant a regular file where iris's .codex directory must be created so copy fails
                            // AFTER O_EXCL claims migration/login-seeded/broken-cx!
                            fs::create_directories(eng_st / "harness/codex/iris", ec);
                            ::chmod((eng_st / "harness/codex/iris").c_str(), 0700);
                            write_file(eng_st / "harness/codex/iris/.codex", "NOT_A_DIRECTORY");

                            drv::MockProcessHost mhost;
                            engine::EngineConfig ecfg;
                            ecfg.state_dir = eng_st.string();
#if defined(NEXUS_REPO_ROOT)
                            ecfg.repo_root = NEXUS_REPO_ROOT;
#endif
                            ecfg.driver_process_host_override = &mhost;
                            engine::UnifiedServerEngine ueng(ecfg);
                            CHECK(ueng.open().ok());

                            auto start_seat = [&](const std::string& sid, const std::string& ai,
                                                  const std::string& acct, drv::Harness h, bool further = false) {
                                const std::string hstr(drv::harness_name(h));
                                const fs::path wdir = eng_st / "work" / ai;
                                fs::create_directories(wdir, ec);
                                ::chmod(wdir.c_str(), 0700);
                                drv::SessionConfig sc;
                                sc.session_id = sid;
                                sc.ai_name = ai;
                                sc.account = acct;
                                sc.harness = h;
                                sc.binary = "/bin/sh";
                                sc.account_home = further ? (eng_st / "harness-accounts" / hstr / ai / acct).string()
                                                          : (eng_st / "harness" / hstr / ai).string();
                                sc.project_dir = wdir.string();
                                CHECK(ueng.drivers().create_or_update_session(sc).is_ok());
                                return ueng.drivers().start_driver(sid);
                            };

                            // 1) stella starts FIRST (not name-matching), aurora starts SECOND (name-matching):
                            CHECK(start_seat("s-stella", "stella", "aurora", drv::Harness::Codex).is_ok());
                            CHECK(!fs::exists(eng_st / "harness/codex/stella/.codex/auth.json"));
                            CHECK(!fs::exists(eng_st / "migration/login-seeded/aurora"));

                            CHECK(start_seat("s-aurora", "aurora", "aurora", drv::Harness::Codex).is_ok());
                            CHECK(fs::exists(eng_st / "harness/codex/aurora/.codex/auth.json"));
                            {
                                std::ifstream in(eng_st / "migration/login-seeded/aurora");
                                std::string m((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                                CHECK(m == "aurora\n");
                            }

                            // 2) alice FIRST, on her secondary account "shared-s" in the home that is primary-p's: refused.
                            //    bob starts SECOND:
                            const auto second_login = start_seat("s-alice-sec", "alice", "shared-s", drv::Harness::Grok);
                            CHECK(!second_login.is_ok() &&
                                  second_login.message().find("grok home is another account's") != std::string::npos);
                            CHECK(!fs::exists(eng_st / "harness/grok/alice/.grok/auth.json"));
                            CHECK(!fs::exists(eng_st / "migration/login-seeded/shared-s"));

                            CHECK(start_seat("s-bob", "bob", "shared-s", drv::Harness::Grok).is_ok());
                            CHECK(fs::exists(eng_st / "harness/grok/bob/.grok/auth.json"));

                            // Item 2: an account that is no AI's default ("orphan-acct") goes to the first AI that lists it.
                            CHECK(nexus::app::migration::designated_login_seed_recipient(
                                      "orphan-acct",
                                      {"rowan", "stella", "aurora", "alice", "bob", "preheld", "iris"},
                                      {"claude-adm", "aurora", "aurora", "primary-p", "shared-s", "preheld-cx", "broken-cx"})
                                      .empty());
                            CHECK(start_seat("s-alice-orphan", "alice", "orphan-acct", drv::Harness::Codex, /*further=*/true).is_ok());
                            CHECK(fs::exists(eng_st / "harness-accounts/codex/alice/orphan-acct/.codex/auth.json"));
                            CHECK(!fs::exists(eng_st / "harness/codex/alice"));
                            CHECK(fs::exists(eng_st / "migration/login-seeded/orphan-acct"));

                            // Item 3: AI ("preheld") that ALREADY holds its own login preserves it intact, creates NO
                            // "failed" marker, and emits ZERO failure notice!
                            CHECK(start_seat("s-preheld", "preheld", "preheld-cx", drv::Harness::Codex).is_ok());
                            {
                                std::ifstream pin(eng_st / "harness/codex/preheld/.codex/auth.json");
                                std::string pgot((std::istreambuf_iterator<char>(pin)), std::istreambuf_iterator<char>());
                                CHECK(pgot == R"({"tok":"already-signed-in"})");
                            }
                            CHECK(!fs::exists(eng_st / "migration/login-seeded/preheld-cx"));
                            CHECK(ueng.announce_failed_login_seeds() == 0);
                            CHECK(!fs::exists(eng_st / "migration/login-seed-notices.txt"));

                            // Item 4: Copy failure on iris ("broken-cx") while NEITHER iris NOR admin ("rowan") is live:
                            //   (i) login-seed-notices.txt records the notice ONCE (no duplicate appends across starts/calls);
                            //   (ii) live non-admin AIs (bob, aurora, preheld) receive ZERO notice of iris's failure;
                            //   (iii) once admin ("s-rowan") opens, tick_bus() delivers the notice ONCE and stays quiet!
                            bool iris_failed_flag = false;
                            engine::PlatformWallEnforcer::seed_harness_login_once(
                                eng_st.string(), {}, drv::Harness::Codex, "broken-cx", "iris",
                                (eng_st / "harness/codex/iris").string(),
                                {"rowan", "stella", "aurora", "alice", "bob", "preheld", "iris"}, &iris_failed_flag);
                            CHECK(iris_failed_flag);
                            {
                                std::ifstream in(eng_st / "migration/login-seeded/broken-cx");
                                std::string m((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                                CHECK(m == "failed\tiris\tcodex\n");
                            }
                            // Neither iris nor rowan is live yet: 0 sessions told even across repeated checks & starts!
                            CHECK(ueng.announce_failed_login_seeds() == 0);
                            CHECK(ueng.announce_failed_login_seeds() == 0);
                            CHECK(start_seat("s-bob-2", "bob", "shared-s", drv::Harness::Grok).is_ok());
                            for (const char* non_adm_sid : {"s-bob", "s-bob-2", "s-aurora", "s-preheld"}) {
                                const auto* s = ueng.drivers().session(non_adm_sid);
                                CHECK(s != nullptr && s->transcript.empty());
                            }
                            auto count_lines_with = [](const fs::path& p, std::string_view needle) {
                                std::ifstream in(p);
                                std::string line;
                                std::size_t n = 0;
                                while (std::getline(in, line)) {
                                    if (line.find(needle) != std::string::npos) ++n;
                                }
                                return n;
                            };
                            CHECK(count_lines_with(
                                      eng_st / "migration/login-seed-notices.txt",
                                      "nexus could not copy the saved codex sign-in for account broken-cx into iris's home") == 1);

                            // Now admin session "s-rowan" becomes live: tick_bus() delivers the waiting notice ONCE!
                            {
                                drv::SessionConfig adm_sc;
                                adm_sc.session_id = "s-rowan";
                                adm_sc.ai_name = "rowan";
                                adm_sc.account = "claude-adm";
                                adm_sc.harness = drv::Harness::Claude;
                                adm_sc.binary = "/bin/sh";
                                adm_sc.account_home = (eng_st / "harness/claude/rowan").string();
                                adm_sc.project_dir = (eng_st / "work/rowan").string();
                                fs::create_directories(adm_sc.project_dir, ec);
                                CHECK(ueng.drivers().create_or_update_session(adm_sc).is_ok());
                            }
                            (void)ueng.tick_bus();
                            const auto* adm_snap = ueng.drivers().session("s-rowan");
                            CHECK(adm_snap != nullptr);
                            if (adm_snap != nullptr) {
                                std::size_t star_hits = 0;
                                for (const auto& tr : adm_snap->transcript) {
                                    if (tr.text.find("nexus could not copy the saved codex sign-in for account broken-cx into iris's home") !=
                                        std::string::npos) {
                                        ++star_hits;
                                    }
                                }
                                CHECK(star_hits == 1);
                            }
                            // Non-admin bob STILL received zero notice, receipt file STILL has 1 line, and re-running is 0:
                            CHECK(ueng.drivers().session("s-bob")->transcript.empty());
                            CHECK(count_lines_with(
                                      eng_st / "migration/login-seed-notices.txt",
                                      "nexus could not copy the saved codex sign-in for account broken-cx into iris's home") == 1);
                            CHECK(ueng.announce_failed_login_seeds() == 0);
                            ueng.close();
                        }
                    }
                }

                // 3) One-time upgrade seeding of allow-listed vendor login files into per-AI harness/<driver>/<seat>:
                //    - Two AIs (stella, aurora) sharing codex-shared each get 0600 .codex/auth.json once;
                //      non-login files (config.toml, settings.json, brain/) and Claude tokens are never copied;
                //    - v1 ~/.nexus/server/harness/<driver>/<account> is also discovered;
                //    - Symlinked or >1 MiB login files in the old shared folder are skipped via O_NOFOLLOW;
                //    - Modifying the old shared folder after seeding never overwrites the AI's login!
                {
                    const fs::path upg_state = root / "upg_state";
                    fs::create_directories(upg_state / "accounts/codex-shared/.codex", ec);
                    write_file(upg_state / "accounts/codex-shared/.codex/auth.json", R"({"tok":"v1-codex"})");
                    write_file(upg_state / "accounts/codex-shared/.codex/config.toml", "ignored = true\n");
                    fs::create_directories(pat_home / ".nexus/server/harness/antigravity/agy-shared/.gemini/antigravity-cli/brain", ec);
                    write_file(pat_home / ".nexus/server/harness/antigravity/agy-shared/.gemini/antigravity-cli/antigravity-oauth-token",
                               R"({"access_token":"v1-agy"})");
                    write_file(pat_home / ".nexus/server/harness/antigravity/agy-shared/.gemini/antigravity-cli/settings.json",
                               R"({"ignored":1})");
                    fs::create_directories(upg_state / "accounts/claude-shared", ec);
                    write_file(upg_state / "accounts/claude-shared/verified-claude.json", R"({"secret":"vault-only"})");

                    const std::vector<std::string> all_ais = {"stella", "aurora", "bob", "alice", "emma", "rowan"};

                    // Not an import, or one of another v1: the logins under the person's home are v1's, and stay there.
                    for (const char* receipt : {"", "nexus-import 1\nfrom\t1\t/made/up/other\n"}) {
                        const fs::path fresh = root / "never_imported", dst = fresh / "harness/antigravity/emma";
                        fs::create_directories(fresh, ec);
                        if (*receipt != 0) write_file(fresh / "import-receipt", receipt);
                        engine::PlatformWallEnforcer::seed_harness_login_once(
                            fresh.string(), pat_home.string(), drv::Harness::Antigravity, "agy-shared", "emma", dst.string(), all_ais);
                        CHECK(!fs::exists(dst / ".gemini/antigravity-cli/antigravity-oauth-token"));
                        CHECK(!fs::exists(fresh / "migration/login-seeded/agy-shared"));
                    }
                    write_file(upg_state / "import-receipt", "nexus-import 1\nfrom\t1\t" + (pat_home / ".nexus/server").string() + "\n");

                    // F2: First AI (stella) claims codex-shared; second AI (aurora) gets NO copied login, and marker
                    // lives in <upg_state>/migration/login-seeded/codex-shared (NOT inside stella's writable home!).
                    const fs::path stella_dst = upg_state / "harness/codex/stella";
                    const fs::path aurora_dst = upg_state / "harness/codex/aurora";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Codex, "codex-shared", "stella",
                        stella_dst.string(), all_ais);
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Codex, "codex-shared", "aurora",
                        aurora_dst.string(), all_ais);

                    {
                        const fs::path auth_p = stella_dst / ".codex/auth.json";
                        struct stat ast{};
                        CHECK(::lstat(auth_p.c_str(), &ast) == 0 && S_ISREG(ast.st_mode) && (ast.st_mode & 0777) == 0600);
                        std::ifstream in(auth_p);
                        std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        CHECK(got == R"({"tok":"v1-codex"})");
                        CHECK(!fs::exists(stella_dst / ".codex/config.toml"));
                        CHECK(!fs::exists(stella_dst / ".local/state/.v1-login-seeded"));
                        CHECK(fs::exists(upg_state / "migration/login-seeded/codex-shared"));
                        CHECK(!fs::exists(aurora_dst / ".codex/auth.json"));
                    }

                    // Once seeded, changing old shared file or deleting AI's auth.json and re-running never re-copies!
                    fs::remove(stella_dst / ".codex/auth.json", ec);
                    write_file(upg_state / "accounts/codex-shared/.codex/auth.json", R"({"tok":"stale-old"})");
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Codex, "codex-shared", "stella",
                        stella_dst.string(), all_ais);
                    CHECK(!fs::exists(stella_dst / ".codex/auth.json"));

                    // F1: Live v2 AI home <upg_state>/harness/codex/bob AND v1 ~/.nexus/server/harness/codex/bob
                    // are NEVER copied into alice's home when alice is assigned to an account named "bob"!
                    fs::create_directories(upg_state / "harness/codex/bob/.codex", ec);
                    write_file(upg_state / "harness/codex/bob/.codex/auth.json", R"({"tok":"bob-live-v2"})");
                    fs::create_directories(pat_home / ".nexus/server/harness/codex/bob/.codex", ec);
                    write_file(pat_home / ".nexus/server/harness/codex/bob/.codex/auth.json", R"({"tok":"bob-v1"})");
                    const fs::path alice_dst = upg_state / "harness/codex/alice";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Codex, "bob", "alice",
                        alice_dst.string(), all_ais);
                    CHECK(!fs::exists(alice_dst / ".codex/auth.json"));
                    CHECK(!fs::exists(upg_state / "migration/login-seeded/bob"));

                    // F1: check_state_dir_allowlist refuses read AND write access to <state_dir>/migration/... for every AI!
                    engine::PlatformWallEnforcer upg_enf(upg_state.string());
                    CHECK(!upg_enf.check_state_dir_allowlist(
                              "stella", (upg_state / "migration/login-seeded/codex-shared").string(), "mig", "", false, false).ok());
                    CHECK(!upg_enf.check_state_dir_allowlist(
                              "stella", (upg_state / "migration/login-seeded/codex-shared").string(), "mig", "", false, true).ok());

                    // A server that ended inside a copy: the marker names the AI, and its login file is empty or not
                    // there. The next start finishes that AI's copy and no other AI's.
                    for (const bool empty_file : {false, true}) {
                        const std::string acct = empty_file ? "cut-empty" : "cut-early";
                        fs::create_directories(upg_state / "accounts" / acct / ".codex", ec);
                        write_file(upg_state / "accounts" / acct / ".codex/auth.json", R"({"tok":"whole"})");
                        const std::string who = empty_file ? "emma" : "bob2";
                        const fs::path cut_dst = upg_state / "harness/codex" / who;
                        fs::create_directories(cut_dst / ".codex", ec);
                        ::chmod(cut_dst.c_str(), 0700);
                        ::chmod((cut_dst / ".codex").c_str(), 0700);
                        if (empty_file) write_file(cut_dst / ".codex/auth.json", "");
                        const fs::path mk = upg_state / "migration/login-seeded" / acct;
                        write_file(mk, "claimed\t" + who + "\tcodex\n");
                        engine::PlatformWallEnforcer::seed_harness_login_once(
                            upg_state.string(), pat_home.string(), drv::Harness::Codex, acct, "aurora",
                            aurora_dst.string(), all_ais);
                        CHECK(!fs::exists(aurora_dst / ".codex/auth.json"));
                        engine::PlatformWallEnforcer::seed_harness_login_once(
                            upg_state.string(), pat_home.string(), drv::Harness::Codex, acct, who, cut_dst.string(),
                            all_ais);
                        auto text = [](const fs::path& p) {
                            std::ifstream in(p);
                            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        };
                        CHECK(text(cut_dst / ".codex/auth.json") == R"({"tok":"whole"})");
                        CHECK(text(mk) == who + "\n");
                        CHECK(!fs::exists(cut_dst / ".codex/auth.json.nexus-copy"));
                    }

                    // Nit 2: Missing login writes NO marker, and once the legacy login file appears, seeds once!
                    const fs::path late_dst = upg_state / "harness/grok/bob";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Grok, "grok-late", "bob",
                        late_dst.string(), all_ais);
                    CHECK(!fs::exists(upg_state / "migration/login-seeded/grok-late"));
                    fs::create_directories(upg_state / "accounts/grok-late/.grok", ec);
                    write_file(upg_state / "accounts/grok-late/.grok/auth.json", R"({"oidc":"late-ok"})");
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Grok, "grok-late", "bob",
                        late_dst.string(), all_ais);
                    CHECK(fs::exists(late_dst / ".grok/auth.json"));
                    CHECK(fs::exists(upg_state / "migration/login-seeded/grok-late"));

                    // A v1's own login (~/.nexus/server/harness/antigravity/agy-shared) is not taken: v1 may still run on
                    // it. This state's own shared home is, without settings.json or brain/.
                    const fs::path emma_agy = upg_state / "harness/antigravity/emma";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Antigravity, "agy-shared", "emma",
                        emma_agy.string(), all_ais);
                    CHECK(!fs::exists(emma_agy / ".gemini/antigravity-cli/antigravity-oauth-token"));
                    CHECK(!fs::exists(upg_state / "migration/login-seeded/agy-shared"));
                    fs::create_directories(upg_state / "accounts", ec);
                    fs::copy(pat_home / ".nexus/server/harness/antigravity/agy-shared", upg_state / "accounts/agy-shared",
                             fs::copy_options::recursive, ec);
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Antigravity, "agy-shared", "emma",
                        emma_agy.string(), all_ais);
                    CHECK(fs::exists(emma_agy / ".gemini/antigravity-cli/antigravity-oauth-token"));
                    CHECK(!fs::exists(emma_agy / ".gemini/antigravity-cli/settings.json"));
                    CHECK(!fs::exists(emma_agy / ".gemini/antigravity-cli/brain"));

                    // Claude never copies anything into harness/claude/<seat>
                    const fs::path rowan_cl = upg_state / "harness/claude/rowan";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Claude, "claude-shared", "rowan",
                        rowan_cl.string(), all_ais);
                    CHECK(!fs::exists(rowan_cl));

                    // Symlinked auth.json and >1 MiB auth.json in old shared folder are refused/skipped!
                    fs::create_directories(upg_state / "accounts/grok-sym/.grok", ec);
                    fs::create_symlink(outside_canary, upg_state / "accounts/grok-sym/.grok/auth.json", ec);
                    const fs::path johnny_sym = upg_state / "harness/grok/johnny";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Grok, "grok-sym", "johnny",
                        johnny_sym.string(), all_ais);
                    CHECK(!fs::exists(johnny_sym / ".grok/auth.json"));

                    fs::create_directories(upg_state / "accounts/muse-big/.config/muse", ec);
                    write_file(upg_state / "accounts/muse-big/.config/muse/auth.json", std::string(1048577, 'x'));
                    const fs::path iris_big = upg_state / "harness/muse/iris";
                    engine::PlatformWallEnforcer::seed_harness_login_once(
                        upg_state.string(), pat_home.string(), drv::Harness::Muse, "muse-big", "iris",
                        iris_big.string(), all_ais);
                    CHECK(!fs::exists(iris_big / ".config/muse/auth.json"));                }
            }
        }
    }
#endif

    eng.close();
    fs::remove_all(root, ec);
}

}  // namespace

#if !defined(_WIN32)
// A program that listens on a port the system gives it, on the loopback, and connects to itself, as Antigravity's agy does.
// Then a listener on every address, which no other driver may bind (read on macOS; Landlock knows ports alone), port 22,
// refused whoever asks, and, for a driver that may not listen, a program of this machine's that does: `held`, a port
// with one.
int listen_probe_main(const char* held) {
    const auto call = [](bool bind_it, std::uint32_t address, std::uint16_t to) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(address);
        at.sin_port = htons(to);
        const auto* p = reinterpret_cast<struct sockaddr*>(&at);
        const int rc = fd < 0 ? -1 : bind_it ? ::bind(fd, p, sizeof at) : ::connect(fd, p, sizeof at);
        const int why = rc == 0 ? 0 : errno;
        if (fd >= 0) ::close(fd);
        return why;
    };
    const auto word = [](int why) { return why == EPERM || why == EACCES ? "refused" : why == 0 ? "ok" : std::strerror(why); };
    std::printf("HELD=%s\n", word(call(false, INADDR_LOOPBACK, static_cast<std::uint16_t>(std::atoi(held)))));
    std::printf("SSH=%s\n", word(call(false, INADDR_LOOPBACK, 22)));
    std::printf("EVERY=%s\n", word(call(true, INADDR_ANY, 0)));
    std::uint16_t port = 0;
    const int l = listen_loopback(port);
    const int why = errno;
    const int c = l >= 0 ? ::socket(AF_INET, SOCK_STREAM, 0) : -1;
    struct sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    bool through = c >= 0 && ::connect(c, reinterpret_cast<struct sockaddr*>(&a), sizeof a) == 0;
    const int s = through ? ::accept(l, nullptr, nullptr) : -1;
    char b = 0;
    through = s >= 0 && ::write(c, "x", 1) == 1 && ::read(s, &b, 1) == 1 && b == 'x';
    std::printf("LISTENS=%s THROUGH=%d\n", l >= 0 ? "ok" : word(why), through ? 1 : 0);
    return 0;
}
#endif

int main(int argc, char** argv) {
#if !defined(_WIN32)
    if (argc == 3 && std::strcmp(argv[1], "--listen-probe") == 0) return listen_probe_main(argv[2]);
    if (argc >= 2 && std::strcmp(argv[1], "--write-root-probe") == 0) {
        return write_root_probe_main(argc, argv);
    }
#endif
#if defined(__linux__)
    if (argc == 2 && std::strcmp(argv[1], "--proc-pin-probe") == 0) {
        return proc_pin_and_descendant_probe_main();
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "acp") == 0) return net_probe_driver_main();
    }
    char exe[4096];
    const ssize_t en = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (en > 0) {
        exe[en] = '\0';
        g_self_exe = exe;
    }
#elif defined(__APPLE__)
    uint32_t exe_sz = 4096;
    char exe[4096];
    if (_NSGetExecutablePath(exe, &exe_sz) == 0) {
        std::error_code ec;
        const fs::path cp = fs::canonical(fs::path(exe), ec);
        g_self_exe = ec ? std::string(exe) : cp.string();
    }
#else
    (void)argc;
    (void)argv;
#endif
    test_walled_job_and_driver_enforcement();
    std::printf("app_engine_wall_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
