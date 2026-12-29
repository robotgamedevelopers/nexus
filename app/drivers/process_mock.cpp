#include "child_process.h"
#include "stderr_tail.h"

#include <algorithm>
#include <deque>

namespace nexus::app::drivers {

class MockProcessHost::MockHandle : public ProcessHandle {
public:
    MockHandle(MockProcessHost& host, std::int64_t pid, MockReplyFn on_write, std::size_t line_limit)
        : host_(host), pid_(pid), on_write_(std::move(on_write)), reader_(line_limit), err_reader_(kMaxStderrLineBytes) {}

    ~MockHandle() override {
        auto& h = host_.handles_;
        h.erase(std::remove(h.begin(), h.end(), this), h.end());
    }

    Status write_line(std::string_view line) override {
        if (exited_) return Status::failed("mock process already exited");
        if (host_.fail_writes) return Status::failed("mock write failed (fail_writes)");
        if (line.size() > proto::kMaxWriteLineBytes) return Status::refused("line exceeds kMaxWriteLineBytes");
        // The host's CURRENT reply handler answers, not the one captured when this handle was spawned:
        // a test that swaps the handler mid-session (set_reply_handler) means the swap to reach the live
        // driver. Capturing it at spawn let the boot handler answer calls the test had taken over (a
        // session/setModel auto-answered while the test waited to refuse it).
        if (host_.on_write_) {
            for (auto& reply : host_.on_write_(line)) {
                pending_lines_.push_back(std::move(reply));
            }
        }
        return Status::ok();
    }

    Status close_stdin() override {
        stdin_closed_ = true;
        return Status::ok();
    }

    Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) override {
        (void)timeout_ms;
        lines_out.clear();
        while (!pending_lines_.empty()) {
            lines_out.push_back(std::move(pending_lines_.front()));
            pending_lines_.pop_front();
        }
        eof_out = (exited_ || stdout_closed_) && pending_lines_.empty();
        if (eof_out) {
            // As the POSIX and Win32 readers do at the pipe's end: a last line with no newline is read (row 2.18).
            (void)reader_.finish([&](std::string_view line) {
                lines_out.emplace_back(line);
                return Status::ok();
            });
        }
        return Status::ok();
    }

    bool holds_pid() const override { return !collected_; }
    ProcessExit poll_exit() override {
        collected_ = exited_;
        return ProcessExit{exited_, exit_status_, exit_signal_};
    }

    Status terminate(bool force) override {
        if (!exited_ && (force || !host_.ignore_term)) {
            exited_ = true;
            exit_signal_ = force ? 9 : 15;
        }
        return Status::ok();
    }

    std::int64_t pid() const override { return pid_; }

    Status detach_for_handover(HandoverProcessState& out) override {
        if (exited_) return Status::refused("mock process already exited");
        out.pid = pid_;
        out.stdin_fd = 0;
        out.stdout_fd = 1;
        out.stderr_fd = -1;
        return Status::ok();
    }

    void crash(int sig) {
        exited_ = true;
        exit_signal_ = sig;
    }

    void enqueue(std::string line) { pending_lines_.push_back(std::move(line)); }
    void enqueue_bytes(std::string_view bytes) {
        (void)reader_.scan(bytes, [&](std::string_view line) {
            pending_lines_.emplace_back(line);
            return Status::ok();
        });
    }
    void take_oversized_lines(std::vector<proto::OversizedLine>& out) override { reader_.take_oversized(out); }
    void enqueue_stderr_bytes(std::string_view bytes) {
        (void)err_reader_.scan(bytes, [&](std::string_view line) {
            err_lines_.emplace_back(line);
            return Status::ok();
        });
    }
    void finish_stderr() override {
        if (err_closed_) return;
        // stderr's end: a last line with no newline is cut off by the newline the end stands for.
        err_closed_ = true;
        enqueue_stderr_bytes("\n");
    }
    void take_stderr_lines(std::vector<std::string>& lines_out, std::vector<proto::OversizedLine>& over_out) override {
        for (auto& l : err_lines_) lines_out.push_back(std::move(l));
        err_lines_.clear();
        err_reader_.take_oversized(over_out);
    }
    std::size_t stdout_line_limit() const override { return reader_.max_line_bytes(); }
    void close_stdout() { stdout_closed_ = true; }
    bool running() const { return !exited_; }
    void exit_with(int code) {
        if (!exited_) {
            exited_ = true;
            exit_status_ = code;
        }
    }

private:
    MockProcessHost& host_;
    std::int64_t pid_;
    MockReplyFn on_write_;
    std::deque<std::string> pending_lines_;
    bool stdin_closed_ = false;
    bool stdout_closed_ = false;
    bool exited_ = false;
    bool collected_ = false;
    std::optional<int> exit_status_;
    std::optional<int> exit_signal_;
    proto::LineReader reader_;
    proto::LineReader err_reader_;
    std::vector<std::string> err_lines_;
    bool err_closed_ = false;
};

Status MockProcessHost::spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                              std::unique_ptr<ProcessHandle>& out) {
    (void)preserve_fds;
    spawned_.push_back(spec);
    auto h = std::make_unique<MockHandle>(*this, static_cast<std::int64_t>(1000 + spawned_.size()), on_write_,
                                          line_limit_);
    handles_.push_back(h.get());
    out = std::move(h);
    return Status::ok();
}

Status MockProcessHost::adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) {
    if (state.pid <= 0) return Status::refused("invalid mock pid");
    auto h = std::make_unique<MockHandle>(*this, state.pid, on_write_, line_limit_);
    handles_.push_back(h.get());
    out = std::move(h);
    return Status::ok();
}

void MockProcessHost::inject_crash_all(int sig) {
    for (auto* h : handles_) h->crash(sig);
}

void MockProcessHost::enqueue_stdout_all(std::string_view line) {
    for (auto* h : handles_) h->enqueue(std::string(line));
}

void MockProcessHost::enqueue_stdout_bytes_all(std::string_view bytes) {
    for (auto* h : handles_) h->enqueue_bytes(bytes);
}

void MockProcessHost::enqueue_stderr_bytes_all(std::string_view bytes) {
    for (auto* h : handles_) h->enqueue_stderr_bytes(bytes);
}

void MockProcessHost::close_stdout_all() {
    for (auto* h : handles_) h->close_stdout();
}

std::size_t MockProcessHost::running() const {
    return static_cast<std::size_t>(std::count_if(handles_.begin(), handles_.end(), [](const auto* h) { return h->running(); }));
}

void MockProcessHost::exit_all(int code) {
    for (auto* h : handles_) h->exit_with(code);
}

void MockProcessHost::signalled(JobSignal s) {
    job_signals.push_back(s);
    if (on_signal) {
        on_signal(s);
        return;
    }
    std::vector<JobRow> left;
    for (auto& r : table) {
        if (s.group ? r.pgid != s.id : r.pid != s.id) left.push_back(std::move(r));
    }
    table = std::move(left);
}

} // namespace nexus::app::drivers
