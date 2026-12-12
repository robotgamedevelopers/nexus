// Project runs and the --watch reaper. The ledger stays in reserve.cpp.
#include "internal.h"
#include "reserve.h"

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <csignal>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

namespace nexus::reserve {
namespace {

volatile std::sig_atomic_t g_stop = 0;

void on_stop(int) { g_stop = 1; }

struct SigStop {
    struct sigaction old_int {};
    struct sigaction old_term {};
    struct sigaction old_hup {};
    bool on = false;
    SigStop() {
        g_stop = 0;
        struct sigaction sa {};
        sa.sa_handler = on_stop;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        if (sigaction(SIGINT, &sa, &old_int) != 0) return;
        if (sigaction(SIGTERM, &sa, &old_term) != 0) return;
        if (sigaction(SIGHUP, &sa, &old_hup) != 0) return;
        on = true;
    }
    ~SigStop() {
        if (!on) return;
        sigaction(SIGINT, &old_int, nullptr);
        sigaction(SIGTERM, &old_term, nullptr);
        sigaction(SIGHUP, &old_hup, nullptr);
    }
};

std::string executable_path() {
#if defined(__linux__)
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    return buf;
#elif defined(__APPLE__)
    char small[4096];
    uint32_t size = sizeof small;
    if (_NSGetExecutablePath(small, &size) != 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(&buf[0], &size) != 0) return {};
        buf.resize(std::strlen(buf.c_str()));
        char resolved[PATH_MAX];
        if (::realpath(buf.c_str(), resolved) == nullptr) return buf;
        return resolved;
    }
    char resolved[PATH_MAX];
    if (::realpath(small, resolved) == nullptr) return small;
    return resolved;
#else
    return {};
#endif
}

std::string dir_of(const std::string& path) {
    const auto slash = path.rfind('/');
    if (slash == std::string::npos) return {};
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

bool under(const std::string& root, const std::string& path) {
    if (root == path) return true;
    const std::string prefix = root + "/";
    return path.size() >= prefix.size() && path.compare(0, prefix.size(), prefix) == 0;
}

bool eval_real(const std::string& in, std::string& out) {
    char buf[PATH_MAX];
    if (::realpath(in.c_str(), buf) == nullptr) return false;
    out = buf;
    return true;
}

std::string base_name(const std::string& path) {
    const auto slash = path.rfind('/');
    if (slash == std::string::npos) return path;
    return path.substr(slash + 1);
}

void remove_tree_at(int parent_fd, const char* name) {
    const int sub_fd = ::openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (sub_fd < 0) {
        if (errno == ENOTDIR || errno == ELOOP) {
            ::unlinkat(parent_fd, name, 0);
        }
        return;
    }
    DIR* d = ::fdopendir(sub_fd);
    if (d == nullptr) {
        ::close(sub_fd);
        return;
    }
    while (dirent* ent = ::readdir(d)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        remove_tree_at(sub_fd, ent->d_name);
    }
    ::closedir(d);
    ::unlinkat(parent_fd, name, AT_REMOVEDIR);
}


bool mkdir_all(const std::string& path) {
    if (path.empty() || path[0] != '/') return false;
    struct stat st {};
    if (::stat(path.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
    if (path == "/") return true;
    const auto slash = path.rfind('/');
    const std::string parent = (slash == 0 || slash == std::string::npos) ? std::string("/") : path.substr(0, slash);
    if (!mkdir_all(parent)) return false;
    if (::mkdir(path.c_str(), 0700) == 0) return true;
    return errno == EEXIST && ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string make_scratch() {
    const char* env = std::getenv("TMPDIR");
    std::string base = (env != nullptr && env[0] != '\0') ? env : "/tmp";
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    std::string tmpl = base + "/nexus-project-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) return {};
    return buf.data();
}

void sleep_ms(std::int64_t ms) {
    timespec ts {};
    ts.tv_sec = static_cast<time_t>(ms / 1000);
    ts.tv_nsec = static_cast<long>((ms % 1000) * 1000000L);
    while (::nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

bool parent_dead(int ppid) {
    if (::getppid() != ppid) return true;
    errno = 0;
    if (::kill(ppid, 0) == 0) return false;
    return errno != EPERM;
}

#if defined(__linux__) && defined(SYS_close_range)
bool try_close_range(unsigned first, unsigned last) {
    if (first > last) return true;
    return ::syscall(SYS_close_range, first, last, 0U) == 0;
}
#endif

void close_from(int first, int keep_a, int keep_b) {
    if (first < 0) first = 0;
#if defined(__linux__) && defined(SYS_close_range)
    int keeps[2];
    int nkeep = 0;
    if (keep_a >= first) keeps[nkeep++] = keep_a;
    if (keep_b >= first && keep_b != keep_a) keeps[nkeep++] = keep_b;
    if (nkeep == 2 && keeps[0] > keeps[1]) {
        const int tmp = keeps[0];
        keeps[0] = keeps[1];
        keeps[1] = tmp;
    }
    bool closed_all = true;
    unsigned cur = static_cast<unsigned>(first);
    for (int i = 0; i < nkeep; ++i) {
        const unsigned k = static_cast<unsigned>(keeps[i]);
        if (cur < k && !try_close_range(cur, k - 1U)) {
            closed_all = false;
            break;
        }
        cur = k + 1U;
    }
    if (closed_all && try_close_range(cur, ~0U)) return;
#endif
    long max_fd = ::sysconf(_SC_OPEN_MAX);
    if (max_fd <= 0) max_fd = 1024;
    if (max_fd > 65536) max_fd = 65536;
    for (int fd = first; fd < static_cast<int>(max_fd); ++fd) {
        if (fd == keep_a || fd == keep_b) continue;
        ::close(fd);
    }
}

struct Cap {
    std::string data;
    bool truncated = false;
    void add(const char* p, std::size_t n) {
        constexpr std::size_t kCap = 262144;
        if (data.size() >= kCap) {
            truncated = true;
            return;
        }
        const std::size_t room = kCap - data.size();
        if (n > room) {
            data.append(p, room);
            truncated = true;
            return;
        }
        data.append(p, n);
    }
};

void drain_fd(int fd, Cap& cap, bool& eof) {
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) eof = true;
            return;
        }
        if (n == 0) {
            eof = true;
            return;
        }
        cap.add(buf, static_cast<std::size_t>(n));
    }
}

#if defined(__linux__)
CallStatus landlock_abi(const std::string& wall) {
    int fds[2];
    if (::pipe(fds) != 0) return CallStatus{"project jobs require signal isolation (Landlock ABI 6 or newer)", false};
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return CallStatus{"project jobs require signal isolation (Landlock ABI 6 or newer)", false};
    }
    if (pid == 0) {
        ::dup2(fds[1], 1);
        const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            ::dup2(devnull, 0);
            ::dup2(devnull, 2);
        }
        close_from(3, -1, -1);
        const char* argv[] = {wall.c_str(), "check", nullptr};
        const char* envp[] = {"PATH=/usr/bin:/bin", nullptr};
        ::execve(wall.c_str(), const_cast<char**>(argv), const_cast<char**>(envp));
        _exit(127);
    }
    ::close(fds[1]);
    std::string out;
    char buf[512];
    for (;;) {
        const ssize_t n = ::read(fds[0], buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    int abi = 0;
    bool saw = false;
    std::string field;
    auto take = [&](const std::string& f) {
        if (saw || f.rfind("abi=", 0) != 0) return;
        saw = true;
        const std::string num = f.substr(4);
        int v = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return;
            const int d = c - '0';
            if (v > (INT_MAX - d) / 10) return;
            v = v * 10 + d;
        }
        if (!num.empty()) abi = v;
    };
    for (char c : out) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!field.empty()) take(field);
            field.clear();
        } else {
            field.push_back(c);
        }
    }
    if (!field.empty()) take(field);
    const bool exited = WIFEXITED(status) != 0 && WEXITSTATUS(status) == 0;
    if (!exited || abi < 6) {
        return CallStatus{"project jobs require signal isolation (Landlock ABI 6 or newer)", false};
    }
    return {};
}
#endif

