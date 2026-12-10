// nexus engine, layer A5: public runner and POSIX spawn orchestration (fork, clean FDs, wall setup, wait).
#include "internal.h"

#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace nexus::app::wall {

#if !defined(__APPLE__) && !defined(__linux__)
namespace detail {
HostCapabilities probe_host_os() {
    HostCapabilities hc;
    hc.note = "unsupported OS";
    return hc;
}
bool apply_kernel_wall_in_child(const WallPlan& plan, int) { return plan.unwalled; }
}  // namespace detail
#endif

HostCapabilities probe_host_wall() { return detail::probe_host_os(); }

namespace {

#if !defined(_WIN32)
bool is_kept_fd(int fd, const int* sorted_keep, std::size_t keep_count) noexcept {
    for (std::size_t i = 0; i < keep_count; ++i) {
        if (sorted_keep[i] == fd) return true;
        if (sorted_keep[i] > fd) break;
    }
    return false;
}

void close_inherited_fds_except(const int* sorted_keep, std::size_t keep_count) noexcept {
#if defined(__linux__) && defined(SYS_close_range)
    {
        unsigned int cur = 3u;
        bool ok = true;
        for (std::size_t i = 0; i < keep_count; ++i) {
            const int kfd = sorted_keep[i];
            if (kfd < 3) continue;
            const auto uk = static_cast<unsigned int>(kfd);
            if (cur < uk) {
                if (::syscall(SYS_close_range, cur, uk - 1u, 0u) != 0) {
                    ok = false;
                    break;
                }
            }
            cur = uk + 1u;
        }
        if (ok && cur <= ~0u) {
            if (::syscall(SYS_close_range, cur, ~0u, 0u) == 0) {
                return;
            }
        }
    }
#endif
    // Fallback 1: enumerate /proc/self/fd (Linux) or /dev/fd (macOS/POSIX) so arbitrarily high FDs are closed.
    const char* const fd_dirs[] = {"/proc/self/fd", "/dev/fd"};
    for (const char* dpath : fd_dirs) {
        DIR* dp = ::opendir(dpath);
        if (dp == nullptr) continue;
        const int dfd = ::dirfd(dp);
        std::vector<int> to_close;
        while (struct dirent* de = ::readdir(dp)) {
            if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
            long v = 0;
            bool digits = true;
            for (const char* p = de->d_name; *p != '\0'; ++p) {
                if (*p < '0' || *p > '9' || v > (INT_MAX / 10)) {
                    digits = false;
                    break;
                }
                v = v * 10 + (*p - '0');
            }
            if (!digits) continue;
            const int fd = static_cast<int>(v);
            if (fd < 3 || fd == dfd || is_kept_fd(fd, sorted_keep, keep_count)) continue;
            to_close.push_back(fd);
        }
        ::closedir(dp);
        for (int fd : to_close) {
            (void)::close(fd);
        }
        return;
    }

    // Fallback 2: full RLIMIT_NOFILE sweep (never truncating at 1024).
    long max_fd = ::sysconf(_SC_OPEN_MAX);
    struct rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        max_fd = static_cast<long>(rl.rlim_cur);
    }
    if (max_fd < 4096) max_fd = 4096;
    if (max_fd > 1048576) max_fd = 1048576;
    for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) {
        if (is_kept_fd(fd, sorted_keep, keep_count)) continue;
        (void)::close(fd);
    }
}

void set_cloexec(int fd) {
    if (fd >= 0) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
}

void read_available(int fd, std::string& dst, bool& open_flag) {
    char buf[4096];
    ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) {
        dst.append(buf, static_cast<std::size_t>(n));
    } else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
        ::close(fd);
        open_flag = false;
    }
}
#endif

}  // namespace

