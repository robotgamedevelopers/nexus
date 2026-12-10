// nexus embed, part B: probing the host, and spawning a harness CLI inside the wall (embed_wall.h).
//
// macOS: /usr/bin/sandbox-exec with the profile plan.cpp builds. Linux: in the forked child, before execve, an optional
// private user and network namespace, then Landlock (applied by app/wall's own code) and a seccomp program installed
// with a user-notification listener; the listener (and the namespace's listeners) come back to this process over a
// socket pair, and a gate thread here answers every connect the CLI makes.
#include "embed_wall.h"

#include "egress_proxy.h"
#include "plan.h"
#include "spawn_internal.h"

#include "internal.h"  // app/wall: detail::apply_kernel_wall_in_child
#include "wall.h"      // app/wall: probe_host_wall, EnvArgvGuard, LiteralSecretDetector

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#if defined(__linux__)
#include <arpa/inet.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#endif

namespace nexus::app::embed_wall {

namespace {

std::string real_path(const std::string& p) {
    char buf[PATH_MAX];
    if (::realpath(p.c_str(), buf) == nullptr) return {};
    return buf;
}

bool is_dir(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

[[maybe_unused]] bool exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0;
}

void set_cloexec(int fd) { (void)::fcntl(fd, F_SETFD, FD_CLOEXEC); }

bool make_pipe(int fds[2]) {
    if (::pipe(fds) != 0) return false;
    set_cloexec(fds[0]);
    set_cloexec(fds[1]);
    return true;
}

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

// Async-signal-safe error report from the child.
void child_fail(int err_fd, const char* what) {
    if (err_fd >= 0) {
        const std::size_t n = std::strlen(what);
        if (::write(err_fd, what, n) < 0) {}
        char e[48];
        int en = errno;
        std::size_t k = 0;
        const char* sep = " (errno ";
        while (sep[k] != '\0') {
            e[k] = sep[k];
            ++k;
        }
        char digits[12];
        int d = 0;
        if (en == 0) digits[d++] = '0';
        while (en > 0 && d < 11) {
            digits[d++] = static_cast<char>('0' + en % 10);
            en /= 10;
        }
        while (d > 0) e[k++] = digits[--d];
        e[k++] = ')';
        if (::write(err_fd, e, k) < 0) {}
    }
    ::_exit(126);
}

class NoGuard final : public WallGuard {
public:
    std::uint64_t refused_connects() const override { return 0; }
    std::uint64_t allowed_connects() const override { return 0; }
    std::vector<std::string> refusal_lines() const override { return {}; }
};

// The pieces of a spawn that do not depend on the OS: pipes, descriptor plan, argv and env as C arrays.
struct Prepared {
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::vector<char*> argv_c;
    std::vector<char*> env_c;
    std::string cwd;
    int in[2] = {-1, -1};
    int out[2] = {-1, -1};
    int err[2] = {-1, -1};
    int exec_err[2] = {-1, -1};
    std::vector<std::pair<int, int>> pass;  // parent fd -> child fd
    long open_max = 1024;
    bool inherit_stdio = false;
    bool die_with_parent = false;

    void finish_arrays() {
        argv_c.clear();
        env_c.clear();
        for (std::string& a : argv) argv_c.push_back(a.data());
        argv_c.push_back(nullptr);
        for (std::string& e : env) env_c.push_back(e.data());
        env_c.push_back(nullptr);
    }

