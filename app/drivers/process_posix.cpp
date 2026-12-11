#include <cstdio>
#include "process.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers {

#if !defined(_WIN32)
namespace {

struct ExecPipeError {
    std::int32_t stage = 0; // 1 = chdir, 2 = execve
    std::int32_t err = 0;
};
static_assert(std::is_trivially_copyable_v<ExecPipeError>, "ExecPipeError must be trivially copyable for pipe I/O");

// Async-signal-safe helper called in the forked child before _exit().
void write_exec_error_all(int fd, const ExecPipeError& payload) noexcept {
    const auto* ptr = reinterpret_cast<const char*>(&payload);
    std::size_t off = 0;
    while (off < sizeof(ExecPipeError)) {
        const ssize_t n = ::write(fd, ptr + off, sizeof(ExecPipeError) - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

Status read_exec_pipe_status(const std::function<std::int64_t(void* buf, std::size_t n, int& err_out)>& read_fn,
                             std::string_view binary, std::string_view cwd) {
    char raw[sizeof(ExecPipeError)]{};
    std::size_t got = 0;
    while (got < sizeof(ExecPipeError)) {
        int err = 0;
        const std::int64_t n = read_fn(raw + got, sizeof(ExecPipeError) - got, err);
        if (n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0) break;
        if (err == EINTR) continue;
        return Status::failed("read driver exec status pipe failed: errno " + std::to_string(err));
    }
    if (got == 0) return Status::ok();
    if (got < sizeof(ExecPipeError)) {
        return Status::failed("driver exec failed (truncated exec status from child)");
    }
    ExecPipeError payload{};
    std::memcpy(&payload, raw, sizeof(ExecPipeError));
    if (payload.stage == 1) {
        return Status::failed("driver chdir failed for '" + std::string(cwd) + "': errno " +
                              std::to_string(payload.err));
    }
    if (payload.stage == 2) {
        return Status::failed("driver execve failed for '" + std::string(binary) + "': errno " +
                              std::to_string(payload.err));
    }
    return Status::failed("driver exec failed (stage " + std::to_string(payload.stage) + "): errno " +
                          std::to_string(payload.err));
}

std::uint64_t monotonic_now_ms() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

PosixHandleOps default_posix_handle_ops() {
    PosixHandleOps ops;
    ops.write_fn = [](int fd, const void* buf, std::size_t n, int& err_out) -> std::int64_t {
        const ssize_t r = ::write(fd, buf, n);
        err_out = (r < 0) ? errno : 0;
        return static_cast<std::int64_t>(r);
    };
    ops.poll_out_fn = [](int fd, int timeout_ms, short& revents_out, int& err_out) -> int {
        struct pollfd pfd{fd, POLLOUT, 0};
        const int r = ::poll(&pfd, 1, timeout_ms);
        revents_out = pfd.revents;
        err_out = (r < 0) ? errno : 0;
        return r;
    };
    ops.kill_fn = [](std::int64_t pid, int sig, int& err_out) -> int {
        const int r = ::kill(static_cast<pid_t>(pid), sig);
        err_out = (r < 0) ? errno : 0;
        return r;
    };
    ops.waitpid_fn = [](std::int64_t pid, int* status_out, int options, int& err_out) -> std::int64_t {
        const pid_t r = ::waitpid(static_cast<pid_t>(pid), status_out, options);
        err_out = (r < 0) ? errno : 0;
        return static_cast<std::int64_t>(r);
    };
    ops.close_fn = [](int fd) -> int { return ::close(fd); };
    ops.now_ms_fn = []() -> std::uint64_t { return monotonic_now_ms(); };
    return ops;
}

PosixHandleOps normalize_test_ops(PosixHandleOps ops) {
    if (!ops.write_fn) {
        ops.write_fn = [](int, const void*, std::size_t, int& err_out) -> std::int64_t {
            err_out = EBADF;
            return -1;
        };
    }
    if (!ops.poll_out_fn) {
        ops.poll_out_fn = [](int, int, short& revents_out, int& err_out) -> int {
            revents_out = 0;
            err_out = 0;
            return 0;
        };
    }
    if (!ops.kill_fn) {
        ops.kill_fn = [](std::int64_t, int, int& err_out) -> int {
            err_out = 0;
            return 0;
        };
    }
    if (!ops.waitpid_fn) {
        ops.waitpid_fn = [](std::int64_t, int*, int, int& err_out) -> std::int64_t {
            err_out = 0;
            return 0;
        };
    }
    if (!ops.close_fn) {
        ops.close_fn = [](int) -> int { return 0; };
    }
    if (!ops.now_ms_fn) {
        ops.now_ms_fn = []() -> std::uint64_t { return 0; };
    }
    return ops;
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
    PosixHandle(pid_t pid, int in_fd, int out_fd, std::uint64_t write_deadline_ms = kDefaultWriteLineDeadlineMs,
                PosixHandleOps ops = default_posix_handle_ops())
        : pid_(pid),
          in_fd_(in_fd),
          out_fd_(out_fd),
          write_deadline_ms_(write_deadline_ms),
          ops_(std::move(ops)),
          reader_(proto::kMaxLineBytes) {}

    ~PosixHandle() override {
        if (in_fd_ >= 0) {
            (void)ops_.close_fn(in_fd_);
            in_fd_ = -1;
        }
        if (out_fd_ >= 0) {
            (void)ops_.close_fn(out_fd_);
            out_fd_ = -1;
        }
        if (pid_ > 0 && !detached_) {
            // Signal the process group even if the root process was already reaped, so grandchildren
            // (subagents, shells, MCP servers) in -pid_ are never orphaned (drivers.md M8).
            signal_process_group(SIGKILL);
            if (!reaped_) {
                int st = 0;
                int err = 0;
                while (ops_.waitpid_fn(static_cast<std::int64_t>(pid_), &st, 0, err) < 0 && err == EINTR) {}
                reaped_ = true;
            }
        }
    }

    Status write_line(std::string_view line) override {
        if (Status sig_st = ignore_sigpipe_once(); !sig_st.is_ok()) return sig_st;
        if (in_fd_ < 0) return Status::failed("driver stdin closed");
        if (line.size() > proto::kMaxWriteLineBytes) return Status::refused("line exceeds kMaxWriteLineBytes");
        std::string framed(line);
        framed.push_back('\n');

        const std::uint64_t start_ms = ops_.now_ms_fn();
        const std::uint64_t deadline_ms =
            (std::numeric_limits<std::uint64_t>::max() - start_ms < write_deadline_ms_)
                ? std::numeric_limits<std::uint64_t>::max()
                : (start_ms + write_deadline_ms_);

        std::size_t off = 0;
        auto close_stdin_if_partial = [&]() {
            if (off > 0 && in_fd_ >= 0) {
                (void)ops_.close_fn(in_fd_);
                in_fd_ = -1;
            }
        };
        auto fail_timeout = [&]() {
            close_stdin_if_partial();
            return Status::failed("write to driver stdin timed out after " + std::to_string(write_deadline_ms_) +
                                  " ms");
        };

        while (off < framed.size()) {
            int err = 0;
            const std::int64_t n = ops_.write_fn(in_fd_, framed.data() + off, framed.size() - off, err);
            if (n > 0) {
                off += static_cast<std::size_t>(n);
                continue;
            }
            if (n == 0) {
                close_stdin_if_partial();
                return Status::failed("write to driver stdin made no progress");
            }
            if (err == EINTR) {
                if (ops_.now_ms_fn() >= deadline_ms) return fail_timeout();
                continue;
            }
            if (err == EPIPE) {
                (void)ops_.close_fn(in_fd_);
                in_fd_ = -1;
                return Status::failed("write to driver stdin failed: EPIPE (driver exited)");
            }
            if (err == EAGAIN || err == EWOULDBLOCK) {
                const std::uint64_t now = ops_.now_ms_fn();
                if (now >= deadline_ms) return fail_timeout();
                const std::uint64_t remaining = deadline_ms - now;
                const int wait_ms = static_cast<int>(std::min<std::uint64_t>(remaining, 100));
                short revents = 0;
                int poll_err = 0;
                const int pr = ops_.poll_out_fn(in_fd_, wait_ms, revents, poll_err);
                if (pr < 0) {
                    if (poll_err == EINTR) {
                        if (ops_.now_ms_fn() >= deadline_ms) return fail_timeout();
                        continue;
                    }
                    close_stdin_if_partial();
                    return Status::failed("poll driver stdin failed: errno " + std::to_string(poll_err));
                }
                if (pr > 0 && (revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    (void)ops_.close_fn(in_fd_);
                    in_fd_ = -1;
                    return Status::failed("write to driver stdin failed: EPIPE (driver exited)");
                }
                if (pr == 0 && ops_.now_ms_fn() >= deadline_ms) return fail_timeout();
                continue;
            }
            close_stdin_if_partial();
            return Status::failed("write to driver stdin failed: errno " + std::to_string(err));
        }
        return Status::ok();
    }

    Status close_stdin() override {
        if (in_fd_ >= 0) {
            (void)ops_.close_fn(in_fd_);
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
                (void)ops_.close_fn(out_fd_);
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
            int err = 0;
            const std::int64_t r = ops_.waitpid_fn(static_cast<std::int64_t>(pid_), &st, WNOHANG, err);
            if (r == static_cast<std::int64_t>(pid_)) {
                reaped_ = true;
                if (WIFEXITED(st)) exit_status_ = WEXITSTATUS(st);
                else if (WIFSIGNALED(st)) exit_signal_ = WTERMSIG(st);
            }
        }
        return ProcessExit{reaped_, exit_status_, exit_signal_};
    }

    Status terminate(bool force) override {
        // Signal the process group even after root reaping so grandchildren are not orphaned (drivers.md M8).
        signal_process_group(force ? SIGKILL : SIGTERM);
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
        detached_ = true;
        pid_ = -1;
        in_fd_ = -1;
        out_fd_ = -1;
        reaped_ = true;
        return Status::ok();
    }

private:
    void signal_process_group(int sig) {
        if (pid_ <= 0 || detached_ || pgid_gone_) return;
        int err = 0;
        if (ops_.kill_fn(-static_cast<std::int64_t>(pid_), sig, err) != 0 && err == ESRCH) {
            // Once the entire process group is empty, never signal -pid_ again (guards against PGID reuse).
            pgid_gone_ = true;
        }
    }

    pid_t pid_ = -1;
    int in_fd_ = -1;
    int out_fd_ = -1;
    std::uint64_t write_deadline_ms_ = kDefaultWriteLineDeadlineMs;
    PosixHandleOps ops_;
    bool reaped_ = false;
    bool detached_ = false;
    bool pgid_gone_ = false;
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

        int in_pipe[2]{-1, -1};
        int out_pipe[2]{-1, -1};
        int exec_pipe[2]{-1, -1};
        if (::pipe(in_pipe) != 0) return Status::failed("stdin pipe failed");
        if (::pipe(out_pipe) != 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            return Status::failed("stdout pipe failed");
        }
        if (::pipe(exec_pipe) != 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            return Status::failed("exec status pipe failed");
        }
        (void)::fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(exec_pipe[0], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(exec_pipe[1], F_SETFD, FD_CLOEXEC);

        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            ::close(exec_pipe[0]); ::close(exec_pipe[1]);
            return Status::failed("fork failed");
        }
        if (pid == 0) {
            (void)::signal(SIGPIPE, SIG_DFL);
            (void)::setpgid(0, 0);
            ::close(exec_pipe[0]);
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            if (!spec.cwd.empty()) {
                if (::chdir(spec.cwd.c_str()) != 0) {
                    const ExecPipeError e{1, errno != 0 ? errno : EIO};
                    write_exec_error_all(exec_pipe[1], e);
                    ::close(exec_pipe[1]);
                    ::_exit(126);
                }
            }
            for (int pfd : preserve_fds) {
                if (pfd >= 3 && pfd != exec_pipe[1]) {
                    const int flags = ::fcntl(pfd, F_GETFD);
                    if (flags >= 0) (void)::fcntl(pfd, F_SETFD, flags & ~FD_CLOEXEC);
                }
            }
            // Strictly execve with the explicit scrubbed environment; never fall back to execvp/PATH.
            ::execve(argv[0], argv.data(), envp.data());
            const ExecPipeError e{2, errno != 0 ? errno : ENOENT};
            write_exec_error_all(exec_pipe[1], e);
            ::close(exec_pipe[1]);
            ::_exit(127);
        }
        // Eliminate parent/child setpgid race before any subsequent kill(-pid, ...).
        (void)::setpgid(pid, pid);
        ::close(in_pipe[0]);
        ::close(out_pipe[1]);
        ::close(exec_pipe[1]);

        // Synchronously observe chdir/execve failure via the FD_CLOEXEC status pipe (fable-whole.md H12).
        const Status exec_st = read_exec_pipe_status(
            [fd = exec_pipe[0]](void* buf, std::size_t n, int& err_out) -> std::int64_t {
                const ssize_t r = ::read(fd, buf, n);
                err_out = (r < 0) ? errno : 0;
                return static_cast<std::int64_t>(r);
            },
            spec.argv[0], spec.cwd);
        ::close(exec_pipe[0]);
        if (!exec_st.is_ok()) {
            ::close(in_pipe[1]);
            ::close(out_pipe[0]);
            int st = 0;
            while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            return exec_st;
        }

        (void)::fcntl(in_pipe[1], F_SETFL, ::fcntl(in_pipe[1], F_GETFL) | O_NONBLOCK);
        (void)::fcntl(out_pipe[0], F_SETFL, ::fcntl(out_pipe[0], F_GETFL) | O_NONBLOCK);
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

std::unique_ptr<ProcessHandle> make_posix_handle_for_test(std::int64_t pid, int in_fd, int out_fd,
                                                          std::uint64_t write_deadline_ms,
                                                          PosixHandleOps ops) {
    return std::make_unique<PosixHandle>(static_cast<pid_t>(pid), in_fd, out_fd, write_deadline_ms,
                                         normalize_test_ops(std::move(ops)));
}

Status read_posix_exec_pipe_for_test(
    const std::function<std::int64_t(void* buf, std::size_t n, int& err_out)>& read_fn,
    std::string_view binary, std::string_view cwd) {
    return read_exec_pipe_status(read_fn, binary, cwd);
}
#else
std::unique_ptr<ProcessHost> make_posix_process_host() {
    return nullptr;
}
#endif

} // namespace nexus::app::drivers
