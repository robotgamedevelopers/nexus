#include <cstdio>
#include "child_process.h"
#include "grok_batch.h"
#include "process_group.h"
#include "stderr_tail.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <chrono>
#include <future>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include "spawn_posix.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc.h>
#include <sys/proc_info.h>
#endif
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

std::atomic<int (*)(pid_t, int)> g_kill{nullptr};

// Every signal to a driver or its group goes through here (set_kill_for_test). `target` is -pid for the group.
int send_signal(pid_t target, int sig) {
    if (const auto stand_in = g_kill.load()) return stand_in(target, sig);
    return ::kill(target, sig);
}

ChildLook look_at_child(pid_t pid) {
    siginfo_t info{};
    int result;
    do {
        result = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
    } while (result < 0 && errno == EINTR);
    if (result < 0) return errno == ECHILD ? ChildLook::NotOurs : ChildLook::Running;
    return info.si_pid == pid ? ChildLook::Exited : ChildLook::Running;
}

// waitpid has no timeout. After SIGKILL, reap once with WNOHANG. A child that has not
// exited is remembered so a later poll_exit can reap it. The destructor must not block.
struct UnreapedChildren {
    std::mutex mu;
    std::vector<pid_t> pids;
    // Pids already reported after a close drain. One line each, not one per later sweep.
    std::vector<pid_t> told;
};

UnreapedChildren& unreaped_children() {
    static UnreapedChildren slot;
    return slot;
}

bool reap_pid_nonblocking(pid_t pid) {
    if (pid <= 0) return true;
    pid_t got;
    do {
        got = ::waitpid(pid, nullptr, WNOHANG);
    } while (got < 0 && errno == EINTR);
    return got == pid || (got < 0 && errno == ECHILD);
}

void remember_unreaped_child(pid_t pid) noexcept {
    if (pid <= 0) return;
    try {
        auto& slot = unreaped_children();
        std::lock_guard<std::mutex> lock(slot.mu);
        for (pid_t have : slot.pids) {
            if (have == pid) return;
        }
        slot.pids.push_back(pid);
    } catch (...) {
        // ~PosixHandle is noexcept. Losing the note is a leaked zombie, not a thrown destructor.
    }
}

void reap_remembered_children() noexcept {
    try {
        auto& slot = unreaped_children();
        std::lock_guard<std::mutex> lock(slot.mu);
        if (slot.pids.empty()) return;
        std::vector<pid_t> kept;
        kept.reserve(slot.pids.size());
        for (pid_t pid : slot.pids) {
            if (!reap_pid_nonblocking(pid)) kept.push_back(pid);
        }
        slot.pids.swap(kept);
    } catch (...) {
        // Leave the list for the next poll_exit. A lock or allocation failure must not escape.
    }
}

// SIGKILL has already been sent. Wait, bounded, until those children can be reaped.
// poll with no fds is the wait; there is no sleep and no spin. Close only: spawn does not call this.
void log_unreaped_after_close() noexcept {
    try {
        std::vector<pid_t> fresh;
        {
            auto& slot = unreaped_children();
            std::lock_guard<std::mutex> lock(slot.mu);
            for (pid_t pid : slot.pids) {
                bool told = false;
                for (pid_t already : slot.told) {
                    if (already == pid) {
                        told = true;
                        break;
                    }
                }
                if (!told) {
                    fresh.push_back(pid);
                    slot.told.push_back(pid);
                }
            }
        }
        if (fresh.empty()) return;
        // One line. v1 collectStrays says the same: it is collected once it exits, and nothing waits.
        std::fprintf(stderr, "nexus-driver: %zu driver(s) still unreaped after close:", fresh.size());
        for (pid_t pid : fresh) std::fprintf(stderr, " %lld", static_cast<long long>(pid));
        std::fprintf(stderr, "; collected once they exit; nothing waits for it\n");
    } catch (...) {
    }
}

