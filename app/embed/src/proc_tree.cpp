#include "proc_tree.h"

#include "protocol.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#endif

namespace nexus::embed {

namespace proto = app::drivers::proto;
using app::drivers::ProcessExit;

namespace {

struct ProcInfo {
    pid_t pid = 0;
    pid_t ppid = 0;
    pid_t pgid = 0;
    bool zombie = false;
    std::uint64_t start = 0;
};

#if defined(__linux__)

// The process's effective uid, from /proc/<pid>/status (world readable), not from the owner of a /proc entry: the
// entries of a process that is not dumpable, such as the reaper, are root's (on Linux 7.0 the files in /proc/<pid>, not
// the directory itself), so an owner check would hang on how a kernel treats that directory.
bool euid_of(const std::string& dir, uid_t& out) {
    std::ifstream f(dir + "/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.compare(0, 4, "Uid:") != 0) continue;
        std::istringstream in(line.substr(4));
        unsigned long real = 0, eff = 0;
        if (!(in >> real >> eff)) return false;
        out = static_cast<uid_t>(eff);
        return true;
    }
    return false;
}

std::vector<ProcInfo> list_procs() {
    std::vector<ProcInfo> out;
    DIR* d = ::opendir("/proc");
    if (!d) return out;
    const uid_t me = ::geteuid();
    while (dirent* e = ::readdir(d)) {
        char* end = nullptr;
        const long pid = std::strtol(e->d_name, &end, 10);
        if (pid <= 1 || *end != '\0') continue;
        const std::string dir = std::string("/proc/") + e->d_name;
        uid_t uid = 0;
        if (!euid_of(dir, uid) || uid != me) continue;
        std::ifstream f(dir + "/stat");
        std::string line;
        if (!std::getline(f, line)) continue;
        const std::size_t rp = line.rfind(')');
        if (rp == std::string::npos) continue;
        std::istringstream rest(line.substr(rp + 2));
        std::string state;
        ProcInfo p;
        p.pid = static_cast<pid_t>(pid);
        rest >> state >> p.ppid >> p.pgid;
        std::string skip;
        for (int i = 0; i < 16; ++i) rest >> skip; // session .. nice, num_threads, itrealvalue: up to starttime
        rest >> p.start;
        p.zombie = state == "Z" || state == "X";
        out.push_back(p);
    }
    ::closedir(d);
    return out;
}

bool env_has_mark(pid_t pid, const std::string& mark) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    if (!f) return false;
    std::string env((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const std::string with_nul = mark + '\0';
    return env.rfind(with_nul, 0) == 0 || env.find('\0' + with_nul) != std::string::npos;
}

// The process's start time (clock ticks since boot), or 0 when it is gone.
std::uint64_t start_of(pid_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(f, line)) return 0;
    const std::size_t rp = line.rfind(')');
    if (rp == std::string::npos) return 0;
    std::istringstream rest(line.substr(rp + 2));
    std::string field;
    for (int i = 0; i < 19; ++i) rest >> field; // state .. itrealvalue
    std::uint64_t start = 0;
    rest >> start;
    return start;
}

#elif defined(__APPLE__)

std::vector<ProcInfo> list_procs() {
    std::vector<ProcInfo> out;
    std::vector<pid_t> pids(4096);
    int n = 0;
    for (;;) {
        n = ::proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
        if (n <= 0) return out;
        if (static_cast<std::size_t>(n) < pids.size()) break;
        pids.resize(pids.size() * 2);
    }
    const uid_t me = ::getuid();
    for (int i = 0; i < n; ++i) {
        if (pids[static_cast<std::size_t>(i)] <= 1) continue;
        proc_bsdinfo bi{};
        if (::proc_pidinfo(pids[static_cast<std::size_t>(i)], PROC_PIDTBSDINFO, 0, &bi, sizeof bi) !=
            static_cast<int>(sizeof bi)) {
            continue;
        }
        if (bi.pbi_uid != me) continue;
        ProcInfo p;
        p.pid = pids[static_cast<std::size_t>(i)];
        p.ppid = static_cast<pid_t>(bi.pbi_ppid);
        p.pgid = static_cast<pid_t>(bi.pbi_pgid);
        p.zombie = bi.pbi_status == SZOMB;
        p.start = static_cast<std::uint64_t>(bi.pbi_start_tvsec) * 1000000u + bi.pbi_start_tvusec;
        out.push_back(p);
    }
    return out;
}

// The process's start time (microseconds since the epoch), or 0 when it is gone.
std::uint64_t start_of(pid_t pid) {
    proc_bsdinfo bi{};
    if (::proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof bi) != static_cast<int>(sizeof bi)) return 0;
    return static_cast<std::uint64_t>(bi.pbi_start_tvsec) * 1000000u + bi.pbi_start_tvusec;
}

bool env_has_mark(pid_t pid, const std::string& mark) {
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
    std::size_t size = 0;
    int argmax = 0;
    std::size_t len = sizeof argmax;
    int mib_max[2] = {CTL_KERN, KERN_ARGMAX};
    if (::sysctl(mib_max, 2, &argmax, &len, nullptr, 0) != 0 || argmax <= 0) return false;
    std::string buf(static_cast<std::size_t>(argmax), '\0');
    size = buf.size();
    if (::sysctl(mib, 3, buf.data(), &size, nullptr, 0) != 0) return false;
    buf.resize(size);
    return buf.find('\0' + mark + '\0') != std::string::npos;
}

#endif

std::string mark_of(const std::string& tag) { return std::string(kSessionMarkVar) + "=" + tag; }

class TreeHandle final : public ProcessHandle {
public:
    TreeHandle(TreeProcessHost* host, pid_t root, int in_fd, int out_fd)
        : host_(host), root_(root), in_fd_(in_fd), out_fd_(out_fd), reader_(proto::kMaxLineBytes) {}