    void close_all() {
        for (int* p : {in, out, err, exec_err}) {
            close_fd(p[0]);
            close_fd(p[1]);
        }
    }
};

// In the child: stdio, passed descriptors at their numbers, `keep` moved above them, everything else closed.
// Returns false (errno set) on failure. Async-signal-safe.
bool child_descriptors(const Prepared& p, int* keep, int keep_n) {
    if (!p.inherit_stdio && (::dup2(p.in[0], 0) < 0 || ::dup2(p.out[1], 1) < 0 || ::dup2(p.err[1], 2) < 0)) {
        return false;
    }
    // Move every source (pass fds and keep fds) above every target first, so no dup2 clobbers a source.
    int top = 3;
    for (const auto& pf : p.pass) top = std::max(top, pf.second + 1);
    int high = std::max(top, 64) + 1;
    int moved[64];
    const int npass = static_cast<int>(std::min<std::size_t>(p.pass.size(), 64));
    for (int i = 0; i < npass; ++i) {
        moved[i] = ::fcntl(p.pass[static_cast<std::size_t>(i)].first, F_DUPFD_CLOEXEC, high);
        if (moved[i] < 0) return false;
        high = moved[i] + 1;
    }
    for (int i = 0; i < keep_n; ++i) {
        if (keep[i] < 0) continue;
        const int m = ::fcntl(keep[i], F_DUPFD_CLOEXEC, high);
        if (m < 0) return false;
        keep[i] = m;
        high = m + 1;
    }
    for (int i = 0; i < npass; ++i) {
        if (::dup2(moved[i], p.pass[static_cast<std::size_t>(i)].second) < 0) return false;  // dup2 clears CLOEXEC
    }
    // Close everything but 0..2, the pass targets and the kept descriptors.
    for (int fd = 3; fd < p.open_max; ++fd) {
        bool kept = false;
        for (int i = 0; i < npass && !kept; ++i) kept = p.pass[static_cast<std::size_t>(i)].second == fd;
        for (int i = 0; i < keep_n && !kept; ++i) kept = keep[i] == fd;
        if (!kept) ::close(fd);
    }
    return true;
}

}  // namespace

Status check_request(const WallConfig& cfg, const std::vector<std::string>& argv, const std::vector<std::string>& env,
                     const std::string& cwd, plan::Paths& paths, std::string& resolved_cwd) {
    if (argv.empty()) return Status::refused("bad_argv", "the launch request has no argv");
    paths.binary = real_path(cfg.binary);
    paths.install_dir = real_path(cfg.install_dir);
    paths.session_dir = real_path(cfg.session_dir);
    if (paths.binary.empty()) return Status::refused("bad_binary", "harness binary " + cfg.binary + " not found");
    if (paths.install_dir.empty() || !is_dir(paths.install_dir)) {
        return Status::refused("bad_install", "install directory " + cfg.install_dir + " is not a directory");
    }
    if (paths.session_dir.empty() || !is_dir(paths.session_dir)) {
        return Status::refused("bad_session", "session directory " + cfg.session_dir + " is not a directory");
    }
    if (real_path(argv[0]) != paths.binary) {
        return Status::refused("argv0_not_binary", "argv[0] " + argv[0] + " is not the configured harness binary " +
                                                       cfg.binary);
    }
    for (const std::string* path : {&paths.binary, &paths.install_dir, &paths.session_dir}) {
        const std::string why = plan::bad_path(*path);
        if (!why.empty()) return Status::refused("bad_path", *path + " " + why);
    }
    if (!plan::under(paths.binary, paths.install_dir)) {
        return Status::refused("binary_outside_install", paths.binary + " is not inside " + paths.install_dir);
    }
    if (plan::under(paths.session_dir, paths.install_dir) || plan::under(paths.install_dir, paths.session_dir)) {
        return Status::refused("session_overlaps_install", "the session directory and the install must be apart");
    }
    struct stat st{};
    if (::stat(paths.session_dir.c_str(), &st) != 0 || (st.st_mode & 077) != 0 || st.st_uid != ::geteuid()) {
        return Status::refused("session_not_private",
                               "session directory " + paths.session_dir + " must be owned by this user with mode 0700");
    }
    resolved_cwd = cwd.empty() ? paths.session_dir : real_path(cwd);
    if (resolved_cwd.empty() || !plan::under(resolved_cwd, paths.session_dir)) {
        return Status::refused("cwd_outside_session", "the working directory must be inside the session directory");
    }
    // The secret floor: no token (or other secret the vault's detector knows) in argv or in any env value. Env names
    // are not scanned: app/wall's EnvArgvGuard also matches the whole NAME=value, so a variable named npm_config_cache
    // (which app/drivers sets) reads as an npm token there.
    wall::LiteralSecretDetector detector(cfg.secret_literals, true);
    std::string where;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        std::string reason;
        if (detector.contains_secret(argv[i], reason)) where += (where.empty() ? "" : ", ") + ("argv[" + std::to_string(i) + "]");
    }
    for (const std::string& e : env) {
        const std::size_t eq = e.find('=');
        std::string reason;
        if (eq != std::string::npos && detector.contains_secret(e.substr(eq + 1), reason)) {
            where += (where.empty() ? "" : ", ") + ("env:" + e.substr(0, eq));
        }
    }
    if (!where.empty()) return Status::refused("secret_in_launch", "refused to spawn: a secret is in " + where);
    for (const std::string& e : env) {
        if (e.find('=') == std::string::npos) return Status::refused("bad_env", "env entry without '='");
    }
    return Status::good();
}