RunResult run_walled(const WallPolicySpec& spec, const SecretDetector& detector, bool capture_output,
                     WallObserver* observer) {
    RunResult res;
    const HostCapabilities host = probe_host_wall();
    res.plan = build_plan(spec, host, detector, observer);
    if (!res.plan.ok()) return res;
    if (spec.argv.empty()) {
        res.plan.refusals.push_back({"missing_argv", "argv must not be empty"});
        return res;
    }

#if defined(_WIN32)
    res.plan.refusals.push_back({"unsupported_os", "Win32 wall execution not implemented yet"});
    return res;
#else
    // Pre-build argv and envp arrays BEFORE fork() so child executes zero heap allocations.
    std::string exec_binary = res.plan.resolved_command;
    std::vector<std::string> owned_args;
    if (!res.plan.unwalled && res.plan.os == TargetOS::macos) {
        exec_binary = "/usr/bin/sandbox-exec";
        owned_args.push_back("sandbox-exec");
        owned_args.push_back("-p");
        owned_args.push_back(res.plan.darwin.profile_text);
        for (const std::string& kv : res.plan.darwin.params) {
            owned_args.push_back("-D");
            owned_args.push_back(kv);
        }
        owned_args.push_back("--");
        owned_args.push_back(res.plan.resolved_command);
        for (std::size_t i = 1; i < res.plan.argv.size(); ++i) owned_args.push_back(res.plan.argv[i]);
    } else {
        owned_args.push_back(res.plan.argv[0]);
        for (std::size_t i = 1; i < res.plan.argv.size(); ++i) owned_args.push_back(res.plan.argv[i]);
    }

    std::vector<char*> c_argv;
    c_argv.reserve(owned_args.size() + 1);
    for (std::string& s : owned_args) c_argv.push_back(const_cast<char*>(s.c_str()));
    c_argv.push_back(nullptr);

    std::vector<std::string> owned_env = res.plan.env;
    std::vector<char*> c_envp;
    c_envp.reserve(owned_env.size() + 1);
    for (std::string& s : owned_env) c_envp.push_back(const_cast<char*>(s.c_str()));
    c_envp.push_back(nullptr);

    const char* cwd_cstr = res.plan.resolved_cwd.empty() ? nullptr : res.plan.resolved_cwd.c_str();
    const char* bin_cstr = exec_binary.c_str();

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    int fail_pipe[2] = {-1, -1};
    if (::pipe(fail_pipe) != 0) {
        res.plan.refusals.push_back({"os_pipe", "pipe failed"});
        return res;
    }
    set_cloexec(fail_pipe[0]);
    set_cloexec(fail_pipe[1]);

    if (capture_output) {
        if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
            if (out_pipe[0] >= 0) {
                ::close(out_pipe[0]);
                ::close(out_pipe[1]);
            }
            ::close(fail_pipe[0]);
            ::close(fail_pipe[1]);
            res.plan.refusals.push_back({"os_pipe", "stdout/stderr pipe failed"});
            return res;
        }
        set_cloexec(out_pipe[0]);
        set_cloexec(err_pipe[0]);
    }

    std::vector<int> keep_fds = res.plan.dial_fds;
    for (int pfd : spec.preserve_fds) { if (pfd >= 3) keep_fds.push_back(pfd); }
    keep_fds.push_back(fail_pipe[1]);
    std::sort(keep_fds.begin(), keep_fds.end());
    keep_fds.erase(std::unique(keep_fds.begin(), keep_fds.end()), keep_fds.end());

    if (observer != nullptr) observer->on_step(WallStep::spawn, &res.plan);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fail_pipe[0]);
        ::close(fail_pipe[1]);
        if (capture_output) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[0]);
            ::close(err_pipe[1]);
        }
        res.plan.refusals.push_back({"os_fork", "fork failed"});
        return res;
    }

    if (pid == 0) {
        struct sigaction sa_pipe{};
        sa_pipe.sa_handler = SIG_DFL;
        sigemptyset(&sa_pipe.sa_mask);
        sa_pipe.sa_flags = 0;
        (void)::sigaction(SIGPIPE, &sa_pipe, nullptr);
        ::close(fail_pipe[0]);
        if (capture_output) {
            ::close(out_pipe[0]);
            ::close(err_pipe[0]);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::dup2(err_pipe[1], STDERR_FILENO);
            if (out_pipe[1] > 2) ::close(out_pipe[1]);
            if (err_pipe[1] > 2) ::close(err_pipe[1]);
        }
        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                ::dup2(devnull, STDIN_FILENO);
                ::close(devnull);
            }
        }
        if (cwd_cstr != nullptr && ::chdir(cwd_cstr) != 0) {
            const char msg[] = "chdir failed in child\n";
            if (::write(fail_pipe[1], msg, sizeof(msg) - 1) < 0) {}
            ::_exit(125);
        }
        for (int dfd : res.plan.dial_fds) {
            const int fl = ::fcntl(dfd, F_GETFD);
            if (fl >= 0) (void)::fcntl(dfd, F_SETFD, fl & ~FD_CLOEXEC);
        }
        for (int pfd : spec.preserve_fds) {
            if (pfd >= 3) {
                const int fl = ::fcntl(pfd, F_GETFD);
                if (fl >= 0) (void)::fcntl(pfd, F_SETFD, fl & ~FD_CLOEXEC);
            }
        }
        set_cloexec(fail_pipe[1]);
        close_inherited_fds_except(keep_fds.data(), keep_fds.size());
        if (!detail::apply_kernel_wall_in_child(res.plan, fail_pipe[1])) {
            ::_exit(125);
        }
        ::execve(bin_cstr, c_argv.data(), c_envp.data());
        const char msg[] = "execve failed in child\n";
        if (::write(fail_pipe[1], msg, sizeof(msg) - 1) < 0) {}
        ::_exit(126);
    }

    ::close(fail_pipe[1]);
    if (capture_output) {
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
    }

    std::string exec_err;
    bool open_fail = true;
    bool open_out = capture_output;
    bool open_err = capture_output;
    while (open_fail || open_out || open_err) {
        struct pollfd fds[3]{};
        nfds_t count = 0;
        int idx_fail = -1, idx_out = -1, idx_err = -1;
        if (open_fail) {
            idx_fail = static_cast<int>(count);
            fds[count++] = {fail_pipe[0], POLLIN, 0};
        }
        if (open_out) {
            idx_out = static_cast<int>(count);
            fds[count++] = {out_pipe[0], POLLIN, 0};
        }
        if (open_err) {
            idx_err = static_cast<int>(count);
            fds[count++] = {err_pipe[0], POLLIN, 0};
        }
        int pr = ::poll(fds, count, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (idx_fail >= 0 && (fds[idx_fail].revents & (POLLIN | POLLHUP | POLLERR))) {
            read_available(fail_pipe[0], exec_err, open_fail);
        }
        if (idx_out >= 0 && (fds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            read_available(out_pipe[0], res.stdout_text, open_out);
        }
        if (idx_err >= 0 && (fds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            read_available(err_pipe[0], res.stderr_text, open_err);
        }
    }
    if (open_fail) ::close(fail_pipe[0]);
    if (open_out) ::close(out_pipe[0]);
    if (open_err) ::close(err_pipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!exec_err.empty()) {
        res.plan.refusals.push_back({"sandbox_failed", exec_err});
        res.launched = false;
    } else {
        res.launched = true;
        if (WIFEXITED(status)) {
            res.exit_code = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            res.signal = WTERMSIG(status);
            res.exit_code = 128 + res.signal;
        }
    }
    if (observer != nullptr) observer->on_step(WallStep::finish, &res.plan);
    return res;
#endif
}

}  // namespace nexus::app::wall
