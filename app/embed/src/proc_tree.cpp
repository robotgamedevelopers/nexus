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
#include <sys/mman.h>
#include <sys/syscall.h>
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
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

// The reaper program (src/reaper/reaper.c), built with this library and carried in it as bytes.
const unsigned char kReaperImage[] = {
#include "reaper_image.inc"
};

// A sealed, close-on-exec memfd holding the reaper program, ready for execveat. -1 if the kernel refuses one
// (vm.memfd_noexec=2, or a kernel before memfd): the session then does not start.
int reaper_fd() {
#ifndef MFD_EXEC
#define MFD_EXEC 0x0010U
#endif
    int fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-reaper", MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_EXEC));
    if (fd < 0 && errno == EINVAL) { // a kernel before MFD_EXEC (6.3)
        fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-reaper", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    }
    if (fd < 0) return -1;
    std::size_t off = 0;
    while (off < sizeof kReaperImage) {
        const ssize_t n = ::write(fd, kReaperImage + off, sizeof kReaperImage - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            return -1;
        }
        off += static_cast<std::size_t>(n);
    }
    if (::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// The process's start time, read again through a pidfd opened first: the signal goes to the process the walk saw or
// to nobody. Returns true if it was sent.
bool kill_checked(pid_t pid, std::uint64_t start, int sig) {
    const int pfd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    if (pfd < 0) return false;
    bool sent = false;
    if (start_of(pid) == start) sent = ::syscall(SYS_pidfd_send_signal, pfd, sig, nullptr, 0) == 0;
    ::close(pfd);
    return sent;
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
    // nexus-reaper <host pid> <cwd> <n> <keep fds...> -- <cli argv...>, run from a sealed memfd (reaper.c).
    const int image = reaper_fd();
    if (image < 0) {
        for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1]}) ::close(fd);
        return Status::failed("cannot run the reaper from a memfd: errno " + std::to_string(errno) +
                              " (vm.memfd_noexec=2 refuses it)");
    }
    std::vector<std::string> reaper_strs = {"nexus-reaper", std::to_string(::getpid()), cwd,
                                            std::to_string(preserve_fds.size())};
    for (int fd : preserve_fds) reaper_strs.push_back(std::to_string(fd));
    reaper_strs.push_back("--");
    for (const auto& a : argv_strs) reaper_strs.push_back(a);
    std::vector<char*> reaper_argv;
    for (auto& s : reaper_strs) reaper_argv.push_back(s.data());
    reaper_argv.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) { // a fork of a threaded host: async-signal-safe calls only, until the exec
        (void)::setpgid(0, 0);
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        for (int fd : preserve_fds) {
            const int flags = ::fcntl(fd, F_GETFD);
            if (flags >= 0) (void)::fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
        }
        ::syscall(SYS_execveat, image, "", reaper_argv.data(), envp.data(), AT_EMPTY_PATH);
        ::_exit(127);
    }
    ::close(image);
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
#if defined(__linux__)
        // Each process through a pidfd checked against the start time the walk saw: a pid that changed hands is
        // never signalled, with no window. The reaper last, once nothing else is found: killed earlier, its
        // children would go to init instead of to it.
        bool others = false;
        for (const auto& m : now) {
            if (m.pid == root_) continue;
            others = true;
            (void)kill_checked(m.pid, m.start, SIGKILL);
        }
        if (!others) {
            for (const auto& m : now) (void)kill_checked(m.pid, m.start, SIGKILL);
        }
#else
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
#endif
        if (root_ > 0) {
            int st = 0;
            (void)::waitpid(root_, &st, WNOHANG);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return members().size();
}

} // namespace nexus::embed