namespace {

Status prepare(const WallConfig& cfg, const LaunchRequest& req, plan::Paths& paths, Prepared& p) {
    Status st = check_request(cfg, req.argv, req.env, req.cwd, paths, p.cwd);
    if (!st.ok) return st;
    for (const auto& pf : req.pass_fds) {
        if (pf.first < 0 || pf.second < 3 || pf.second >= 64) {
            return Status::refused("bad_pass_fd", "passed descriptors go to child numbers 3..63");
        }
    }
    if (req.pass_fds.size() > 32) return Status::refused("bad_pass_fd", "at most 32 passed descriptors");
    p.env = req.env;
    p.pass = req.pass_fds;
    p.inherit_stdio = req.inherit_stdio;
    p.die_with_parent = req.die_with_parent;
    const long om = ::sysconf(_SC_OPEN_MAX);
    p.open_max = (om > 0 && om < 65536) ? om : 65536;
    if ((!p.inherit_stdio && (!make_pipe(p.in) || !make_pipe(p.out) || !make_pipe(p.err))) || !make_pipe(p.exec_err)) {
        p.close_all();
        return Status::refused("spawn", std::string("pipe: ") + std::strerror(errno));
    }
    return Status::good();
}

// Waits for the exec-error pipe: EOF means execve succeeded; bytes are the child's reason.
std::string read_exec_error(int fd) {
    std::string msg;
    char buf[256];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        msg.append(buf, static_cast<std::size_t>(n));
    }
    return msg;
}

void reap(pid_t pid) {
    (void)::kill(pid, SIGKILL);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
}

void hand_over(Prepared& p, pid_t pid, WrappedSpawn& out) {
    close_fd(p.in[0]);
    close_fd(p.out[1]);
    close_fd(p.err[1]);
    out.pid = pid;
    out.stdin_fd = p.in[1];
    out.stdout_fd = p.out[0];
    out.stderr_fd = p.err[0];
    p.in[1] = p.out[0] = p.err[0] = -1;
}

}  // namespace

// ================================================================================================================
// Probe

Status wall_available(const WallHost& host) {
    switch (host.os) {
        case WallHost::Os::macos:
            if (!host.sandbox_exec) {
                return Status::refused("wall_unavailable",
                                       "macOS sandbox-exec is unavailable (" + host.note +
                                           "); the AI does not run unwalled. Run the game outside another sandbox.");
            }
            return Status::good();
        case WallHost::Os::linux_os: {
            std::string missing;
            if (host.landlock_abi < 4) {
                missing += "Landlock ABI 4 or later (TCP connect by port; Linux 6.7), found " +
                           std::to_string(host.landlock_abi) + "; ";
            }
            if (!host.seccomp_filter) missing += "seccomp filters; ";
            if (!host.seccomp_user_notif) missing += "seccomp user notification (Linux 5.0); ";
            if (!host.pidfd_getfd) {
                missing += "pidfd_getfd on our own child (Linux 5.6, and Yama ptrace_scope at most 1); ";
            }
            if (!missing.empty()) {
                missing.resize(missing.size() - 2);
                return Status::refused("wall_unavailable", "this kernel cannot build the wall: it lacks " + missing +
                                                               ". The AI does not run unwalled.");
            }
            return Status::good();
        }
        case WallHost::Os::other: break;
    }
    return Status::refused("wall_unavailable", "no OS wall on this platform");
}

#if defined(__linux__)
namespace {

long sys_pidfd_open(pid_t pid) { return ::syscall(434, pid, 0); }
long sys_pidfd_getfd(int pidfd, int fd) { return ::syscall(438, pidfd, fd, 0); }

bool probe_user_notif() {
    const pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) {
        struct sock_filter allow = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        struct sock_fprog prog{1, &allow};
        if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) ::_exit(1);
        const long fd = ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_NEW_LISTENER, &prog);
        ::_exit(fd >= 0 ? 0 : 1);
    }
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool probe_pidfd_getfd() {
    int hold[2];
    if (::pipe(hold) != 0) return false;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(hold[0]);
        ::close(hold[1]);
        return false;
    }
    if (pid == 0) {
        ::close(hold[1]);
        char c;
        while (::read(hold[0], &c, 1) < 0 && errno == EINTR) {
        }
        ::_exit(0);
    }
    ::close(hold[0]);
    bool ok = false;
    const long pfd = sys_pidfd_open(pid);
    if (pfd >= 0) {
        const long got = sys_pidfd_getfd(static_cast<int>(pfd), 0);
        ok = got >= 0;
        if (got >= 0) ::close(static_cast<int>(got));
        ::close(static_cast<int>(pfd));
    }
    ::close(hold[1]);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return ok;
}

bool write_file(const char* path, const char* text) {
    const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const std::size_t n = std::strlen(text);
    const bool ok = ::write(fd, text, n) == static_cast<ssize_t>(n);
    ::close(fd);
    return ok;
}

// In a child: a user namespace mapping only our own ids, and a network namespace with loopback up. Async-signal-safe.
bool enter_private_netns(const char* uid_map, const char* gid_map) {
    if (::unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0) return false;
    if (!write_file("/proc/self/setgroups", "deny")) return false;
    if (!write_file("/proc/self/uid_map", uid_map)) return false;
    if (!write_file("/proc/self/gid_map", gid_map)) return false;
    const int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    struct ifreq ifr{};
    std::memcpy(ifr.ifr_name, "lo", 3);
    bool ok = ::ioctl(s, SIOCGIFFLAGS, &ifr) == 0;
    if (ok) {
        ifr.ifr_flags = static_cast<short>(ifr.ifr_flags | IFF_UP);
        ok = ::ioctl(s, SIOCSIFFLAGS, &ifr) == 0;
    }
    ::close(s);
    return ok;
}