struct Child {
    pid_t pid = -1;
    int out_fd = -1;
    ~Child() {
        if (out_fd >= 0) ::close(out_fd);
        if (pid > 0) {
            ::kill(-pid, SIGKILL);
            int status = 0;
            ::waitpid(pid, &status, 0);
        }
    }
};

CallStatus spawn(const std::string& wall, const std::string& project, const std::string& scratch,
                 const std::vector<std::string>& argv, Child& child, int& exec_errno) {
    exec_errno = 0;
    int outp[2];
    int errp[2];
    if (::pipe(outp) != 0) return CallStatus{std::strerror(errno), false};
    if (::pipe(errp) != 0) {
        ::close(outp[0]);
        ::close(outp[1]);
        return CallStatus{std::strerror(errno), false};
    }
    ::fcntl(errp[1], F_SETFD, FD_CLOEXEC);
    std::vector<std::string> args;
    args.push_back(wall);
    args.push_back("--write");
    args.push_back(project);
    args.push_back("--write");
    args.push_back(scratch);
    args.push_back("--env");
    args.push_back("TMPDIR");
    args.push_back("--net-deny");
    args.push_back("--");
    for (const std::string& a : argv) args.push_back(a);
    std::vector<char*> av;
    av.reserve(args.size() + 1);
    for (std::string& a : args) av.push_back(a.data());
    av.push_back(nullptr);
    const std::string path_env = "PATH=/usr/bin:/bin";
    const std::string home_env = "HOME=" + scratch;
    const std::string tmp_env = "TMPDIR=" + scratch;
    const std::string lang_env = "LANG=C";
    char* ev[] = {const_cast<char*>(path_env.c_str()), const_cast<char*>(home_env.c_str()),
                  const_cast<char*>(tmp_env.c_str()), const_cast<char*>(lang_env.c_str()), nullptr};
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(outp[0]);
        ::close(outp[1]);
        ::close(errp[0]);
        ::close(errp[1]);
        return CallStatus{std::strerror(errno), false};
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::dup2(outp[1], 1);
        ::dup2(outp[1], 2);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) ::dup2(devnull, 0);
        if (::chdir(project.c_str()) != 0) {
            const int saved = errno;
            const ssize_t w = ::write(errp[1], &saved, sizeof saved);
            (void)w;
            _exit(127);
        }
        close_from(3, errp[1], -1);
        ::execve(wall.c_str(), av.data(), ev);
        const int saved = errno;
        const ssize_t w = ::write(errp[1], &saved, sizeof saved);
        (void)w;
        _exit(127);
    }
    ::close(outp[1]);
    ::close(errp[1]);
    ::setpgid(pid, pid);
    int got = 0;
    std::size_t have = 0;
    while (have < sizeof got) {
        const ssize_t n = ::read(errp[0], reinterpret_cast<char*>(&got) + have, sizeof got - have);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        have += static_cast<std::size_t>(n);
    }
    ::close(errp[0]);
    if (have == sizeof got) {
        int status = 0;
        ::waitpid(pid, &status, 0);
        exec_errno = got;
        ::close(outp[0]);
        return CallStatus{std::string("project job: ") + std::strerror(got), false};
    }
    child.pid = pid;
    child.out_fd = outp[0];
    const int flags = ::fcntl(child.out_fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(child.out_fd, F_SETFL, flags | O_NONBLOCK);
    return {};
}

