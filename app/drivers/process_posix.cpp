#include <cstdio>
#include "process.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace nexus::app::drivers {

#if !defined(_WIN32)
namespace {

bool make_cloexec_pipe(int fds[2]) {
#if defined(__linux__)
    return ::pipe2(fds, O_CLOEXEC) == 0;
#else
    if (::pipe(fds) != 0) return false;
    if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 || ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        fds[0] = -1;
        fds[1] = -1;
        return false;
    }
    return true;
#endif
}

bool is_kept_fd(int fd, const int* sorted_keep, std::size_t keep_count) {
    for (std::size_t i = 0; i < keep_count; ++i) {
        if (sorted_keep[i] == fd) return true;
        if (sorted_keep[i] > fd) return false;
    }
    return false;
}

// Async-signal-safe fd sweep called in the forked child before execve (both macOS sandbox-exec and Linux).
// Closes every inherited fd >= 3 not in sorted_keep so no server or sibling-session fd can cross into a child.
void close_inherited_fds_except(const int* sorted_keep, std::size_t keep_count) {
#if defined(__linux__) && defined(__NR_close_range)
    {
        bool ok = true;
        unsigned int cur = 3u;
        for (std::size_t i = 0; i < keep_count; ++i) {
            const int k = sorted_keep[i];
            if (k < 3) continue;
            const unsigned int uk = static_cast<unsigned int>(k);
            if (uk > cur) {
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

Status ignore_sigpipe_once() {
    static std::once_flag flag;
    static int saved_errno = 0;
    std::call_once(flag, []() {
        struct sigaction sa{};
        sa.sa_handler = SIG_IGN;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        if (::sigaction(SIGPIPE, &sa, nullptr) != 0) {
            saved_errno = errno != 0 ? errno : EIO;
        }
    });
    if (saved_errno != 0) {
        return Status::failed("sigaction(SIGPIPE, SIG_IGN) failed: errno " + std::to_string(saved_errno));
    }
    return Status::ok();
}

class PosixHandle final : public ProcessHandle {
public:
    PosixHandle(pid_t pid, int in_fd, int out_fd)
        : pid_(pid), in_fd_(in_fd), out_fd_(out_fd), reader_(proto::kMaxLineBytes) {}

    ~PosixHandle() override {
        if (in_fd_ >= 0) ::close(in_fd_);
        if (out_fd_ >= 0) ::close(out_fd_);
        if (pid_ > 0 && !reaped_) {
            ::kill(-pid_, SIGKILL);
            int st = 0;
            (void)::waitpid(pid_, &st, 0);
            reaped_ = true;
        }
    }

    Status write_line(std::string_view line) override {
        if (Status sig_st = ignore_sigpipe_once(); !sig_st.is_ok()) return sig_st;
        if (in_fd_ < 0) return Status::failed("driver stdin closed");
        if (line.size() > proto::kMaxWriteLineBytes) return Status::refused("line exceeds kMaxWriteLineBytes");
        std::string framed(line);
        framed.push_back('\n');
        std::size_t off = 0;
        while (off < framed.size()) {
            const ssize_t n = ::write(in_fd_, framed.data() + off, framed.size() - off);
            if (n < 0) {
                const int err = errno;
                if (err == EINTR) continue;
                if (err == EPIPE) {
                    ::close(in_fd_);
                    in_fd_ = -1;
                    return Status::failed("write to driver stdin failed: EPIPE (driver exited)");
                }
                if (err == EAGAIN || err == EWOULDBLOCK) {
                    struct pollfd pfd{in_fd_, POLLOUT, 0};
                    (void)::poll(&pfd, 1, 100);
                    if (pfd.revents & (POLLERR | POLLHUP)) {
                        ::close(in_fd_);
                        in_fd_ = -1;
                        return Status::failed("write to driver stdin failed: EPIPE (driver exited)");
                    }
                    continue;
                }
                return Status::failed("write to driver stdin failed: errno " + std::to_string(err));
            }
            off += static_cast<std::size_t>(n);
        }
        return Status::ok();
    }

    Status close_stdin() override {
        if (in_fd_ >= 0) {
            ::close(in_fd_);
            in_fd_ = -1;
        }
        return Status::ok();
    }

    Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) override {
        lines_out.clear();
        eof_out = false;
        if (out_fd_ < 0) {
            eof_out = true;
            return Status::ok();
        }
        struct pollfd pfd{out_fd_, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) return Status::ok();
            return Status::failed("poll driver stdout failed: errno " + std::to_string(errno));
        }
        if (pr == 0) return Status::ok();
        char buf[16384];
        for (;;) {
            const ssize_t n = ::read(out_fd_, buf, sizeof(buf));
            if (n > 0) {
                std::vector<std::string> chunk_lines;
                Status fs = reader_.feed(std::string_view(buf, static_cast<std::size_t>(n)), chunk_lines);
                lines_out.insert(lines_out.end(), std::make_move_iterator(chunk_lines.begin()),
                                 std::make_move_iterator(chunk_lines.end()));
                if (!fs.is_ok()) {
                    std::fprintf(stderr, "nexus drivers: discarded oversized stdout line (%s)\n",
                                 fs.message().c_str());
                }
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
            return Status::failed("read driver stdout failed: errno " + std::to_string(errno));
        }
        return Status::ok();
    }

    ProcessExit poll_exit() override {
        if (pid_ <= 0) return {};
        if (!reaped_) {
            int st = 0;
            const pid_t r = ::waitpid(pid_, &st, WNOHANG);
            if (r == pid_) {
                reaped_ = true;
                if (WIFEXITED(st)) exit_status_ = WEXITSTATUS(st);
                else if (WIFSIGNALED(st)) exit_signal_ = WTERMSIG(st);
            }
        }
        return ProcessExit{reaped_, exit_status_, exit_signal_};
    }

    Status terminate(bool force) override {
        if (pid_ > 0 && !reaped_) {
            const int sig = force ? SIGKILL : SIGTERM;
            (void)::kill(-pid_, sig);
        }
        return Status::ok();
    }

    std::int64_t pid() const override { return static_cast<std::int64_t>(pid_); }
    std::size_t take_dropped_oversized_lines() override {
        const std::size_t total = reader_.dropped_oversized_lines();
        const std::size_t delta = total - reported_dropped_;
        reported_dropped_ = total;
        return delta;
    }

    Status detach_for_handover(HandoverProcessState& out) override {
        if (pid_ <= 0 || reaped_) return Status::refused("cannot detach non-running POSIX driver");
        out.pid = static_cast<std::int64_t>(pid_);
        out.stdin_fd = in_fd_;
        out.stdout_fd = out_fd_;
        out.stderr_fd = -1;
        pid_ = -1;
        in_fd_ = -1;
        out_fd_ = -1;
        reaped_ = true;
        return Status::ok();
    }

private:
    pid_t pid_ = -1;
    int in_fd_ = -1;
    int out_fd_ = -1;
    bool reaped_ = false;
    std::optional<int> exit_status_;
    std::optional<int> exit_signal_;
    proto::LineReader reader_;
    std::size_t reported_dropped_ = 0;
};

bool is_forbidden_child_env_var(std::string_view key) noexcept {
    auto ci_eq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
            const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
            if (ca != cb) return false;
        }
        return true;
    };
    auto ci_pfx = [&](std::string_view pfx) {
        return key.size() >= pfx.size() && ci_eq(key.substr(0, pfx.size()), pfx);
    };
    return ci_eq(key, "SSH_AUTH_SOCK") || ci_eq(key, "SSH_AGENT_PID") ||
           ci_pfx("LD_") || ci_pfx("DYLD_");
}

class PosixProcessHost final : public ProcessHost {
public:
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        out.reset();
        if (Status sig_st = ignore_sigpipe_once(); !sig_st.is_ok()) return sig_st;
        if (spec.argv.empty()) return Status::refused("empty launch argv");
        if (spec.argv[0].empty() || spec.argv[0][0] != '/') {
            return Status::refused("executable path must be absolute: " + spec.argv[0]);
        }

        // Build argv and scrubbed envp before fork() (async-signal-safe; never inherits parent environ).
        std::vector<std::string> env_strs;
        env_strs.reserve(spec.env.size());
        for (const auto& [k, v] : spec.env) {
            if (is_forbidden_child_env_var(k)) continue;
            env_strs.push_back(k + "=" + v);
        }
        std::vector<char*> envp;
        envp.reserve(env_strs.size() + 1);
        for (auto& s : env_strs) envp.push_back(s.data());
        envp.push_back(nullptr);

        std::vector<std::string> argv_strs = spec.argv;
        std::vector<char*> argv;
        argv.reserve(argv_strs.size() + 1);
        for (auto& s : argv_strs) argv.push_back(s.data());
        argv.push_back(nullptr);

        // Pre-sort and deduplicate kept fds before fork() so the child stays strictly async-signal-safe.
        std::vector<int> keep_fds;
        keep_fds.reserve(preserve_fds.size());
        for (int pfd : preserve_fds) {
            if (pfd >= 3) keep_fds.push_back(pfd);
        }
        std::sort(keep_fds.begin(), keep_fds.end());
        keep_fds.erase(std::unique(keep_fds.begin(), keep_fds.end()), keep_fds.end());

        int in_pipe[2]{-1, -1};
        int out_pipe[2]{-1, -1};
        if (!make_cloexec_pipe(in_pipe)) return Status::failed("stdin pipe failed");
        if (!make_cloexec_pipe(out_pipe)) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            return Status::failed("stdout pipe failed");
        }
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            return Status::failed("fork failed");
        }
        if (pid == 0) {
            (void)::signal(SIGPIPE, SIG_DFL);
            (void)::setpgid(0, 0);
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            if (!spec.cwd.empty()) {
                if (::chdir(spec.cwd.c_str()) != 0) ::_exit(126);
            }
            for (std::size_t i = 0; i < keep_fds.size(); ++i) {
                const int pfd = keep_fds[i];
                const int flags = ::fcntl(pfd, F_GETFD);
                if (flags >= 0) (void)::fcntl(pfd, F_SETFD, flags & ~FD_CLOEXEC);
            }
            close_inherited_fds_except(keep_fds.data(), keep_fds.size());
            // Strictly execve with the explicit scrubbed environment; never fall back to execvp/PATH.
            ::execve(argv[0], argv.data(), envp.data());
            ::_exit(127);
        }
        ::close(in_pipe[0]);
        ::close(out_pipe[1]);
        (void)::fcntl(in_pipe[1], F_SETFL, ::fcntl(in_pipe[1], F_GETFL) | O_NONBLOCK);
        (void)::fcntl(out_pipe[0], F_SETFL, ::fcntl(out_pipe[0], F_GETFL) | O_NONBLOCK);
        (void)::fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
        out = std::make_unique<PosixHandle>(pid, in_pipe[1], out_pipe[0]);
        return Status::ok();
    }

    Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) override {
        out.reset();
        if (state.pid <= 0 || state.stdout_fd < 0) {
            return Status::refused("invalid HandoverProcessState for POSIX driver adoption");
        }
        if (::kill(static_cast<pid_t>(state.pid), 0) != 0 && errno == ESRCH) {
            return Status::not_found("held driver process no longer exists");
        }
        if (state.stdin_fd >= 0) {
            (void)::fcntl(state.stdin_fd, F_SETFL, ::fcntl(state.stdin_fd, F_GETFL) | O_NONBLOCK);
            (void)::fcntl(state.stdin_fd, F_SETFD, FD_CLOEXEC);
        }
        (void)::fcntl(state.stdout_fd, F_SETFL, ::fcntl(state.stdout_fd, F_GETFL) | O_NONBLOCK);
        (void)::fcntl(state.stdout_fd, F_SETFD, FD_CLOEXEC);
        out = std::make_unique<PosixHandle>(static_cast<pid_t>(state.pid), state.stdin_fd, state.stdout_fd);
        return Status::ok();
    }
};

} // namespace

std::unique_ptr<ProcessHost> make_os_process_host() {
    return std::make_unique<PosixProcessHost>();
}

std::unique_ptr<ProcessHost> make_posix_process_host() {
    return make_os_process_host();
}
#else
std::unique_ptr<ProcessHost> make_posix_process_host() {
    return nullptr;
}
#endif

} // namespace nexus::app::drivers