struct IdMaps {
    char uid[48];
    char gid[48];
};

IdMaps id_maps() {
    IdMaps m{};
    std::snprintf(m.uid, sizeof(m.uid), "%u %u 1\n", static_cast<unsigned>(::getuid()), static_cast<unsigned>(::getuid()));
    std::snprintf(m.gid, sizeof(m.gid), "%u %u 1\n", static_cast<unsigned>(::getgid()), static_cast<unsigned>(::getgid()));
    return m;
}

bool probe_netns() {
    const IdMaps m = id_maps();
    const pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) ::_exit(enter_private_netns(m.uid, m.gid) ? 0 : 1);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

}  // namespace
#endif

WallHost probe_wall() {
    WallHost h;
#if defined(__aarch64__) || defined(__arm64__)
    h.arm64 = true;
#endif
#if defined(__APPLE__)
    const wall::HostCapabilities hc = wall::probe_host_wall();
    h.os = WallHost::Os::macos;
    h.sandbox_exec = hc.sandbox_exec_available;
    h.note = hc.note;
#elif defined(__linux__)
    const wall::HostCapabilities hc = wall::probe_host_wall();
    h.os = WallHost::Os::linux_os;
    h.landlock_abi = hc.landlock_abi;
    h.seccomp_filter = hc.seccomp_available;
    h.seccomp_user_notif = h.seccomp_filter && probe_user_notif();
    h.pidfd_getfd = probe_pidfd_getfd();
    h.private_netns = probe_netns();
    h.note = hc.note + (h.seccomp_user_notif ? "; seccomp user notification" : "; no seccomp user notification") +
             (h.pidfd_getfd ? "; pidfd_getfd" : "; no pidfd_getfd") +
             (h.private_netns ? "; private network namespace" : "; no unprivileged network namespace");
#else
    h.os = WallHost::Os::other;
    h.note = "no OS wall on this platform";
#endif
    return h;
}

// ================================================================================================================
// macOS

#if defined(__APPLE__)
namespace {

Status spawn_darwin(const WallConfig& cfg, const plan::Paths& paths, Prepared& p, WrappedSpawn& out) {
    const std::vector<std::string> args_after(p.argv.begin() + 1, p.argv.end());
    plan::DarwinPlan d = plan::darwin_plan(paths, cfg.proxy_port, cfg.mcp_port, args_after, cfg.harness == Harness::agy);
    p.argv = d.argv;
    p.finish_arrays();
    int keep[1] = {p.exec_err[1]};
    const pid_t pid = ::fork();
    if (pid < 0) {
        p.close_all();
        return Status::refused("spawn", std::string("fork: ") + std::strerror(errno));
    }
    if (pid == 0) {
        (void)::setsid();
        if (!child_descriptors(p, keep, 1)) child_fail(keep[0], "descriptor setup failed");
        if (::chdir(p.cwd.c_str()) != 0) child_fail(keep[0], "chdir to the session directory failed");
        ::execve(p.argv_c[0], p.argv_c.data(), p.env_c.data());
        child_fail(keep[0], "execve /usr/bin/sandbox-exec failed");
    }
    close_fd(p.exec_err[1]);
    const std::string err = read_exec_error(p.exec_err[0]);
    close_fd(p.exec_err[0]);
    if (!err.empty()) {
        reap(pid);
        p.close_all();
        return Status::refused("spawn", "the walled child failed before exec: " + err);
    }
    hand_over(p, pid, out);
    out.wall_line = "EMBED-WALL os=macos wall=sandbox-exec(deny default, system.sb) exec=" + paths.binary +
                    " read=" + paths.install_dir + " write=" + paths.session_dir +
                    " net=localhost:" + std::to_string(cfg.proxy_port) +
                    (cfg.mcp_port ? ",localhost:" + std::to_string(cfg.mcp_port) : "") +
                    " egress=" + std::string(harness_name(cfg.harness));
    out.guard = std::make_unique<NoGuard>();
    p.close_all();
    return Status::good();
}

}  // namespace
#endif

// ================================================================================================================
// Linux

