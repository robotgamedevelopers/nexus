#include <cstdio>
#include "process.h"

#include <algorithm>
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

int child_wait_error(pid_t pid) {
    siginfo_t info{};
    int result;
    do {
        result = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
    } while (result < 0 && errno == EINTR);
    return result == 0 ? 0 : errno;
}

class PosixHandle final : public ProcessHandle {
public:
    PosixHandle(pid_t pid, int in_fd, int out_fd)
        : pid_(pid), in_fd_(in_fd), out_fd_(out_fd), reader_(proto::kMaxLineBytes) {}

    ~PosixHandle() override {
        if (in_fd_ >= 0) ::close(in_fd_);
        if (out_fd_ >= 0) ::close(out_fd_);
        if (pid_ > 0 && !reaped_ && child_wait_error(pid_) == 0) {
            signal_group(SIGKILL);
            int st = 0;
            while (::waitpid(pid_, &st, 0) < 0 && errno == EINTR) {}
            reaped_ = true;
        }
    }

    Status write_line(std::string_view line) override {
        if (Status sig_st = ignore_sigpipe_once(); !sig_st.is_ok()) return sig_st;
        if (in_fd_ < 0 || stdin_closing_) return Status::failed("driver stdin closed");
        if (line.size() > proto::kMaxWriteLineBytes) return Status::refused("line exceeds kMaxWriteLineBytes");
        const std::size_t pending = pending_input_.size() - input_offset_;
        constexpr std::size_t max_pending = 2 * (proto::kMaxWriteLineBytes + 1);
        if (line.size() + 1 > max_pending - pending) return Status::refused("driver stdin queue full");
        if (input_offset_ != 0 &&
            (input_offset_ >= pending || line.size() + 1 > max_pending - pending_input_.size())) {
            pending_input_.erase(0, input_offset_);
            input_offset_ = 0;
        }
        pending_input_.append(line);
        pending_input_.push_back('\n');
        return flush_stdin();
    }

