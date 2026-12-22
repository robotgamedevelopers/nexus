#pragma once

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

class ProcessHandle;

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

    // A zero-timeout read yields between slices when a driver keeps producing output.
    static constexpr unsigned kReadChunksPerTick = 4;
    virtual bool read_slice_full() const { return false; }

    virtual Status write_line(std::string_view line) = 0;
    virtual Status close_stdin() = 0;
    virtual Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) = 0;
    virtual ProcessExit poll_exit() = 0;
    virtual Status terminate(bool force = false) = 0;
    virtual std::int64_t pid() const = 0;
    // The stdout lines that passed proto::kMaxVendorLineBytes since the last call, each recorded when it passed the
    // limit, appended to out oldest first (LineReader::take_oversized). The reader drops the rest of such a line and
    // reads the next; the driver manager decides what the line means (handle_oversized_lines).
    virtual void take_oversized_lines(std::vector<proto::OversizedLine>& out) { (void)out; }
    // The longest stdout line this handle's reader takes (the limit take_oversized_lines reports against).
    virtual std::size_t stdout_line_limit() const { return proto::kMaxVendorLineBytes; }
    virtual Status detach_for_handover(HandoverProcessState& out) {
        (void)out;
        return Status::refused("detach_for_handover unsupported on this ProcessHandle");
    }
};

// How long spawn polls for the child's process-group ready byte. Past this, the child is
// killed and spawn returns a failure the session can see.
inline constexpr int kGroupReadyDeadlineMs = 2000;

class ProcessHost {
public:
    virtual ~ProcessHost() = default;

    virtual Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                         std::unique_ptr<ProcessHandle>& out) = 0;

    // Reap children a handle destructor SIGKILLed but did not collect. Bounded. Close calls this
    // after the sessions are gone; the poll path does not.
    virtual void reap_at_close() {}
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
    void inject_crash_all(int sig = 9);
    void enqueue_stdout_all(std::string_view line);
    // Raw stdout bytes, cut into lines by each live mock driver's own proto::LineReader as the POSIX and Win32
    // readers cut theirs: a line may span calls, and one that passes the reader's limit is reported by
    // take_oversized_lines. The limit is proto::kMaxVendorLineBytes unless set_stdout_line_limit says otherwise
    // (for drivers spawned after it).
    void enqueue_stdout_bytes_all(std::string_view bytes);
    void set_stdout_line_limit(std::size_t max_line_bytes) { line_limit_ = max_line_bytes; }
    // Each live mock driver closes its stdout but keeps running (read_lines then says EOF, poll_exit not exited).
    void close_stdout_all();
    // Each live mock driver exits on its own with this status.
    void exit_all(int code);

private:
    class MockHandle;
    MockReplyFn on_write_;
    std::vector<HarnessLaunchSpec> spawned_;
    std::vector<MockHandle*> handles_;
    std::size_t line_limit_ = proto::kMaxVendorLineBytes;
};

} // namespace nexus::app::drivers