#if defined(__linux__)
namespace {

std::string elf_interpreter(const std::string& binary) {
    std::ifstream f(binary, std::ios::binary);
    if (!f) return {};
    unsigned char ident[64] = {};
    f.read(reinterpret_cast<char*>(ident), 64);
    if (f.gcount() < 64 || ident[0] != 0x7f || ident[1] != 'E' || ident[2] != 'L' || ident[3] != 'F') return {};
    if (ident[4] != 2 || ident[5] != 1) return {};  // ELF64 little-endian only
    auto u16 = [&](int o) { return static_cast<std::uint16_t>(ident[o] | (ident[o + 1] << 8)); };
    std::uint64_t phoff = 0;
    for (int i = 7; i >= 0; --i) phoff = (phoff << 8) | ident[32 + i];
    const std::uint16_t phentsize = u16(54);
    const std::uint16_t phnum = u16(56);
    for (std::uint16_t i = 0; i < phnum; ++i) {
        unsigned char ph[56] = {};
        f.seekg(static_cast<std::streamoff>(phoff + static_cast<std::uint64_t>(i) * phentsize));
        f.read(reinterpret_cast<char*>(ph), 56);
        if (f.gcount() < 56) return {};
        const std::uint32_t type = static_cast<std::uint32_t>(ph[0] | (ph[1] << 8) | (ph[2] << 16) | (ph[3] << 24));
        if (type != 3) continue;  // PT_INTERP
        std::uint64_t off = 0, sz = 0;
        for (int b = 7; b >= 0; --b) off = (off << 8) | ph[8 + b];
        for (int b = 7; b >= 0; --b) sz = (sz << 8) | ph[32 + b];
        if (sz == 0 || sz > PATH_MAX) return {};
        std::string interp(static_cast<std::size_t>(sz), '\0');
        f.seekg(static_cast<std::streamoff>(off));
        f.read(interp.data(), static_cast<std::streamsize>(sz));
        while (!interp.empty() && interp.back() == '\0') interp.pop_back();
        return interp;
    }
    return {};
}

bool send_fds(int sock, const int* fds, int n) {
    char byte = static_cast<char>(n);
    struct iovec iov{&byte, 1};
    alignas(struct cmsghdr) char ctrl[CMSG_SPACE(sizeof(int) * 4)];
    std::memset(ctrl, 0, sizeof(ctrl));
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = CMSG_SPACE(sizeof(int) * static_cast<std::size_t>(n));
    struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int) * static_cast<std::size_t>(n));
    std::memcpy(CMSG_DATA(c), fds, sizeof(int) * static_cast<std::size_t>(n));
    return ::sendmsg(sock, &msg, 0) == 1;
}

int recv_fds(int sock, int* fds, int cap) {
    char byte = 0;
    struct iovec iov{&byte, 1};
    alignas(struct cmsghdr) char ctrl[CMSG_SPACE(sizeof(int) * 4)];
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof(ctrl);
    ssize_t r;
    do {
        r = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
    } while (r < 0 && errno == EINTR);
    if (r != 1) return -1;
    int n = 0;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
        const int k = static_cast<int>((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < k && n < cap; ++i) std::memcpy(&fds[n++], CMSG_DATA(c) + sizeof(int) * static_cast<std::size_t>(i), sizeof(int));
    }
    return n == static_cast<int>(byte) ? n : -1;
}

int netns_listener(std::uint16_t port) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(s, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) != 0 || ::listen(s, 64) != 0) {
        ::close(s);
        return -1;
    }
    return s;
}

int tgid_of(int tid) {
    std::ifstream f("/proc/" + std::to_string(tid) + "/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("Tgid:", 0) == 0) return std::atoi(line.c_str() + 5);
    }
    return -1;
}

// The connect gate and, with a private network namespace, the relays from the namespace's listeners to ours.
class LinuxGuard final : public WallGuard {
public:
    LinuxGuard(int notify_fd, std::uint32_t connect_nr, std::vector<std::uint16_t> ports,
               std::vector<std::pair<int, std::uint16_t>> relays)
        : notify_(notify_fd), connect_nr_(connect_nr), ports_(std::move(ports)), relays_(std::move(relays)) {
        if (::pipe(wake_) == 0) {
            set_cloexec(wake_[0]);
            set_cloexec(wake_[1]);
        }
        gate_ = std::thread([this] { gate_loop(); });
        if (!relays_.empty()) relay_ = std::thread([this] { relay_loop(); });
    }

    ~LinuxGuard() override {
        stopping_ = true;
        const char c = 's';
        if (wake_[1] >= 0 && ::write(wake_[1], &c, 1) < 0) {}
        if (wake_[1] >= 0 && ::write(wake_[1], &c, 1) < 0) {}
        if (gate_.joinable()) gate_.join();
        if (relay_.joinable()) relay_.join();
        {
            std::unique_lock<std::mutex> lk(mu_);
            for (int fd : open_) (void)::shutdown(fd, SHUT_RDWR);
            idle_.wait(lk, [this] { return active_ == 0; });
        }
        for (auto& r : relays_) ::close(r.first);
        if (notify_ >= 0) ::close(notify_);
        for (int w : wake_) {
            if (w >= 0) ::close(w);
        }
    }