    Status close_stdin() override {
        stdin_closing_ = true;
        return flush_stdin();
    }

    Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) override {
        lines_out.clear();
        eof_out = false;
        read_slice_full_ = false;
        if (!pending_input_.empty()) {
            Status ws = flush_stdin();
            if (!ws.is_ok()) return ws;
        }
        if (out_fd_ < 0) {
            eof_out = true;
            return Status::ok();
        }
        if (timeout_ms != 0) {
            struct pollfd pfd{out_fd_, POLLIN, 0};
            const int pr = ::poll(&pfd, 1, timeout_ms);
            if (pr < 0) {
                if (errno == EINTR) return Status::ok();
                return Status::failed("poll driver stdout failed: errno " + std::to_string(errno));
            }
            if (pr == 0) return Status::ok();
        }
        char buf[16384];
        unsigned attempts = 0;
        for (;;) {
            if (timeout_ms == 0 && attempts++ == kReadChunksPerTick) {
                read_slice_full_ = true;
                break;
            }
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

    bool read_slice_full() const override { return read_slice_full_; }

    ProcessExit poll_exit() override {
        if (pid_ <= 0) return {};
        if (!reaped_) {
            int st = 0;
            pid_t r;
            do {
                r = ::waitpid(pid_, &st, WNOHANG);
            } while (r < 0 && errno == EINTR);
            if (r == pid_) {
                reaped_ = true;
                if (WIFEXITED(st)) exit_status_ = WEXITSTATUS(st);
                else if (WIFSIGNALED(st)) exit_signal_ = WTERMSIG(st);
            } else if (r < 0 && errno == ECHILD) {
                reaped_ = true;
            }
        }
        return ProcessExit{reaped_, exit_status_, exit_signal_};
    }

    Status terminate(bool force) override {
        if (pid_ <= 0) return Status::ok();
        if (!reaped_) {
            const int err = child_wait_error(pid_);
            if (err == ECHILD) {
                reaped_ = true;
            } else if (err != 0) {
                return Status::failed("waitid before terminating POSIX driver failed: errno " + std::to_string(err));
            }
        }
        /* The root may already have been reaped. The group is still signaled, so a child it spawned does not survive. */
        signal_group(force ? SIGKILL : SIGTERM);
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
        if (!pending_input_.empty()) return Status::refused("cannot detach POSIX driver with pending stdin");
        if (out_fd_ < 0) return Status::refused("cannot detach POSIX driver with closed stdout");
        if (out.held_process && *out.held_process)
            return Status::refused("handover state already holds a POSIX driver");
        if (!out.held_process) out.held_process = std::make_shared<std::unique_ptr<ProcessHandle>>();
        auto held = std::make_unique<PosixHandle>(pid_, in_fd_, out_fd_);
        held->reader_ = std::move(reader_);
        held->reported_dropped_ = reported_dropped_;
        held->stdin_closing_ = stdin_closing_;
        *out.held_process = std::move(held);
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
    void signal_group(int sig) const {
        if (::kill(-pid_, sig) != 0 && errno == ESRCH) (void)::kill(pid_, sig);
    }

    Status flush_stdin() {
        if (!pending_input_.empty()) {
            // One nonblocking write per call. An unfinished frame stays ahead of all later frames.
            const ssize_t n = ::write(in_fd_, pending_input_.data() + input_offset_,
                                      pending_input_.size() - input_offset_);
            if (n < 0) {
                const int err = errno;
                if (err == EINTR || err == EAGAIN || err == EWOULDBLOCK) return Status::ok();
                ::close(in_fd_);
                in_fd_ = -1;
                std::string().swap(pending_input_);
                input_offset_ = 0;
                if (err == EPIPE) return Status::failed("write to driver stdin failed: EPIPE (driver exited)");
                return Status::failed("write to driver stdin failed: errno " + std::to_string(err));
            }
            input_offset_ += static_cast<std::size_t>(n);
            if (input_offset_ < pending_input_.size()) return Status::ok();
            std::string().swap(pending_input_);
            input_offset_ = 0;
        }
        if (stdin_closing_ && in_fd_ >= 0) {
            ::close(in_fd_);
            in_fd_ = -1;
        }
        return Status::ok();
    }

    pid_t pid_ = -1;
    int in_fd_ = -1;
    int out_fd_ = -1;
    bool read_slice_full_ = false;
    bool stdin_closing_ = false;
    std::string pending_input_;
    std::size_t input_offset_ = 0;
    bool reaped_ = false;
    std::optional<int> exit_status_;
    std::optional<int> exit_signal_;
    proto::LineReader reader_;
    std::size_t reported_dropped_ = 0;
};

Status set_nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return Status::failed("set driver pipe nonblocking failed: errno " + std::to_string(errno));
    }
    return Status::ok();
}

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
        if (::pipe(in_pipe) != 0) return Status::failed("stdin pipe failed");
        if (::pipe(out_pipe) != 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            return Status::failed("stdout pipe failed");
        }
        Status nonblocking = set_nonblocking(in_pipe[1]);
        if (nonblocking.is_ok()) nonblocking = set_nonblocking(out_pipe[0]);
        if (!nonblocking.is_ok()) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            return nonblocking;
        }
        int group_ready[2]{-1, -1};
        if (::pipe(group_ready) != 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            return Status::failed("process group readiness pipe failed");
        }
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            ::close(group_ready[0]); ::close(group_ready[1]);
            return Status::failed("fork failed");
        }
        if (pid == 0) {
            ::close(group_ready[0]);
            if (::setpgid(0, 0) != 0) ::_exit(126);
            // Acknowledge before exec so the parent can also track short-lived drivers.
            const char ready = 1;
            ssize_t written;
            do {
                written = ::write(group_ready[1], &ready, 1);
            } while (written < 0 && errno == EINTR);
            if (written != 1) ::_exit(126);
            ::close(group_ready[1]);
            (void)::signal(SIGPIPE, SIG_DFL);
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            if (!spec.cwd.empty()) {
                if (::chdir(spec.cwd.c_str()) != 0) ::_exit(126);
            }
            for (int pfd : preserve_fds) {
                if (pfd >= 3) {
                    const int flags = ::fcntl(pfd, F_GETFD);
                    if (flags >= 0) (void)::fcntl(pfd, F_SETFD, flags & ~FD_CLOEXEC);
                }
            }
            // Strictly execve with the explicit scrubbed environment; never fall back to execvp/PATH.
            ::execve(argv[0], argv.data(), envp.data());
            ::_exit(127);
        }
        ::close(in_pipe[0]);
        ::close(out_pipe[1]);
        ::close(group_ready[1]);
        char ready = 0;
        ssize_t received;
        do {
            received = ::read(group_ready[0], &ready, 1);
        } while (received < 0 && errno == EINTR);
        ::close(group_ready[0]);
        if (received != 1 || ready != 1) {
            ::close(in_pipe[1]);
            ::close(out_pipe[0]);
            if (child_wait_error(pid) == 0) {
                if (::kill(-pid, SIGKILL) != 0 && errno == ESRCH) (void)::kill(pid, SIGKILL);
            }
            while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
            return Status::failed("POSIX driver did not establish its process group");
        }
        (void)::fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
        out = std::make_unique<PosixHandle>(pid, in_pipe[1], out_pipe[0]);
        return Status::ok();
    }

    Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) override {
        if (!state.held_process || !*state.held_process) {
            return Status::refused("POSIX driver handover is missing or already adopted");
        }
        // A held process can originate in a different loaded application module.
        const auto pid = (*state.held_process)->pid();
        if (pid <= 0 || pid > std::numeric_limits<pid_t>::max() || pid != state.pid) {
            return Status::refused("POSIX driver handover PID does not match its held process");
        }
        const int err = child_wait_error(static_cast<pid_t>(pid));
        if (err == ECHILD) return Status::refused("POSIX driver handover is no longer a child");
        if (err != 0) return Status::failed("waitid before adopting POSIX driver failed: errno " + std::to_string(err));
        out = std::move(*state.held_process);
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