    ~TreeHandle() override {
        if (in_fd_ >= 0) ::close(in_fd_);
        if (out_fd_ >= 0) ::close(out_fd_);
        (void)host_->kill_all();
        reap(true);
    }

    Status write_line(std::string_view line) override {
        if (in_fd_ < 0) return Status::failed("CLI stdin closed");
        if (line.size() > proto::kMaxLineBytes) return Status::refused("line exceeds kMaxLineBytes");
        std::string framed(line);
        framed.push_back('\n');
        std::size_t off = 0;
        while (off < framed.size()) {
            const ssize_t n = ::write(in_fd_, framed.data() + off, framed.size() - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    pollfd pfd{in_fd_, POLLOUT, 0};
                    (void)::poll(&pfd, 1, 100);
                    continue;
                }
                return Status::failed("write to CLI stdin failed: errno " + std::to_string(errno));
            }
            off += static_cast<std::size_t>(n);
        }
        return Status::ok();
    }

    Status close_stdin() override {
        if (in_fd_ >= 0) ::close(in_fd_);
        in_fd_ = -1;
        return Status::ok();
    }

    Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) override {
        lines_out.clear();
        eof_out = false;
        if (out_fd_ < 0) {
            eof_out = true;
            return Status::ok();
        }
        pollfd pfd{out_fd_, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr < 0) return errno == EINTR ? Status::ok() : Status::failed("poll CLI stdout: errno " + std::to_string(errno));
        if (pr == 0) return Status::ok();
        char buf[16384];
        for (;;) {
            const ssize_t n = ::read(out_fd_, buf, sizeof buf);
            if (n > 0) {
                std::vector<std::string> chunk;
                (void)reader_.feed(std::string_view(buf, static_cast<std::size_t>(n)), chunk);
                for (auto& l : chunk) lines_out.push_back(std::move(l));
                continue;
            }
            if (n == 0) {
                ::close(out_fd_);
                out_fd_ = -1;
                eof_out = true;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            return Status::failed("read CLI stdout: errno " + std::to_string(errno));
        }
        return Status::ok();
    }

    ProcessExit poll_exit() override {
        reap(false);
        return exit_;
    }

    Status terminate(bool force) override {
        if (force) {
            (void)host_->kill_all();
            reap(true);
            return Status::ok();
        }
        if (!exit_.exited) {
#if defined(__linux__)
            (void)::kill(root_, SIGTERM); // the reaper ends the whole tree
#else
            (void)::kill(-root_, SIGTERM);
#endif
        }
        return Status::ok();
    }

    std::int64_t pid() const override { return root_; }

private:
    void reap(bool block) {
        if (exit_.exited || root_ <= 0) return;
        int st = 0;
        const pid_t r = ::waitpid(root_, &st, block ? 0 : WNOHANG);
        if (r != root_) {
            if (r < 0 && errno == ECHILD) exit_.exited = true;
            return;
        }
        exit_.exited = true;
        if (WIFEXITED(st)) {
            const int code = WEXITSTATUS(st);
#if defined(__linux__)
            if (code > 128) {
                exit_.signal = code - 128; // the reaper reports a CLI killed by a signal as 128 + signal
                return;
            }
#endif
            exit_.status = code;
        } else if (WIFSIGNALED(st)) {
            exit_.signal = WTERMSIG(st);
        }
    }

    TreeProcessHost* host_;
    pid_t root_;
    int in_fd_;
    int out_fd_;
    proto::LineReader reader_;
    ProcessExit exit_;
};