void drain_remembered_children() noexcept {
    constexpr int kBudgetMs = 1000;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kBudgetMs);
    try {
        for (;;) {
            bool pending = false;
            {
                auto& slot = unreaped_children();
                std::lock_guard<std::mutex> lock(slot.mu);
                std::vector<pid_t> kept;
                kept.reserve(slot.pids.size());
                for (pid_t pid : slot.pids) {
                    if (!reap_pid_nonblocking(pid)) kept.push_back(pid);
                }
                slot.pids.swap(kept);
                if (slot.pids.empty()) slot.told.clear();
                pending = !slot.pids.empty();
            }
            if (!pending) return;
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                log_unreaped_after_close();
                return;
            }
            int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (left > 20) left = 20;
            if (left < 1) left = 1;
            ::poll(nullptr, 0, left);
        }
    } catch (...) {
        // The list stays for the next close. A failure here must not escape a destructor.
    }
}

void abandon_child(pid_t pid) noexcept {
    if (pid <= 0) return;
    if (child_wait_error(pid) == 0) {
        if (send_signal(-pid, SIGKILL) != 0 && errno == ESRCH) (void)send_signal(pid, SIGKILL);
    }
    if (!reap_pid_nonblocking(pid)) remember_unreaped_child(pid);
}

class PosixHandle final : public ProcessHandle {
public:
    PosixHandle(pid_t pid, int in_fd, int out_fd, int err_fd)
        : pid_(pid), in_fd_(in_fd), out_fd_(out_fd), err_fd_(err_fd), reader_(proto::kMaxVendorLineBytes),
          err_reader_(kMaxStderrLineBytes) {}

    ~PosixHandle() override {
        if (in_fd_ >= 0) ::close(in_fd_);
        if (out_fd_ >= 0) ::close(out_fd_);
        if (err_fd_ >= 0) ::close(err_fd_);
        if (pid_ > 0 && !reaped_ && child_wait_error(pid_) == 0) {
            signal_group(SIGKILL);
            if (!reap_pid_nonblocking(pid_)) remember_unreaped_child(pid_);
        }
    }

    Status write_line(std::string_view line) override {
        return write_line_with_evidence(line).status;
    }

    ProcessWriteResult write_line_with_evidence(std::string_view line) override {
        if (Status sig_st = ignore_sigpipe_once(); !sig_st.is_ok()) return {std::move(sig_st), true};
        if (in_fd_ < 0 || stdin_closing_) return {Status::failed("driver stdin closed"), true};
        if (line.size() > proto::kMaxWriteLineBytes) return {Status::refused("line exceeds kMaxWriteLineBytes"), true};
        const std::size_t pending = pending_input_.size() - input_offset_;
        constexpr std::size_t max_pending = 2 * (proto::kMaxWriteLineBytes + 1);
        if (line.size() + 1 > max_pending - pending) return {Status::refused("driver stdin queue full"), true};
        // What has been written is dropped once it is at least as long as what waits: each byte is then moved at most once
        // for each one written, however little the harness reads at a time. The buffer is under twice max_pending.
        if (input_offset_ != 0 && input_offset_ >= pending) {
            pending_input_.erase(0, input_offset_);
            input_offset_ = 0;
        }
        pending_input_.append(line);
        pending_input_.push_back('\n');
        // This flush makes a single write. An error transferred none of the just-appended frame, even if
        // the buffer began with older frames. An accepted frame can still be buffered after success.
        Status flushed = flush_stdin();
        const bool definitely_unwritten = !flushed.is_ok();
        const auto buffered_end = pending_input_.empty() ? 0 : stdin_bytes_written_ + pending_input_.size() - input_offset_;
        return {std::move(flushed), definitely_unwritten, buffered_end};
    }

