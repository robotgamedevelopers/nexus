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

std::vector<ProcInfo> list_procs() {
    std::vector<ProcInfo> out;
    DIR* d = ::opendir("/proc");
    if (!d) return out;
    const uid_t me = ::getuid();
    while (dirent* e = ::readdir(d)) {
        char* end = nullptr;
        const long pid = std::strtol(e->d_name, &end, 10);
        if (pid <= 1 || *end != '\0') continue;
        const std::string dir = std::string("/proc/") + e->d_name;
        struct stat st{};
        if (::stat(dir.c_str(), &st) != 0 || st.st_uid != me) continue;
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

// ---- the reaper: runs in a fork of a threaded launcher, so only async-signal-safe calls from here on ----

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

[[noreturn]] void reaper_main(pid_t launcher, int in_r, int in_w, int out_r, int out_w, char* const* argv,
                              char* const* envp, const char* cwd, const int* keep, std::size_t nkeep) {
    (void)::setpgid(0, 0);
    (void)::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0);
    // No PR_SET_PDEATHSIG here: it fires when the forking *thread* ends, and a launcher may start a session from a
    // thread that then exits. The loop below watches getppid() instead.
    if (::getppid() != launcher) ::_exit(125); // the launcher died already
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
        if (g_reaper_term || ::getppid() != launcher) { // stopped, or the launcher is gone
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
    const pid_t launcher = ::getpid();
    const pid_t pid = ::fork();
    if (pid == 0) {
        reaper_main(launcher, in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], argv.data(), envp.data(),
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
    {
        std::lock_guard<std::mutex> lock(mu_);
        root_ = pid;
        root_pgid_ = pid;
    }
    out = std::make_unique<TreeHandle>(this, pid, in_pipe[1], out_pipe[0]);
    track();
    return Status::ok();
}

std::vector<pid_t> TreeProcessHost::members() {
    const auto procs = list_procs();
    std::map<pid_t, const ProcInfo*> by_pid;
    for (const auto& p : procs) by_pid[p.pid] = &p;
    const pid_t self = ::getpid();
    const std::string mark = mark_of(tag_);
    std::set<pid_t> found;
    std::set<pid_t> roots;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (root_ > 0) roots.insert(root_);
        for (const auto& [pid, start] : known_) {
            const auto it = by_pid.find(pid);
            if (it != by_pid.end() && it->second->start == start) roots.insert(pid);
        }
    }
    // Descendants of every root, by parent.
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
    for (const auto& p : procs) {
        if (p.pid == self || p.zombie) continue;
        if (tree.count(p.pid) || (root_pgid_ > 1 && p.pgid == root_pgid_) || env_has_mark(p.pid, mark)) {
            found.insert(p.pid);
        }
    }
    return {found.begin(), found.end()};
}

void TreeProcessHost::track() {
#if defined(__APPLE__)
    const auto procs = list_procs();
    const auto now = members();
    std::lock_guard<std::mutex> lock(mu_);
    for (const pid_t pid : now) {
        for (const auto& p : procs) {
            if (p.pid == pid) known_[pid] = p.start;
        }
    }
#endif
}

std::vector<pid_t> TreeProcessHost::alive() { return members(); }

std::size_t TreeProcessHost::kill_all(int max_passes) {
#if defined(__linux__)
    // The reaper ends its tree on SIGTERM; give it a moment, then sweep what the mark and the group still find.
    if (root_ > 0 && ::kill(root_, 0) == 0) {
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
        for (const pid_t pid : now) (void)::kill(pid, SIGSTOP); // freeze first, so nothing forks during the pass
        for (const pid_t pid : now) (void)::kill(pid, SIGKILL);
        if (root_ > 0) {
            int st = 0;
            (void)::waitpid(root_, &st, WNOHANG);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return members().size();
}

} // namespace nexus::embed
