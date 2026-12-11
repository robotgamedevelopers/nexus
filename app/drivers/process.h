#pragma once

#include "protocol.h"
#include "status.h"
#include "wall_spec.h"

#include <cstdint>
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

struct HandoverProcessState {
    std::int64_t pid = -1;
    int stdin_fd = -1;
    int stdout_fd = -1;
    int stderr_fd = -1;
    // The launch decision the driver was started under (DriverSessionManager::launch_key), carried in memory from
    // the manager that detached it to the one that adopts it, never through the store. An adopter whose decision now
    // differs (or that is handed none) stops the process instead of keeping it.
    std::string launch_key;
};

class ProcessHandle {
public:
    virtual ~ProcessHandle() = default;

    virtual Status write_line(std::string_view line) = 0;
    virtual Status close_stdin() = 0;
    virtual Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) = 0;
    virtual ProcessExit poll_exit() = 0;
    virtual Status terminate(bool force = false) = 0;
    virtual std::int64_t pid() const = 0;
    virtual std::size_t take_dropped_oversized_lines() { return 0; }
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
    virtual Status adopt(const HandoverProcessState& state, std::unique_ptr<ProcessHandle>& out) {
        (void)state;
        out.reset();
        return Status::refused("adopt unsupported on this ProcessHost");
    }
};

// Real OS subprocess host (POSIX fork/execve (absolute binary only, explicit scrubbed env); Win32 CreateProcessW + pipes).
std::unique_ptr<ProcessHost> make_os_process_host();
std::unique_ptr<ProcessHost> make_posix_process_host();

#if !defined(_WIN32)
// Default deadline (ms) for PosixHandle::write_line before failing a stalled driver instead of hanging forever.
inline constexpr std::uint64_t kDefaultWriteLineDeadlineMs = 5000;

// Injectable POSIX syscall/clock table for deterministic unit tests (zero real time, processes, or sockets).
struct PosixHandleOps {
    std::function<std::int64_t(int fd, const void* buf, std::size_t n, int& err_out)> write_fn;
    std::function<int(int fd, int timeout_ms, short& revents_out, int& err_out)> poll_out_fn;
    std::function<int(std::int64_t pid, int sig, int& err_out)> kill_fn;
    std::function<std::int64_t(std::int64_t pid, int* status_out, int options, int& err_out)> waitpid_fn;
    std::function<int(int fd)> close_fn;
    std::function<std::uint64_t()> now_ms_fn;
};

// Creates a PosixHandle backed by injectable ops and a configurable write deadline (for deterministic unit tests).
std::unique_ptr<ProcessHandle> make_posix_handle_for_test(std::int64_t pid, int in_fd, int out_fd,
                                                          std::uint64_t write_deadline_ms,
                                                          PosixHandleOps ops);

// Decodes the FD_CLOEXEC exec-status pipe read by PosixProcessHost::spawn (for deterministic unit tests).
Status read_posix_exec_pipe_for_test(
    const std::function<std::int64_t(void* buf, std::size_t n, int& err_out)>& read_fn,
    std::string_view binary, std::string_view cwd);
#endif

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
    // Each live mock driver closes its stdout but keeps running (read_lines then says EOF, poll_exit not exited).
    void close_stdout_all();
    // Each live mock driver exits on its own with this status.
    void exit_all(int code);

private:
    class MockHandle;
    MockReplyFn on_write_;
    std::vector<HarnessLaunchSpec> spawned_;
    std::vector<MockHandle*> handles_;
};

} // namespace nexus::app::drivers
