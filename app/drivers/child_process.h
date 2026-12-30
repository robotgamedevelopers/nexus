#pragma once

#include "ended_work.h"
#include "protocol.h"
#include "status.h"
#include "wall_spec.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

struct ProcessExit {
    bool exited = false;
    std::optional<int> status;
    std::optional<int> signal;
};

struct ProcessWriteResult {
    Status status;
    // Only on failure, when no byte of this line reached stdin and none of it remains queued for writing.
    bool definitely_unwritten = false;
    // Nonzero on success if part of the frame still waits in the transport's buffer.
    std::uint64_t buffered_end = 0;
};

class ProcessHandle;

// A program ready to be started for a look at an account (DriverSessionManager::look_launch), and the descriptors its
// wall needs, closed when this goes.
struct LookLaunch {
    HarnessLaunchSpec spec;
    std::vector<int> fds;
    LookLaunch() = default;
    ~LookLaunch();
    LookLaunch(const LookLaunch&) = delete;
    LookLaunch& operator=(const LookLaunch&) = delete;
};

struct HandoverProcessState {
    std::int64_t pid = -1;
    int stdin_fd = -1;
    int stdout_fd = -1;
    int stderr_fd = -1;
    // The launch decision the driver was started under (DriverSessionManager::launch_key), carried in memory from
    // the manager that detached it to the one that adopts it, never through the store. An adopter whose decision now
    // differs (or that is handed none) stops the process instead of keeping it.
    std::string launch_key;
    // Copies share a single claim on the in-process handle. Its final owner cleans up an abandoned claim.
    std::shared_ptr<std::unique_ptr<ProcessHandle>> held_process;
    std::shared_ptr<struct DriverContinuation> continuation;
};

class ProcessHandle {
public:
    virtual ~ProcessHandle() = default;

    // A read yields between slices when a program keeps producing output, whatever its timeout: one that writes without
    // end holds no caller.
    static constexpr unsigned kReadChunksPerTick = 4;
    virtual bool read_slice_full() const { return false; }

    virtual Status write_line(std::string_view line) = 0;
    virtual ProcessWriteResult write_line_with_evidence(std::string_view line) {
        return {write_line(line), false};
    }
    // A buffered frame is written only when its entire byte range has drained through the pipe.
    virtual bool stdin_written_through(std::uint64_t end) const { return end == 0; }
    virtual Status close_stdin() = 0;
    virtual Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) = 0;
    virtual ProcessExit poll_exit() = 0;
    virtual Status terminate(bool force = false) = 0;
    // Whether the driver's pid is still its own: its exit has not been collected (a zombie holds it too). Asking collects
    // nothing. Once false, the pid and the group's number may be another program's.
    virtual bool holds_pid() const { return true; }
    virtual std::int64_t pid() const = 0;
    // The stdout lines that passed proto::kMaxVendorLineBytes since the last call, each recorded when it passed the
    // limit, appended to out oldest first (LineReader::take_oversized). The reader drops the rest of such a line and
    // reads the next; the driver manager decides what the line means (handle_oversized_lines).
    virtual void take_oversized_lines(std::vector<proto::OversizedLine>& out) { (void)out; }
    // The longest stdout line this handle's reader takes (the limit take_oversized_lines reports against).
    virtual std::size_t stdout_line_limit() const { return proto::kMaxVendorLineBytes; }
    // The vendor's stderr lines read since the last call, raw, appended to lines_out oldest first, and its lines that
    // passed kMaxStderrLineBytes to over_out (row 2.12). read_lines drains stderr as well, never blocking, so a driver
    // that writes only to stderr never stalls on a full pipe; a last line with no newline comes at stderr's end.
    virtual void take_stderr_lines(std::vector<std::string>& lines_out, std::vector<proto::OversizedLine>& over_out) {
        (void)lines_out;
        (void)over_out;
    }
    // The driver is gone: reads what its stderr holds now, without waiting and no more than the pipe held when called
    // (a descendant still writing cannot keep it reading), then ends the stream there, a last line with no newline
    // given as a line, for take_stderr_lines. Called once, before its exit cause is built.
    virtual void finish_stderr() {}
    virtual Status detach_for_handover(HandoverProcessState& out) {
        (void)out;
        return Status::refused("detach_for_handover unsupported on this ProcessHandle");
    }
};

class ProcessHost {
public:
    virtual ~ProcessHost() = default;

