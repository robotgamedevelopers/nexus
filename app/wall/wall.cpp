#include <algorithm>
// nexus engine, layer A5: public runner and POSIX spawn orchestration (fork, clean FDs, wall setup, wait).
#include "internal.h"

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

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
void close_inherited_fds_except(int keep_fd, const std::vector<int>& preserve_fds) {
    for (int pfd : preserve_fds) {
        if (pfd >= 3) {
            int fl = ::fcntl(pfd, F_GETFD);
            if (fl >= 0) (void)::fcntl(pfd, F_SETFD, fl & ~FD_CLOEXEC);
        }
    }
    rlim_t limit = 1024;
    struct rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 4096) limit = rl.rlim_cur;
    for (int fd = 3; fd < static_cast<int>(limit); ++fd) {
        if (fd == keep_fd) continue;
        if (std::find(preserve_fds.begin(), preserve_fds.end(), fd) != preserve_fds.end()) continue;
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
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
        close_inherited_fds_except(fail_pipe[1], spec.preserve_fds);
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