pid_t start_watch(const std::string& self, pid_t parent, pid_t group, const std::string& scratch) {
    const std::string pps = std::to_string(static_cast<long long>(parent));
    const std::string pgs = std::to_string(static_cast<long long>(group));
    const pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        ::setpgid(0, 0);
        close_from(3, -1, -1);
        ::execl(self.c_str(), self.c_str(), "--watch", pps.c_str(), pgs.c_str(), scratch.c_str(),
                static_cast<char*>(nullptr));
        _exit(127);
    }
    ::setpgid(pid, pid);
    return pid;
}

std::string finish_json(int exit_code, const Cap& cap) {
    std::string o = "{\"exit\":";
    o += std::to_string(exit_code);
    o += ",\"output\":";
    o += json_quote(cap.data);
    o += ",\"state\":\"finished\",\"truncated\":";
    o += cap.truncated ? "true" : "false";
    o += "}\n";
    return o;
}

}  // namespace

void remove_tree(const std::string& path) {
    if (path.empty()) return;
    const int root_fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root_fd < 0) return;
    DIR* d = ::fdopendir(root_fd);
    if (d == nullptr) {
        ::close(root_fd);
        return;
    }
    while (dirent* ent = ::readdir(d)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        remove_tree_at(root_fd, ent->d_name);
    }
    ::closedir(d);
    ::rmdir(path.c_str());
}