    virtual Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                         std::unique_ptr<ProcessHandle>& out) = 0;

    // Reap children a handle destructor SIGKILLed but did not collect. Bounded. Close calls this
    // after the sessions are gone. A child still unreaped is logged once; nothing waits for it after that.
    // The poll path does not call this.
    virtual void reap_at_close() {}

    // This user's processes, for following what each driver started (ended_work.h). Empty when they cannot be read, and
    // on a host with none: no evidence of anything, so nothing is signalled on it.
    virtual std::vector<JobRow> processes() { return {}; }
    // SIGTERM, or SIGKILL with `force`, to a process group, or to one process: only ever ids a look just read.
    virtual void signal_job_group(std::int64_t pgid, bool force) { (void)pgid; (void)force; }
    virtual void signal_job(std::int64_t pid, bool force) { (void)pid; (void)force; }
    // Ends the Grok batch workers a server that died left running in this account's home (grok_batch.h
    // end_orphaned_workers), away from the caller's thread: it reads the process table with a program. Returns 0: how
    // many is not known yet.
    virtual int end_left_grok_workers(const std::string& home) { (void)home; return 0; }
    // A moment's wait in a close, for the jobs told to stop to go. Nothing else calls it: the loop never waits.
    virtual void pause_at_close() {}
    virtual Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) {
        (void)state;
        out.reset();
        return Status::refused("adopt unsupported on this ProcessHost");
    }
};

// Real OS subprocess host (POSIX fork/execve (absolute binary only, explicit scrubbed env); Win32 CreateProcessW + pipes).
std::unique_ptr<ProcessHost> make_os_process_host();
std::unique_ptr<ProcessHost> make_posix_process_host();

// Deterministic in-memory mock host for unit tests and trace walks (zero OS processes, zero sleeps).
using MockReplyFn = std::function<std::vector<std::string>(std::string_view written_line)>;

class MockProcessHost : public ProcessHost {
public:
    explicit MockProcessHost(MockReplyFn on_write = nullptr) : on_write_(std::move(on_write)) {}

    void set_reply_handler(MockReplyFn fn) { on_write_ = std::move(fn); }

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override;
    Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) override;

    const std::vector<HarnessLaunchSpec>& spawned_specs() const { return spawned_; }

    // A driver that outlives its SIGTERM and ends only by SIGKILL.
    bool ignore_term = false;
    // A driver whose input is closed ends by itself with status 0, as a harness does with nothing left to do. False: it
    // takes its seconds, to the SIGTERM.
    bool ends_on_eof = false;

    // The process table tests and walks give it. A signal is recorded and answered by on_signal, which may change the
    // table; with none set, SIGTERM and SIGKILL both end what they hit.
    std::vector<JobRow> table;
    struct JobSignal {
        std::int64_t id = 0;
        bool group = false;
        bool force = false;
    };
    std::vector<JobSignal> job_signals;
    std::function<void(const JobSignal&)> on_signal;
    std::vector<JobRow> processes() override { return table; }
    void signal_job_group(std::int64_t pgid, bool force) override { signalled({pgid, true, force}); }
    void signal_job(std::int64_t pid, bool force) override { signalled({pid, false, force}); }
    void inject_crash_all(int sig = 9);
    void enqueue_stdout_all(std::string_view line);
    // Raw stdout bytes, cut into lines by each live mock driver's own proto::LineReader as the POSIX and Win32
    // readers cut theirs: a line may span calls, and one that passes the reader's limit is reported by
    // take_oversized_lines. The limit is proto::kMaxVendorLineBytes unless set_stdout_line_limit says otherwise
    // (for drivers spawned after it).
    void enqueue_stdout_bytes_all(std::string_view bytes);
    // Raw stderr bytes, cut into lines by each live mock driver's stderr reader (kMaxStderrLineBytes), as the POSIX
    // reader cuts them; a last line with no newline is given once the driver has exited.
    void enqueue_stderr_bytes_all(std::string_view bytes);
    void set_stdout_line_limit(std::size_t max_line_bytes) { line_limit_ = max_line_bytes; }
    // Each live mock driver closes its stdout but keeps running (read_lines then says EOF, poll_exit not exited).
    void close_stdout_all();
    // Each live mock driver exits on its own with this status.
    void exit_all(int code);
    // Mock drivers that have not exited.
    std::size_t running() const;

private:
    void signalled(JobSignal s);
    class MockHandle;
    MockReplyFn on_write_;
    std::vector<HarnessLaunchSpec> spawned_;
    std::vector<MockHandle*> handles_;
    std::size_t line_limit_ = proto::kMaxVendorLineBytes;
};

} // namespace nexus::app::drivers
