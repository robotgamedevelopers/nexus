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

class ProcessHandle {
public:
    virtual ~ProcessHandle() = default;

    virtual Status write_line(std::string_view line) = 0;
    virtual Status close_stdin() = 0;
    virtual Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) = 0;
    virtual ProcessExit poll_exit() = 0;
    virtual Status terminate(bool force = false) = 0;
    virtual std::int64_t pid() const = 0;
};

class ProcessHost {
public:
    virtual ~ProcessHost() = default;

    virtual Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                         std::unique_ptr<ProcessHandle>& out) = 0;
};

// Real OS subprocess host (POSIX fork/execvp; Win32 CreateProcessW + pipes).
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

    const std::vector<HarnessLaunchSpec>& spawned_specs() const { return spawned_; }
    void inject_crash_all(int sig = 9);
    void enqueue_stdout_all(std::string_view line);

private:
    class MockHandle;
    MockReplyFn on_write_;
    std::vector<HarnessLaunchSpec> spawned_;
    std::vector<MockHandle*> handles_;
};

} // namespace nexus::app::drivers