    std::uint64_t refused_connects() const override { return refused_.load(); }
    std::uint64_t allowed_connects() const override { return allowed_.load(); }
    std::vector<std::string> refusal_lines() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return lines_;
    }

private:
    void respond(std::uint64_t id, std::int64_t val, std::int32_t error) {
        struct seccomp_notif_resp resp{};
        resp.id = id;
        resp.val = val;
        resp.error = error;
        resp.flags = 0;
        (void)::ioctl(notify_, SECCOMP_IOCTL_NOTIF_SEND, &resp);
    }

    bool still_valid(std::uint64_t id) { return ::ioctl(notify_, SECCOMP_IOCTL_NOTIF_ID_VALID, &id) == 0; }

    void refuse(std::uint64_t id, const std::string& why) {
        ++refused_;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (lines_.size() < 256) lines_.push_back("REFUSED " + why);
        }
        respond(id, 0, -EACCES);
    }

    void handle(const struct seccomp_notif& req) {
        if (req.data.nr != static_cast<int>(connect_nr_)) {
            refuse(req.id, "system call " + std::to_string(req.data.nr) + " reached the gate");
            return;
        }
        const int fd = static_cast<int>(req.data.args[0]);
        const std::uint64_t addr = req.data.args[1];
        const std::size_t len = static_cast<std::size_t>(req.data.args[2] & 0xffffffffu);
        std::uint8_t buf[128] = {};
        if (len < 2 || len > sizeof(buf)) {
            refuse(req.id, "connect with an address of " + std::to_string(len) + " bytes");
            return;
        }
        struct iovec local{buf, len};
        struct iovec remote{reinterpret_cast<void*>(static_cast<std::uintptr_t>(addr)), len};
        const ssize_t got = ::process_vm_readv(static_cast<pid_t>(req.pid), &local, 1, &remote, 1, 0);
        if (got != static_cast<ssize_t>(len)) {
            if (still_valid(req.id)) refuse(req.id, "connect address could not be read");
            return;
        }
        if (!still_valid(req.id)) return;  // the caller is gone; the bytes may be another's
        const plan::GateDecision d = plan::gate_decide(buf, len, ports_);
        if (!d.allow) {
            refuse(req.id, d.reason);
            return;
        }
        // Allowed: connect the caller's own socket ourselves, with our checked copy of the address.
        const int tgid = tgid_of(static_cast<int>(req.pid));
        const long pidfd = tgid > 0 ? sys_pidfd_open(tgid) : -1;
        const long sock = pidfd >= 0 ? sys_pidfd_getfd(static_cast<int>(pidfd), fd) : -1;
        if (pidfd >= 0) ::close(static_cast<int>(pidfd));
        if (sock < 0) {
            const int e = errno;
            if (still_valid(req.id)) {
                ++refused_;
                respond(req.id, 0, -(e == EBADF ? EBADF : EACCES));
            }
            return;
        }
        if (!still_valid(req.id)) {
            ::close(static_cast<int>(sock));
            return;
        }
        int rc = ::connect(static_cast<int>(sock), reinterpret_cast<const struct sockaddr*>(buf),
                           static_cast<socklen_t>(len));
        const int e = rc == 0 ? 0 : errno;
        ::close(static_cast<int>(sock));
        ++allowed_;
        respond(req.id, 0, rc == 0 ? 0 : -e);
    }

    void gate_loop() {
        struct seccomp_notif_sizes sizes{};
        if (::syscall(SYS_seccomp, SECCOMP_GET_NOTIF_SIZES, 0, &sizes) != 0) return;
        std::vector<std::uint8_t> reqbuf(std::max<std::size_t>(sizes.seccomp_notif, sizeof(struct seccomp_notif)));
        while (!stopping_) {
            struct pollfd p[2] = {{notify_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
            const int r = ::poll(p, 2, -1);
            if (r < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (p[1].revents != 0 || stopping_) return;
            if ((p[0].revents & POLLIN) == 0) {
                if (p[0].revents & (POLLHUP | POLLERR | POLLNVAL)) return;  // every walled process has gone
                continue;
            }
            std::fill(reqbuf.begin(), reqbuf.end(), 0);
            auto* req = reinterpret_cast<struct seccomp_notif*>(reqbuf.data());
            if (::ioctl(notify_, SECCOMP_IOCTL_NOTIF_RECV, req) != 0) {
                if (errno == EINTR || errno == ENOENT) continue;
                return;
            }
            handle(*req);
        }
    }

    void relay_loop() {
        while (!stopping_) {
            std::vector<struct pollfd> p;
            p.push_back({wake_[0], POLLIN, 0});
            for (auto& r : relays_) p.push_back({r.first, POLLIN, 0});
            const int n = ::poll(p.data(), static_cast<nfds_t>(p.size()), -1);
            if (n < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (p[0].revents != 0 || stopping_) return;
            for (std::size_t i = 1; i < p.size(); ++i) {
                if ((p[i].revents & POLLIN) == 0) continue;
                const int c = ::accept4(p[i].fd, nullptr, nullptr, SOCK_CLOEXEC);
                if (c < 0) continue;
                const std::uint16_t port = relays_[i - 1].second;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    ++active_;
                    open_.push_back(c);
                }
                std::thread([this, c, port] {
                    std::string err;
                    const int up = connect_address(egress::Address::v4(127, 0, 0, 1), port, 5000, err);
                    if (up >= 0) {
                        {
                            std::lock_guard<std::mutex> lk(mu_);
                            open_.push_back(up);
                        }
                        relay_both_ways(c, up);
                        forget(up);
                        ::close(up);
                    }
                    forget(c);
                    ::close(c);
                    std::lock_guard<std::mutex> lk(mu_);
                    --active_;
                    idle_.notify_all();
                }).detach();
            }
        }
    }

    void forget(int fd) {
        std::lock_guard<std::mutex> lk(mu_);
        open_.erase(std::remove(open_.begin(), open_.end(), fd), open_.end());
    }

    int notify_ = -1;
    std::uint32_t connect_nr_ = 0;
    std::vector<std::uint16_t> ports_;
    std::vector<std::pair<int, std::uint16_t>> relays_;  // a listener in the namespace -> our 127.0.0.1 port
    int wake_[2] = {-1, -1};
    std::thread gate_;
    std::thread relay_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> refused_{0};
    std::atomic<std::uint64_t> allowed_{0};
    mutable std::mutex mu_;
    std::condition_variable idle_;
    std::vector<int> open_;
    int active_ = 0;
    std::vector<std::string> lines_;
};

Status spawn_linux(const WallConfig& cfg, const WallHost& host, const plan::Paths& paths, Prepared& p,
                   WrappedSpawn& out) {
    const bool use_netns = cfg.netns != WallConfig::Netns::off && host.private_netns;
    if (cfg.netns == WallConfig::Netns::require && !host.private_netns) {
        p.close_all();
        return Status::refused("netns_unavailable",
                               "a private network namespace was required, but unprivileged user namespaces are refused "
                               "here (Ubuntu: kernel.apparmor_restrict_unprivileged_userns=1, or no user namespaces)");
    }
    plan::LinuxRuntime cand = plan::default_linux_runtime_candidates();
    plan::LinuxRuntime rt;
    for (const std::string& d : cand.read_dirs) {
        if (is_dir(d)) rt.read_dirs.push_back(d);
    }
    for (const std::string& f : cand.read_files) {
        if (exists(f)) rt.read_files.push_back(f);
    }
    for (const std::string& f : cand.rw_files) {
        if (exists(f)) rt.rw_files.push_back(f);
    }
    rt.proc_self = cand.proc_self;
    const std::string interp = elf_interpreter(paths.binary);
    if (!interp.empty()) {
        rt.interp = real_path(interp);
        if (rt.interp.empty()) {
            p.close_all();
            return Status::refused("bad_binary", "the binary's ELF interpreter " + interp + " is missing");
        }
    }
    plan::LinuxPlan lp;
    Status st = plan::linux_plan(paths, cfg.proxy_port, cfg.mcp_port, host, rt, lp);
    if (!st.ok) {
        p.close_all();
        return st;
    }
    p.finish_arrays();
    plan::patch_exec_pointer(lp, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p.argv_c[0])));

    wall::WallPlan wp;
    wp.unwalled = false;
    wp.os = wall::TargetOS::linux_os;
    wp.linux_plan.abi = lp.abi;
    wp.linux_plan.handled_fs = lp.handled_fs;
    wp.linux_plan.handled_net = lp.handled_net;
    wp.linux_plan.scoped = lp.scoped;
    wp.linux_plan.connect_ports = lp.connect_ports;
    for (const plan::Rule& r : lp.rules) wp.linux_plan.rules.push_back({r.path, r.access, r.must});
    std::vector<struct sock_filter> filter;
    for (const plan::Insn& i : lp.seccomp) filter.push_back({i.code, i.jt, i.jf, i.k});
    struct sock_fprog prog{static_cast<unsigned short>(filter.size()), filter.data()};
    const IdMaps maps = id_maps();
    std::vector<std::uint16_t> ns_ports = lp.connect_ports;

    int ctrl[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ctrl) != 0) {
        p.close_all();
        return Status::refused("spawn", std::string("socketpair: ") + std::strerror(errno));
    }
    int keep[2] = {p.exec_err[1], ctrl[1]};
    const pid_t parent = ::getpid();
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(ctrl[0]);
        ::close(ctrl[1]);
        p.close_all();
        return Status::refused("spawn", std::string("fork: ") + std::strerror(errno));
    }
    if (pid == 0) {
        (void)::setsid();
        if (p.die_with_parent) {
            (void)::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
            if (::getppid() != parent) ::_exit(126);
        }
        if (!child_descriptors(p, keep, 2)) child_fail(keep[0], "descriptor setup failed");
        const int ef = keep[0];
        const int cs = keep[1];
        if (::chdir(p.cwd.c_str()) != 0) child_fail(ef, "chdir to the session directory failed");
        int send[4] = {-1, -1, -1, -1};
        int nsend = 1;
        if (use_netns) {
            if (!enter_private_netns(maps.uid, maps.gid)) child_fail(ef, "private network namespace setup failed");
            for (std::uint16_t port : ns_ports) {
                const int l = netns_listener(port);
                if (l < 0) child_fail(ef, "listener in the private network namespace failed");
                send[nsend++] = l;
            }
        }
        if (!wall::detail::apply_kernel_wall_in_child(wp, ef)) child_fail(ef, "Landlock failed");
        const long nfd = ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_NEW_LISTENER, &prog);
        if (nfd < 0) child_fail(ef, "seccomp filter with a listener failed");
        send[0] = static_cast<int>(nfd);
        if (!send_fds(cs, send, nsend)) child_fail(ef, "handing the gate's descriptors back failed");
        for (int i = 0; i < nsend; ++i) ::close(send[i]);
        ::close(cs);
        ::execve(p.argv_c[0], p.argv_c.data(), p.env_c.data());
        child_fail(ef, "execve of the harness failed");
    }
    ::close(ctrl[1]);
    close_fd(p.exec_err[1]);
    int got[4] = {-1, -1, -1, -1};
    const int n = recv_fds(ctrl[0], got, 4);
    ::close(ctrl[0]);
    const int expect = 1 + (use_netns ? static_cast<int>(ns_ports.size()) : 0);
    if (n != expect) {
        for (int i = 0; i < 4; ++i) {
            if (got[i] >= 0) ::close(got[i]);
        }
        const std::string err = read_exec_error(p.exec_err[0]);
        reap(pid);
        p.close_all();
        return Status::refused("spawn", "the walled child failed before exec: " +
                                            (err.empty() ? std::string("no reason given") : err));
    }
    std::vector<std::pair<int, std::uint16_t>> relays;
    for (std::size_t i = 0; use_netns && i < ns_ports.size(); ++i) relays.push_back({got[i + 1], ns_ports[i]});
    auto guard = std::make_unique<LinuxGuard>(got[0], lp.connect_nr, lp.connect_ports, std::move(relays));
    const std::string err = read_exec_error(p.exec_err[0]);
    close_fd(p.exec_err[0]);
    if (!err.empty()) {
        reap(pid);
        guard.reset();
        p.close_all();
        return Status::refused("spawn", "the walled child failed before exec: " + err);
    }
    hand_over(p, pid, out);
    std::string ports;
    for (std::uint16_t port : lp.connect_ports) ports += (ports.empty() ? "" : ",") + std::to_string(port);
    out.wall_line = "EMBED-WALL os=linux fs=landlock(abi " + std::to_string(lp.abi) + ") read=" + paths.install_dir +
                    " write=" + paths.session_dir + " exec=seccomp(one execve) net=landlock(ports " + ports +
                    ")+gate(127.0.0.1 only)" + (use_netns ? "+netns(private)" : "+netns(unavailable here)") +
                    " egress=" + std::string(harness_name(cfg.harness));
    out.guard = std::move(guard);
    p.close_all();
    return Status::good();
}

}  // namespace
#endif