#if defined(__linux__)

// ---- the reaper: runs in a fork of a threaded host, so only async-signal-safe calls from here on ----

volatile sig_atomic_t g_reaper_term = 0;

void reaper_on_term(int) { g_reaper_term = 1; }

struct linux_dirent64_raw {
    std::uint64_t d_ino;
    std::int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[1];
};

// Kills every process whose parent is this reaper (as subreaper, that is every orphan of the tree too). Returns how
// many it signalled. No allocation, no stdio: open, getdents64, read, kill.
int reaper_kill_children(pid_t self) {
    int signalled = 0;
    const int dfd = ::open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return 0;
    alignas(8) char dents[8192];
    for (;;) {
        const long n = ::syscall(SYS_getdents64, dfd, dents, sizeof dents);
        if (n <= 0) break;
        for (long off = 0; off < n;) {
            const auto* de = reinterpret_cast<const linux_dirent64_raw*>(dents + off);
            off += de->d_reclen;
            const char* name = de->d_name;
            long pid = 0;
            bool numeric = name[0] != '\0';
            for (const char* c = name; *c; ++c) {
                if (*c < '0' || *c > '9') {
                    numeric = false;
                    break;
                }
                pid = pid * 10 + (*c - '0');
            }
            if (!numeric || pid <= 1) continue;
            char path[64] = "/proc/";
            std::size_t p = 6;
            for (const char* c = name; *c && p < 50; ++c) path[p++] = *c;
            const char tail[] = "/stat";
            for (std::size_t i = 0; tail[i]; ++i) path[p++] = tail[i];
            path[p] = '\0';
            const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            char buf[512];
            const ssize_t r = ::read(fd, buf, sizeof buf - 1);
            ::close(fd);
            if (r <= 0) continue;
            buf[r] = '\0';
            const char* rp = nullptr;
            for (ssize_t i = r - 1; i >= 0; --i) {
                if (buf[i] == ')') {
                    rp = buf + i;
                    break;
                }
            }
            if (!rp || rp[1] != ' ' || rp[2] == '\0' || rp[3] != ' ') continue;
            if (rp[2] == 'Z' || rp[2] == 'X') continue; // dead, reaped below
            long ppid = 0;
            for (const char* c = rp + 4; *c >= '0' && *c <= '9'; ++c) ppid = ppid * 10 + (*c - '0');
            if (ppid == self) {
                (void)::kill(static_cast<pid_t>(pid), SIGKILL);
                ++signalled;
            }
        }
    }
    ::close(dfd);
    return signalled;
}