bool watch(const Guard& guard) {
    while (!guard.group_gone()) {
        if (guard.parent_gone()) {
            guard.kill_group();
            if (guard.cleanup) {
                for (int i = 0; i < 20 && !guard.group_gone(); ++i) {
                    guard.sleep_ms(50);
                }
                guard.cleanup();
            }
            return true;
        }
        guard.sleep_ms(kPollMs);
    }
    if (guard.cleanup && guard.parent_gone()) {
        guard.cleanup();
    }
    return false;
}

int watch_process(int ppid, int pgid, const std::string& scratch) {
    Guard guard;
    guard.parent_gone = [ppid] { return parent_dead(ppid); };
    guard.group_gone = [pgid] {
        errno = 0;
        if (::kill(-pgid, 0) == 0) return false;
        return errno == ESRCH;
    };
    guard.kill_group = [pgid] { ::kill(-pgid, SIGKILL); };
    guard.sleep_ms = [](std::int64_t ms) { sleep_ms(ms); };
    if (!scratch.empty() && scratch[0] == '/' && base_name(scratch).rfind("nexus-project-", 0) == 0) {
        guard.cleanup = [scratch] { remove_tree(scratch); };
    }
    watch(guard);
    return 0;
}

CallStatus run_project(const std::string& dir, const std::string& owner, const std::string& project, const Request& req,
                       std::string& out, const CallOptions* opt) {
    if (req.argv.empty() || req.argv.size() > 256 || req.argv[0].empty() || !req.lease.empty() || req.minutes) {
        return CallStatus{"supply argv for a project job", false};
    }
    for (const std::string& arg : req.argv) {
        if (arg.find('\0') != std::string::npos) {
            return CallStatus{"supply argv for a project job", false};
        }
    }
    if (req.action == "sandbox" && (req.exclusive || req.slots || req.wait_seconds)) {
        return CallStatus{"reservation options require run", false};
    }
    int seconds = req.seconds ? *req.seconds : 60;
    int wait = req.wait_seconds ? *req.wait_seconds : 0;
    if (seconds < 1 || seconds > 7200 || wait < 0 || wait > 3600) return CallStatus{"invalid job duration", false};
    if (project.empty() || project[0] != '/' || base_name(dir) != "reserve") {
        return CallStatus{"invalid project binding", false};
    }
    if (!mkdir_all(dir)) return CallStatus{std::strerror(errno), false};
    std::string root;
    std::string resolved_project;
    const std::string parent = dir == "/" ? std::string("/") : dir.substr(0, dir.rfind('/'));
    if (!eval_real(parent, root) || !eval_real(project, resolved_project)) {
        return CallStatus{"invalid project binding", false};
    }
    if (resolved_project == "/" || under(resolved_project, root) || under(root, resolved_project)) {
        return CallStatus{"project overlaps server state", false};
    }
    const std::string self = executable_path();
    if (self.empty()) return CallStatus{"packaged sandbox unavailable", false};
    const std::string wall = dir_of(self) + "/nexus-sandbox";
    struct stat st {};
    if (::stat(wall.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return CallStatus{"packaged sandbox unavailable", false};
    }
#if defined(__linux__)
    CallStatus abi = landlock_abi(wall);
    if (!abi.ok()) return abi;
#endif
    const int parent_pid = ::getppid();
    SigStop signals;
    struct RunState {
        std::string scratch;
        Child child;
        pid_t watch_pid = -1;
        Cap cap;
        void cleanup() {
            if (watch_pid > 0) {
                ::kill(watch_pid, SIGKILL);
                int st_ignored = 0;
                ::waitpid(watch_pid, &st_ignored, 0);
                watch_pid = -1;
            }
            if (child.pid > 0) {
                ::kill(-child.pid, SIGKILL);
                int st_ignored = 0;
                ::waitpid(child.pid, &st_ignored, 0);
                child.pid = -1;
            }
            if (child.out_fd >= 0) {
                ::close(child.out_fd);
                child.out_fd = -1;
            }
            if (!scratch.empty()) {
                remove_tree(scratch);
                scratch.clear();
            }
        }
        ~RunState() { cleanup(); }
    } state;

    JobLoopHooks hooks;
    hooks.now_ms = []() -> std::int64_t {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    hooks.sleep_ms = [](int ms) { sleep_ms(ms); };
    hooks.operate = [&](Request op_req, Reply* reply) -> CallStatus {
        return operate(dir, owner, std::move(op_req), nullptr, reply, {}, opt);
    };
    hooks.stop_requested = [&]() -> bool { return g_stop != 0 || parent_dead(parent_pid); };
    hooks.spawn = [&]() -> CallStatus {
        state.scratch = make_scratch();
        if (state.scratch.empty()) return CallStatus{std::strerror(errno), false};
        int exec_errno = 0;
        CallStatus started_job = spawn(wall, resolved_project, state.scratch, req.argv, state.child, exec_errno);
        if (!started_job.ok()) return started_job;
        state.watch_pid = start_watch(self, ::getpid(), state.child.pid, state.scratch);
        if (state.watch_pid < 0) return CallStatus{"project job: watchdog", false};
        return {};
    };
    hooks.drain_output = [&](bool& eof) { drain_fd(state.child.out_fd, state.cap, eof); };
    hooks.wait_child_nohang = [&](int& status, bool& reaped, std::string& err_msg) {
        const pid_t got = ::waitpid(state.child.pid, &status, WNOHANG);
        if (got == state.child.pid) {
            reaped = true;
        } else if (got < 0 && errno != EINTR) {
            err_msg = std::string("project job: ") + std::strerror(errno);
        }
    };
    hooks.kill_child = [&]() {
        if (state.child.pid > 0) ::kill(-state.child.pid, SIGKILL);
    };
    hooks.wait_child_blocking = [&]() {
        if (state.child.pid > 0) {
            int ignored = 0;
            ::waitpid(state.child.pid, &ignored, 0);
        }
    };
    hooks.poll_output = [&](int wait_ms, short& revents) -> int {
        struct pollfd pfd {};
        pfd.fd = state.child.out_fd;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, wait_ms);
        revents = pfd.revents;
        return pr;
    };
    hooks.cleanup = [&]() {
        state.child.pid = -1;
        state.cleanup();
    };

    const JobLoopResult res = run_project_loop(req, seconds, wait, hooks);
    if (!res.status.ok()) return res.status;
    out = finish_json(res.exit_code, state.cap);
    return {};
}

JobLoopResult run_project_loop(const Request& req, int seconds, int wait, const JobLoopHooks& hooks) {
    const std::int64_t started = hooks.now_ms();
    std::string held;
    struct Release {
        bool armed = false;
        std::string lease;
        const JobLoopHooks* hooks = nullptr;
        ~Release() {
            if (hooks != nullptr && hooks->cleanup) hooks->cleanup();
            if (!armed || hooks == nullptr) return;
            Request rel;
            rel.action = "release";
            rel.lease = lease;
            rel.job = true;
            (void)hooks->operate(std::move(rel), nullptr);
        }
    } release;
    release.hooks = &hooks;

    if (req.action == "run") {
        const std::int64_t until = started + static_cast<std::int64_t>(wait) * 1000;
        for (;;) {
            if (hooks.stop_requested()) return {CallStatus{"project run cancelled", false}, -1, false};
            Request acquire;
            acquire.action = "acquire";
            acquire.minutes = 1;
            acquire.exclusive = req.exclusive;
            acquire.slots = req.slots;
            acquire.job = true;
            Reply reply;
            CallStatus got = hooks.operate(std::move(acquire), &reply);
            if (!got.ok()) return {got, -1, false};
            if (reply.state == "held" && reply.held) {
                held = reply.held->lease;
                break;
            }
            if (hooks.now_ms() >= until) {
                int want = 1;
                if (req.exclusive && *req.exclusive) want = reply.capacity;
                else if (req.slots) want = *req.slots;
                return {CallStatus{no_slot_message(want, reply.capacity, reply.available, wait), true}, -1, false};
            }
            hooks.sleep_ms(100);
        }
        release.armed = true;
        release.lease = held;
    }

    CallStatus started_job = hooks.spawn();
    if (!started_job.ok()) return {started_job, -1, false};

    bool eof = false;
    const std::int64_t deadline = hooks.now_ms() + static_cast<std::int64_t>(seconds) * 1000;
    std::int64_t renew_at = hooks.now_ms() + 15000;
    std::string reason;
    int status = 0;
    bool reaped = false;
    while (!reaped) {
        hooks.drain_output(eof);
        std::string wait_err;
        hooks.wait_child_nohang(status, reaped, wait_err);
        if (reaped) break;
        if (!wait_err.empty()) {
            reason = wait_err;
            break;
        }
        if (reason.empty()) {
            if (hooks.stop_requested()) reason = "caller stopped";
            else if (hooks.now_ms() >= deadline) reason = "project job timed out";
            else if (!held.empty() && hooks.now_ms() >= renew_at) {
                Request renew;
                renew.action = "renew";
                renew.lease = held;
                renew.minutes = 1;
                renew.job = true;
                CallStatus again = hooks.operate(std::move(renew), nullptr);
                if (!again.ok()) reason = "reservation lost";
                renew_at = hooks.now_ms() + 15000;
            }
            if (!reason.empty()) hooks.kill_child();
        }
        const std::int64_t now = hooks.now_ms();
        std::int64_t next_wake = now + 250;
        if (reason.empty()) {
            if (deadline < next_wake) next_wake = deadline;
            if (!held.empty() && renew_at < next_wake) next_wake = renew_at;
        }
        int wait_ms = 0;
        if (next_wake > now) {
            const std::int64_t diff = next_wake - now;
            wait_ms = diff > INT_MAX ? INT_MAX : (diff > 0 ? static_cast<int>(diff) : 1);
        }
        if (!eof) {
            short revents = 0;
            (void)hooks.poll_output(wait_ms, revents);
        } else {
            // Sleep briefly after pipe EOF so a quiet child does not busy-spin waitpid.
            hooks.sleep_ms(wait_ms < 10 ? wait_ms : 10);
        }
        if (hooks.helper_crashed && hooks.helper_crashed()) {
            release.armed = false;
            release.hooks = nullptr;
            return {CallStatus{"helper crashed", false}, -1, false};
        }
    }
    hooks.kill_child();
    if (!reaped) hooks.wait_child_blocking();
    if (!reason.empty()) {
        if (hooks.on_abort) hooks.on_abort(reason);
        return {CallStatus{reason, false}, -1, false};
    }
    if (hooks.on_enter_drain) hooks.on_enter_drain();
    // Keep child.out_fd non-blocking and bound the final post-reap drain at 1s (matching Go's WaitDelay = 1s),
    // so an escaped grandchild keeping stdout/stderr open cannot stall the helper past its budget.
    const std::int64_t drain_bound_ms = hooks.faulty_unbounded_drain
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::hours(100000)).count()
        : std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::seconds(1)).count();
    const std::int64_t drain_until = hooks.now_ms() + drain_bound_ms;
    while (!eof) {
        hooks.drain_output(eof);
        if (eof) break;
        const std::int64_t now = hooks.now_ms();
        if (now >= drain_until) break;
        const std::int64_t rem_ms = drain_until - now;
        const int wait_ms = rem_ms > INT_MAX ? INT_MAX : (rem_ms > 0 ? static_cast<int>(rem_ms) : 1);
        short revents = 0;
        const int pr = hooks.poll_output(wait_ms, revents);
        if (hooks.helper_crashed && hooks.helper_crashed()) {
            release.armed = false;
            release.hooks = nullptr;
            return {CallStatus{"helper crashed", false}, -1, false};
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            if (hooks.faulty_unbounded_drain) continue;
            break;
        }
        if ((revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
            hooks.drain_output(eof);
            if ((revents & (POLLHUP | POLLERR | POLLNVAL)) != 0 && !eof) break;
        }
    }
    int exit_code = -1;
    if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
    return {CallStatus{}, exit_code, true};
}

}  // namespace nexus::reserve