// ================================================================================================================

Status spawn_walled(const WallConfig& cfg, const WallHost& host, const LaunchRequest& req, WrappedSpawn& out) {
    out = WrappedSpawn{};
    Status st = wall_available(host);
    if (!st.ok) return st;
    plan::Paths paths;
    Prepared p;
    p.argv = req.argv;
    st = prepare(cfg, req, paths, p);
    if (!st.ok) return st;
    p.argv[0] = paths.binary;
#if defined(__APPLE__)
    if (host.os != WallHost::Os::macos) {
        p.close_all();
        return Status::refused("wall_unavailable", "host description is not this OS");
    }
    return spawn_darwin(cfg, paths, p, out);
#elif defined(__linux__)
    if (host.os != WallHost::Os::linux_os) {
        p.close_all();
        return Status::refused("wall_unavailable", "host description is not this OS");
    }
    return spawn_linux(cfg, host, paths, p, out);
#else
    p.close_all();
    return Status::refused("wall_unavailable", "no OS wall on this platform");
#endif
}

LaunchHook make_launch_hook(WallConfig cfg, WallHost host) {
    return [cfg = std::move(cfg), host = std::move(host)](const LaunchRequest& req, WrappedSpawn& out) {
        return spawn_walled(cfg, host, req, out);
    };
}

}  // namespace nexus::app::embed_wall