    bool stdin_written_through(std::uint64_t end) const override { return stdin_bytes_written_ >= end; }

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
        // stderr first, and whatever stdout does: a driver that writes only to stderr is read too (row 2.12).
        if (Status es = drain_stderr(); !es.is_ok()) return es;
        if (out_fd_ < 0) {
            eof_out = true;
            return Status::ok();
        }
        if (timeout_ms != 0) {
            // Either pipe wakes the wait; a negative descriptor (stderr at its end) is left out by poll.
            struct pollfd pfds[2] = {{out_fd_, POLLIN, 0}, {err_fd_, POLLIN, 0}};
            const int pr = ::poll(pfds, 2, timeout_ms);
            if (pr < 0) {
                if (errno == EINTR) return Status::ok();
                return Status::failed("poll driver stdout failed: errno " + std::to_string(errno));
            }
            if (pr == 0) return Status::ok();
            if (Status es = drain_stderr(); !es.is_ok()) return es;
        }
        char buf[16384];
        unsigned attempts = 0;
        for (;;) {
            if (attempts++ == kReadChunksPerTick) {
                read_slice_full_ = true;
                break;
            }
            const ssize_t n = ::read(out_fd_, buf, sizeof(buf));
            if (n > 0) {
                // A line that passes kMaxVendorLineBytes is reported by take_oversized_lines and not held; the
                // lines around it come through, and the driver manager decides what it means.
                Status fs = reader_.scan(std::string_view(buf, static_cast<std::size_t>(n)), [&](std::string_view line) {
                    lines_out.emplace_back(line);
                    return Status::ok();
                });
                if (!fs.is_ok()) return fs;
                continue;
            }
            if (n == 0) {
                ::close(out_fd_);
                out_fd_ = -1;
                eof_out = true;
                // A last line with no newline is read, as v1's readline reads it (row 2.18).
                Status fs = reader_.finish([&](std::string_view line) {
                    lines_out.emplace_back(line);
                    return Status::ok();
                });
                if (!fs.is_ok()) return fs;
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
        reap_remembered_children();
        if (pid_ <= 0) return {};
        if (!reaped_) {
            // What is left of a gone driver's group is killed before its exit is collected (v1 Drivers::collect).
            reaped_ = collect_exited_leader([&] { return look_at_child(pid_); }, [&] { signal_group(SIGKILL); }, [&] {
                int st = 0;
                pid_t r;
                do {
                    r = ::waitpid(pid_, &st, WNOHANG);
                } while (r < 0 && errno == EINTR);
                if (r == pid_) {
                    if (WIFEXITED(st)) exit_status_ = WEXITSTATUS(st);
                    else if (WIFSIGNALED(st)) exit_signal_ = WTERMSIG(st);
                }
                return r == pid_ || (r < 0 && errno == ECHILD);
            });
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
        // Collected: its group was killed just before (poll_exit), and the number may be another program's by now.
        if (reaped_) return Status::ok();
        if (signal_group(force ? SIGKILL : SIGTERM) != 0) {
            const int err = errno;
            return Status::failed("signalling POSIX driver failed: errno " + std::to_string(err));
        }
        return Status::ok();
    }

    std::int64_t pid() const override { return static_cast<std::int64_t>(pid_); }
    bool holds_pid() const override { return pid_ > 0 && !reaped_; }
    void take_oversized_lines(std::vector<proto::OversizedLine>& out) override { reader_.take_oversized(out); }
    void finish_stderr() override {
        if (err_fd_ < 0) return;
        int avail = 0;
        if (::ioctl(err_fd_, FIONREAD, &avail) != 0 || avail < 0) avail = 0;
        auto on_line = [&](std::string_view line) {
            err_lines_.emplace_back(line);
            return Status::ok();
        };
        char buf[16384];
        std::size_t left = static_cast<std::size_t>(avail);
        while (left > 0) {
            const ssize_t n = ::read(err_fd_, buf, std::min(left, sizeof(buf)));
            if (n > 0) {
                (void)err_reader_.scan(std::string_view(buf, static_cast<std::size_t>(n)), on_line);
                left -= static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        ::close(err_fd_);
        err_fd_ = -1;
        (void)err_reader_.scan("\n", on_line);
    }
    void take_stderr_lines(std::vector<std::string>& lines_out, std::vector<proto::OversizedLine>& over_out) override {
        for (auto& l : err_lines_) lines_out.push_back(std::move(l));
        err_lines_.clear();
        err_reader_.take_oversized(over_out);
    }

    Status detach_for_handover(HandoverProcessState& out) override {
        if (pid_ <= 0 || reaped_) return Status::refused("cannot detach non-running POSIX driver");
        if (!pending_input_.empty()) return Status::refused("cannot detach POSIX driver with pending stdin");
        if (out_fd_ < 0) return Status::refused("cannot detach POSIX driver with closed stdout");
        if (out.held_process && *out.held_process)
            return Status::refused("handover state already holds a POSIX driver");
        if (!out.held_process) out.held_process = std::make_shared<std::unique_ptr<ProcessHandle>>();
        auto held = std::make_unique<PosixHandle>(pid_, in_fd_, out_fd_, err_fd_);
        held->reader_ = std::move(reader_);
        held->err_reader_ = std::move(err_reader_);
        held->err_lines_ = std::move(err_lines_);
        held->stdin_closing_ = stdin_closing_;
        *out.held_process = std::move(held);
        out.pid = static_cast<std::int64_t>(pid_);
        out.stdin_fd = in_fd_;
        out.stdout_fd = out_fd_;
        out.stderr_fd = err_fd_;
        pid_ = -1;
        in_fd_ = -1;
        out_fd_ = -1;
        err_fd_ = -1;
        reaped_ = true;
        return Status::ok();
    }

private:
    // Reads what stderr holds without waiting, at most kReadChunksPerTick chunks a call (more left: read_slice_full),
    // cut into lines by the stdout reader's splitter with v1's stderr limit. At its end, a last line with no newline is
    // cut off by the newline the end stands for.
    Status drain_stderr() {
        if (err_fd_ < 0) return Status::ok();
        auto on_line = [&](std::string_view line) {
            err_lines_.emplace_back(line);
            return Status::ok();
        };
        char buf[16384];
        for (unsigned chunks = 0;;) {
            if (chunks++ == kReadChunksPerTick) {
                read_slice_full_ = true;
                return Status::ok();
            }
            const ssize_t n = ::read(err_fd_, buf, sizeof(buf));
            if (n > 0) {
                Status fs = err_reader_.scan(std::string_view(buf, static_cast<std::size_t>(n)), on_line);
                if (!fs.is_ok()) return fs;
                continue;
            }
            if (n == 0) {
                ::close(err_fd_);
                err_fd_ = -1;
                return err_reader_.scan("\n", on_line);
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return Status::ok();
            return Status::failed("read driver stderr failed: errno " + std::to_string(errno));
        }
    }

    int signal_group(int sig) const {
        const int result = send_signal(-pid_, sig);
        if (result != 0 && errno == ESRCH) return send_signal(pid_, sig);
        return result;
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
            stdin_bytes_written_ += static_cast<std::uint64_t>(n);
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
    int err_fd_ = -1;
    bool read_slice_full_ = false;
    bool stdin_closing_ = false;
    std::uint64_t stdin_bytes_written_ = 0;
    std::string pending_input_;
    std::size_t input_offset_ = 0;
    bool reaped_ = false;
    std::optional<int> exit_status_;
    std::optional<int> exit_signal_;
    proto::LineReader reader_;
    proto::LineReader err_reader_;
    std::vector<std::string> err_lines_;
};

// The group the calling process leads, for the child between fork and exec: getpgrp is async-signal-safe.
pid_t own_group(pid_t) {
    return ::getpgrp();
}

// The parent's pause between EPERM asks: gives the CPU to the child, whose own setpgid is the cause.
void yield_to_child() {
    (void)::sched_yield();
}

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

// This user's processes: on macOS from libproc, on Linux from /proc/<pid>/stat (v1 src/server/drivers.cpp userProcesses).
// One that ends while it is read is left out, and so is a zombie. A name's bytes outside printable ASCII are shown as '?'.
std::vector<JobRow> user_processes() {
    std::vector<JobRow> rows;
    const auto printable = [](std::string name) {
        for (char& c : name) {
            if (c < 0x20 || c > 0x7e) c = '?';
        }
        return name;
    };
    const uid_t me = ::getuid();
#if defined(__APPLE__)
    std::vector<pid_t> pids(4096);
    for (;;) {
        const int n = ::proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
        if (n < 0) return rows;
        if (static_cast<std::size_t>(n) < pids.size()) {
            pids.resize(static_cast<std::size_t>(n));
            break;
        }
        pids.resize(pids.size() * 2);
    }
    for (const pid_t pid : pids) {
        if (pid <= 1) continue;
        struct proc_bsdinfo info {};
        if (::proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) continue;
        if (info.pbi_uid != me || info.pbi_status == SZOMB) continue;
        rows.push_back(JobRow{pid, static_cast<std::int64_t>(info.pbi_ppid), static_cast<std::int64_t>(info.pbi_pgid),
                               info.pbi_start_tvsec * 1'000'000ull + info.pbi_start_tvusec, printable(info.pbi_comm),
                               false});
    }
#elif defined(__linux__)
    DIR* const dir = ::opendir("/proc");
    if (dir == nullptr) return rows;
    while (const dirent* const e = ::readdir(dir)) {
        const std::string_view name = e->d_name;
        if (name.empty() || name.find_first_not_of("0123456789") != std::string_view::npos) continue;
        const std::string path = "/proc/" + std::string(name) + "/stat";
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st {};
        char buf[1024];
        const ssize_t n = ::fstat(fd, &st) == 0 && st.st_uid == me ? ::read(fd, buf, sizeof buf) : -1;
        ::close(fd);
        if (n <= 0) continue;
        // pid (comm) state ppid pgrp ... starttime (field 22). The name may hold spaces and parentheses.
        const std::string line(buf, static_cast<std::size_t>(n));
        const auto open = line.find('('), close = line.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open) continue;
        std::istringstream rest(line.substr(close + 1));
        std::string state;
        long long ppid = 0, pgrp = 0, skip = 0;
        unsigned long long start = 0;
        rest >> state >> ppid >> pgrp;
        for (int i = 0; i < 16 && rest; ++i) rest >> skip;
        rest >> start;
        if (!rest || state == "Z") continue;
        rows.push_back(JobRow{std::strtoll(line.c_str(), nullptr, 10), ppid, pgrp, start,
                               printable(line.substr(open + 1, close - open - 1)), false});
    }
    ::closedir(dir);
#endif
    return rows;
}

class PosixProcessHost final : public ProcessHost {
public:
    ~PosixProcessHost() override { drain_remembered_children(); }
    void reap_at_close() override { drain_remembered_children(); }

    std::vector<JobRow> processes() override { return user_processes(); }
    int end_left_grok_workers(const std::string& home) override {
        left_workers_.push_back(std::async(std::launch::async, [home, server = static_cast<std::int64_t>(::getpid())] {
            return grok_batch::end_orphaned_workers(home, {}, server);
        }));
        return 0;
    }
    void signal_job_group(std::int64_t pgid, bool force) override {
        if (pgid > 1 && pgid != ::getpgrp()) (void)::killpg(static_cast<pid_t>(pgid), force ? SIGKILL : SIGTERM);
    }
    void signal_job(std::int64_t pid, bool force) override {
        if (pid > 1 && pid != ::getpid()) (void)::kill(static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM);
    }
    void pause_at_close() override { (void)::poll(nullptr, 0, 10); }

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        reap_remembered_children();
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

        std::vector<int> kept;
        for (int fd : preserve_fds) {
            if (fd < 3) continue;
            if (fd == INT_MAX || ::fcntl(fd, F_GETFD) < 0)
                return Status::refused("driver's preserved descriptor is not open: " + std::to_string(fd));
            kept.push_back(fd);
        }
        std::sort(kept.begin(), kept.end());
        kept.erase(std::unique(kept.begin(), kept.end()), kept.end());

        using core::platform::Handle;
        Handle child_in, parent_in, parent_out, child_out, parent_err, child_err;
        if (!posix_spawn_detail::make_pipe(child_in, parent_in)) return Status::failed("stdin pipe failed");
        if (!posix_spawn_detail::make_pipe(parent_out, child_out)) return Status::failed("stdout pipe failed");
        if (!posix_spawn_detail::make_pipe(parent_err, child_err)) return Status::failed("stderr pipe failed");
        for (const Handle* end : {&parent_in, &parent_out, &parent_err})
            if (Status nonblocking = set_nonblocking(static_cast<int>(end->get())); !nonblocking.is_ok()) return nonblocking;

        const int sources[] = {static_cast<int>(child_in.get()), static_cast<int>(child_out.get()),
                               static_cast<int>(child_err.get())};
        const int* const preserved = kept.data();
        const std::size_t preserved_count = kept.size();
        const int descriptor_limit = posix_spawn_detail::open_fd_limit();
        const char* cwd = spec.cwd.empty() ? nullptr : spec.cwd.c_str();
        char* const* const child_argv = argv.data();
        char* const* const child_env = envp.data();
        const pid_t pid = ::fork();
        if (pid < 0) return Status::failed("fork failed");
        if (pid == 0) {
            // Either side's setpgid is enough; process_group.h says which answers mean it is done.
            if (establish_child_group(::getpid(), ::setpgid, own_group) != 0) ::_exit(126);
            (void)::signal(SIGPIPE, SIG_DFL);
            for (int target = STDIN_FILENO; target <= STDERR_FILENO; ++target) {
                while (::dup2(sources[target], target) < 0)
                    if (errno != EINTR) ::_exit(126);
            }
            posix_spawn_detail::close_unlisted(preserved, preserved_count, descriptor_limit);
            for (std::size_t i = 0; i < preserved_count; ++i) {
                const int flags = ::fcntl(preserved[i], F_GETFD);
                if (flags < 0 || ::fcntl(preserved[i], F_SETFD, flags & ~FD_CLOEXEC) < 0) ::_exit(126);
            }
            if (cwd != nullptr && ::chdir(cwd) != 0) ::_exit(126);
            // Strictly execve with the explicit scrubbed environment; never fall back to execvp/PATH.
            ::execve(child_argv[0], child_argv, child_env);
            ::_exit(127);
        }
        child_in.reset();
        child_out.reset();
        child_err.reset();
        // No ready pipe and no deadline. A child that already exec'd or exited set its own group
        // first; poll_exit reports the exit, so do not abandon it. process_group.h says which
        // answers mean the child leads its own group, macOS's passing EPERM among them.
        const int group_errno = establish_child_group(pid, ::setpgid, ::getpgid, yield_to_child);
        if (group_errno != 0) {
            abandon_child(pid);
            return Status::failed("POSIX driver did not establish its process group: errno " +
                                  std::to_string(group_errno));
        }
        out = std::make_unique<PosixHandle>(pid, static_cast<int>(parent_in.get()), static_cast<int>(parent_out.get()),
                                            static_cast<int>(parent_err.get()));
        (void)parent_in.release();
        (void)parent_out.release();
        (void)parent_err.release();
        return Status::ok();
    }

    Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) override {
        reap_remembered_children();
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

private:
    std::vector<std::future<int>> left_workers_;  // each one's end is waited for by this host's
};

} // namespace

void set_kill_for_test(int (*stand_in)(pid_t, int)) { g_kill.store(stand_in); }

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