// Kills and reaps until the reaper has no child left, at most `passes` passes.
void reaper_end_tree(pid_t self) {
    for (int pass = 0; pass < 1000; ++pass) {
        const int n = reaper_kill_children(self);
        int st = 0;
        pid_t r;
        bool any_left = false;
        while ((r = ::waitpid(-1, &st, WNOHANG)) > 0) {
        }
        if (r == 0) any_left = true;
        if (r < 0 && errno == ECHILD && n == 0) return;
        if (!any_left && n == 0) return;
        const timespec ts{0, 5 * 1000 * 1000};
        ::nanosleep(&ts, nullptr);
    }
}

#if defined(__x86_64__)
#define NXE_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define NXE_AUDIT_ARCH AUDIT_ARCH_AARCH64
#endif

// In the CLI's fork, before execve: a seccomp filter (inherited by every descendant, never removable) so that nothing
// in the walled tree can signal, trace or starve the reaper, which is what stops the tree escaping to init. Refused
// (EPERM): kill to the reaper, its process group (-reaper: the reaper is alone in it) or every process (-1); tkill,
// tgkill, rt_sigqueueinfo and rt_tgsigqueueinfo to the reaper; process_vm_readv and process_vm_writev of the reaper
// (its memory: the reaper is also not dumpable, which covers /proc/<reaper>/mem, a path seccomp cannot see);
// prlimit64 on the reaper (an RLIMIT_NOFILE of 0 would
// leave it unable to open /proc, so it would find no child to kill and exit, freeing the tree to init); setpgid into
// the reaper's group (from there kill(0, ...) would reach it); ptrace of anything. pidfd_open and pidfd_send_signal
// answer ENOSYS (a /proc/<pid> directory is a pidfd too, so they cannot be filtered by target); callers fall back to
// kill. Returns false if the filter could not be installed: the CLI then never runs.
bool install_reaper_guard(pid_t reaper) {
#if defined(NXE_AUDIT_ARCH)
    const __u32 r = static_cast<__u32>(reaper);
    const __u32 neg_r = static_cast<__u32>(-reaper);
    constexpr __u32 kEperm = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);
    constexpr __u32 kEnosys = SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA);
    constexpr __u32 kPidfdSendSignal = 424; // the same number on every architecture since 5.1
    constexpr __u32 kPidfdOpen = 434;
    // Low words (little endian): pid_t is an int, and the kernel reads only these 32 bits of a pid argument.
    const __u32 arg0 = static_cast<__u32>(offsetof(struct seccomp_data, args[0]));
    const __u32 arg1 = static_cast<__u32>(offsetof(struct seccomp_data, args[1]));
    sock_filter prog[] = {
        /*  0 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<__u32>(offsetof(struct seccomp_data, arch))),
        /*  1 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, NXE_AUDIT_ARCH, 1, 0),
        /*  2 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        /*  3 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<__u32>(offsetof(struct seccomp_data, nr))),
#if defined(__x86_64__)
        /*  4 */ BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1), // x32 calls: refused outright
        /*  5 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
#else
        /*  4 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<__u32>(offsetof(struct seccomp_data, nr))),
        /*  5 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<__u32>(offsetof(struct seccomp_data, nr))),
#endif
        /*  6 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_kill, 13, 0),              // -> 20
        /*  7 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_tkill, 16, 0),             // -> 24
        /*  8 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_tgkill, 15, 0),            // -> 24
        /*  9 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_rt_sigqueueinfo, 14, 0),   // -> 24
        /* 10 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_rt_tgsigqueueinfo, 13, 0), // -> 24
        /* 11 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_prlimit64, 12, 0),         // -> 24
        /* 12 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_process_vm_readv, 11, 0),  // -> 24
        /* 13 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_process_vm_writev, 10, 0), // -> 24
        /* 14 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_setpgid, 11, 0),           // -> 26
        /* 15 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kPidfdSendSignal, 2, 0),        // -> 18
        /* 16 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kPidfdOpen, 1, 0),              // -> 18
        /* 17 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ptrace, 10, 1),            // -> 28 / -> 19
        /* 18 */ BPF_STMT(BPF_RET | BPF_K, kEnosys),
        /* 19 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        // kill(pid, sig)
        /* 20 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, arg0),
        /* 21 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, r, 6, 0),                       // -> 28
        /* 22 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, neg_r, 5, 0),                   // -> 28
        /* 23 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0xffffffffu, 4, 5),             // -> 28 / -> 29
        // tkill / tgkill / rt_sigqueueinfo / rt_tgsigqueueinfo / prlimit64 / process_vm_*: the first argument is the
        // target
        /* 24 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, arg0),
        /* 25 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, r, 2, 3),                       // -> 28 / -> 29
        // setpgid(pid, pgid): the second argument is the group joined
        /* 26 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, arg1),
        /* 27 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, r, 0, 1),                       // -> 28 / -> 29
        /* 28 */ BPF_STMT(BPF_RET | BPF_K, kEperm),
        /* 29 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    static_assert(sizeof prog / sizeof prog[0] == 30, "the jump offsets above count on 30 instructions");
    sock_fprog fprog{static_cast<unsigned short>(sizeof prog / sizeof prog[0]), prog};
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return false;
    return ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &fprog) == 0;
#else
    (void)reaper;
    return false; // an architecture this filter does not know: refuse rather than run unguarded
#endif
}

[[noreturn]] void reaper_main(pid_t host, int in_r, int in_w, int out_r, int out_w, char* const* argv,
                              char* const* envp, const char* cwd, const int* keep, std::size_t nkeep) {
    (void)::setpgid(0, 0);
    (void)::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0);
    // Not dumpable, before the CLI exists: the kernel then refuses ptrace access to the reaper's memory
    // (/proc/<reaper>/mem, process_vm_writev, pidfd_getfd, process_madvise) to any process without CAP_SYS_PTRACE,
    // whatever Yama's ptrace_scope. Its /proc/<pid>/* files become root's; list_procs reads the uid from status.
    if (::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) ::_exit(124);
    // No PR_SET_PDEATHSIG here: it fires when the forking *thread* ends, and a host may start a session from a
    // thread that then exits. The loop below watches getppid() instead.
    if (::getppid() != host) ::_exit(125); // the host died already
    ::dup2(in_r, STDIN_FILENO);
    ::dup2(out_w, STDOUT_FILENO);
    ::close(in_r);
    ::close(in_w);
    ::close(out_r);
    ::close(out_w);

    struct sigaction sa{};
    sa.sa_handler = reaper_on_term;
    ::sigemptyset(&sa.sa_mask);
    (void)::sigaction(SIGTERM, &sa, nullptr);
    sigset_t none;
    ::sigemptyset(&none);
    (void)::sigprocmask(SIG_SETMASK, &none, nullptr);

    const pid_t cli = ::fork();
    if (cli < 0) ::_exit(126);
    if (cli == 0) {
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        ::sigemptyset(&dfl.sa_mask);
        (void)::sigaction(SIGTERM, &dfl, nullptr);
        (void)::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0); // dies with the reaper
        // Its own process group, so that kill(0, ...) anywhere in the tree never reaches the reaper's. Checked: a CLI
        // left in the reaper's group could end it with kill(0, ...), which the filter does not refuse (it cannot know
        // the caller's group); the filter instead refuses setpgid into the reaper's group, so no process of the tree is
        // ever in it.
        if (::setpgid(0, 0) != 0 || ::getpgrp() != ::getpid()) ::_exit(124);
        if (!install_reaper_guard(::getppid())) ::_exit(124);
        if (cwd && *cwd && ::chdir(cwd) != 0) ::_exit(126);
        for (std::size_t i = 0; i < nkeep; ++i) {
            const int flags = ::fcntl(keep[i], F_GETFD);
            if (flags >= 0) (void)::fcntl(keep[i], F_SETFD, flags & ~FD_CLOEXEC);
        }
        ::execve(argv[0], argv, envp);
        ::_exit(127);
    }
    // The reaper holds no pipe end: the CLI's stdout reaches EOF when the tree is gone.
    const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull >= 0) {
        ::dup2(devnull, STDIN_FILENO);
        ::dup2(devnull, STDOUT_FILENO);
        ::close(devnull);
    }
    for (std::size_t i = 0; i < nkeep; ++i) ::close(keep[i]);

    const pid_t self = ::getpid();
    int code = 0;
    for (;;) {
        if (g_reaper_term || ::getppid() != host) { // stopped, or the host is gone
            reaper_end_tree(self);
            ::_exit(128 + SIGTERM);
        }
        int st = 0;
        const pid_t r = ::waitpid(-1, &st, WNOHANG);
        if (r == 0) {
            const timespec ts{0, 20 * 1000 * 1000};
            ::nanosleep(&ts, nullptr);
            continue;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            break; // ECHILD: nothing left
        }
        if (r == cli) {
            code = WIFEXITED(st) ? WEXITSTATUS(st) : (WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 1);
            reaper_end_tree(self); // the session is over: whatever the CLI left behind goes with it
            break;
        }
    }
    ::_exit(code);
}

#endif

} // namespace

Status TreeProcessHost::spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                              std::unique_ptr<ProcessHandle>& out) {
    out.reset();
    if (spec.argv.empty() || spec.argv[0].empty() || spec.argv[0][0] != '/') {
        return Status::refused("executable path must be absolute");
    }
    std::vector<std::string> env_strs;
    for (const auto& [k, v] : spec.env) {
        if (k == kSessionMarkVar) continue;
        env_strs.push_back(k + "=" + v);
    }
    env_strs.push_back(mark_of(tag_));
    std::vector<char*> envp;
    for (auto& s : env_strs) envp.push_back(s.data());
    envp.push_back(nullptr);
    std::vector<std::string> argv_strs = spec.argv;
    std::vector<char*> argv;
    for (auto& s : argv_strs) argv.push_back(s.data());
    argv.push_back(nullptr);
    const std::string cwd = spec.cwd;

    int in_pipe[2]{-1, -1};
    int out_pipe[2]{-1, -1};
    if (::pipe(in_pipe) != 0) return Status::failed("stdin pipe failed");
    if (::pipe(out_pipe) != 0) {
        ::close(in_pipe[0]);
        ::close(in_pipe[1]);
        return Status::failed("stdout pipe failed");
    }
    for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1]}) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);

#if defined(__linux__)
    const pid_t host = ::getpid();
    const pid_t pid = ::fork();
    if (pid == 0) {
        reaper_main(host, in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], argv.data(), envp.data(),
                    cwd.c_str(), preserve_fds.data(), preserve_fds.size());
    }
#else
    const pid_t pid = ::fork();
    if (pid == 0) {
        (void)::setpgid(0, 0);
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::close(in_pipe[0]);
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) ::_exit(126);
        for (int fd : preserve_fds) {
            const int flags = ::fcntl(fd, F_GETFD);
            if (flags >= 0) (void)::fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
        }
        ::execve(argv[0], argv.data(), envp.data());
        ::_exit(127);
    }
#endif
    if (pid < 0) {
        for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1]}) ::close(fd);
        return Status::failed("fork failed: errno " + std::to_string(errno));
    }
    (void)::setpgid(pid, pid); // both sides set it, so it holds whichever runs first
    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    (void)::fcntl(in_pipe[1], F_SETFL, ::fcntl(in_pipe[1], F_GETFL) | O_NONBLOCK);
    (void)::fcntl(out_pipe[0], F_SETFL, ::fcntl(out_pipe[0], F_GETFL) | O_NONBLOCK);
    const std::uint64_t started = start_of(pid);
    {
        std::lock_guard<std::mutex> lock(mu_);
        root_ = pid;
        root_pgid_ = pid;
        root_start_ = started;
    }
    out = std::make_unique<TreeHandle>(this, pid, in_pipe[1], out_pipe[0]);
    track();
    return Status::ok();
}

std::vector<TreeProcessHost::Member> TreeProcessHost::members() {
    const auto procs = list_procs();
    std::map<pid_t, const ProcInfo*> by_pid;
    for (const auto& p : procs) by_pid[p.pid] = &p;
    const pid_t self = ::getpid();
    const std::string mark = mark_of(tag_);
    std::set<pid_t> roots;
    bool root_alive = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (root_ > 0) {
            const auto it = by_pid.find(root_);
            root_alive = it != by_pid.end() && it->second->start == root_start_ && !it->second->zombie;
            if (root_alive) roots.insert(root_);
        }
        for (const auto& [pid, start] : known_) {
            const auto it = by_pid.find(pid);
            if (it != by_pid.end() && it->second->start == start) roots.insert(pid);
        }
    }
    // Descendants of every live root, by parent: a child of a process that is ours now is ours.
    bool grew = true;
    std::set<pid_t> tree = roots;
    while (grew) {
        grew = false;
        for (const auto& p : procs) {
            if (!tree.count(p.pid) && tree.count(p.ppid)) {
                tree.insert(p.pid);
                grew = true;
            }
        }
    }
    std::vector<Member> found;
    for (const auto& p : procs) {
        if (p.pid == self || p.zombie) continue;
        // The group is matched only while its leader (the root) is alive with the start time recorded at spawn: once
        // it is gone, the group id may be any later process's.
        const bool in_group = root_alive && root_pgid_ > 1 && p.pgid == root_pgid_;
        if (tree.count(p.pid) || in_group || env_has_mark(p.pid, mark)) found.push_back({p.pid, p.start});
    }
    return found;
}

void TreeProcessHost::track() {
#if defined(__APPLE__)
    const auto now = members();
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& m : now) known_[m.pid] = m.start;
#endif
}

std::vector<pid_t> TreeProcessHost::alive() {
    std::vector<pid_t> out;
    for (const auto& m : members()) out.push_back(m.pid);
    return out;
}

std::size_t TreeProcessHost::kill_all(int max_passes) {
#if defined(__linux__)
    // The reaper ends its tree on SIGTERM; give it a moment, then sweep what the mark and the group still find. The
    // reaper is signalled only while it is still the process spawned (its start time), never a reused pid.
    if (root_ > 0 && start_of(root_) == root_start_) {
        (void)::kill(root_, SIGTERM);
        for (int i = 0; i < 200; ++i) {
            int st = 0;
            const pid_t r = ::waitpid(root_, &st, WNOHANG);
            if (r == root_ || (r < 0 && errno == ECHILD)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
#endif
    for (int pass = 0; pass < max_passes; ++pass) {
        const auto now = members();
        if (now.empty()) return 0;
        // Freeze first, so nothing forks during the pass; a stopped process cannot exit, so its pid cannot be reused
        // between the re-check and the kill. Each pid is signalled only while its start time is the one the walk saw:
        // a pid that changed hands since the walk is let go (SIGCONT if it was stopped) and never killed.
        std::vector<Member> stopped;
        for (const auto& m : now) {
            if (start_of(m.pid) != m.start) continue;
            if (::kill(m.pid, SIGSTOP) == 0) stopped.push_back(m);
        }
        for (const auto& m : stopped) {
            if (start_of(m.pid) == m.start) {
                (void)::kill(m.pid, SIGKILL);
            } else {
                (void)::kill(m.pid, SIGCONT);
            }
        }
        if (root_ > 0) {
            int st = 0;
            (void)::waitpid(root_, &st, WNOHANG);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return members().size();
}

} // namespace nexus::embed
