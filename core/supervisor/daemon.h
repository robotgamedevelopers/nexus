// nexus core: the daemon, `core run` (docs/design/nexus-2.md, "Never brick"). It joins the supervisor (layer 7), the
// window and the rescue view (layers 8 and 9), and stays up through anything an application or the record does: a
// fault in either shows rescue, never an exit. It marks its own core build good on its own health alone, never on the
// application's. Held to its rules by core/models/CoreSupervisor.tla (the daemon's variables) and CoreBoot.tla (the
// good mark); core/tests/supervisor_walk.cpp drives this class for the trace check.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "rescue/rescue.h"
#include "supervisor/supervisor.h"
#include "supervisor/live_swap.h"

namespace nexus::core::supervisor {

struct DaemonOptions {
    std::string root;
    // The core build this process runs, for its good mark; empty when it runs from no build (a test, a walk).
    std::string core_id;
    // How long the loop must run on its own before the core marks its build good. The application's phase has no
    // say: a core that shows rescue for a broken application is a good core.
    std::int64_t mark_after_ms = 1000;
    // The most input events taken from the window in one frame.
    int max_inputs_per_frame = 64;
};

// The terminal behind the rescue view: a shell on a pseudo-terminal (ShellTerminal), so a person at the window can
// recover by hand (`core status`, `core rollback`, `core swap`, ...). A test or a walk gives a fake.
class RescueTerminal {
public:
    virtual ~RescueTerminal() = default;
    virtual Status start(std::uint16_t cols, std::uint16_t rows) = 0;
    // Whether the shell runs; false once it has ended (it is started again while rescue shows).
    virtual bool running() = 0;
    // What the shell wrote since the last call, appended to `out`.
    virtual void read(std::vector<std::uint8_t>& out) = 0;
    virtual Status write(const std::vector<std::uint8_t>& bytes) = 0;
};

// The person's shell ($SHELL, else /bin/sh), interactive, in the root, with TERM=xterm, NEXUS_CORE_ROOT set and this
// core build's directory first on PATH, so `core status "$NEXUS_CORE_ROOT"` runs this core. POSIX; on Windows start
// refuses (the pseudoconsole is not wired yet) and the rescue view says so.
class ShellTerminal final : public RescueTerminal {
public:
    ShellTerminal(std::string root, std::string core_id);
    Status start(std::uint16_t cols, std::uint16_t rows) override;
    bool running() override;
    void read(std::vector<std::uint8_t>& out) override;
    Status write(const std::vector<std::uint8_t>& bytes) override;

private:
    std::string root_, core_id_;
    platform::Handle controller_;
    platform::Process shell_;
};

class DaemonObserver {
public:
    virtual ~DaemonObserver() = default;
    // "start", "mark", "shell", "shell_end": the daemon's own steps, for the trace check.
    virtual void on_daemon(const char* step) = 0;
};

class Daemon {
public:
    Daemon(DaemonOptions options, Supervisor& supervisor, AppPeer& peer, rescue::DisplayRuntime& runtime,
           boot::Clock& clock, std::FILE* log, DaemonObserver* observer = nullptr, RescueTerminal* terminal = nullptr);

    // Loads the record and starts the last good application. Any fault (a record that cannot be read or is held, an
    // application that will not start) leaves the supervisor in rescue, and the daemon up.
    void start();

    // One frame: the supervisor's step, the window, the input, the rescue view's shell (started while rescue shows,
    // and again if it ends), and the good mark when it is due. Never ends the daemon: a fault is written to the log
    // and the next frame runs.
    void step();

    // One request from the control channel (or a test), and its one-line answer, "ok ..." or "error ...":
    //   status                    phase=... last_good=... candidate=... shun_count=...
    //   swap ID                   a candidate, through its check and probation (LiveSwap::begin)
    //   rollback [ID]             an in-flight swap back to its last-known-good; otherwise
    //                             Supervisor::rollback_to (ID, or the build before last_good)
    //   last-good                 out of rescue onto last_good again
    //   shun ID [REASON] | unshun ID
    //   reload                    the record read again (after `core reset-record`)
    //   rescue                    rescue shown now
    std::string control(const std::string& request);

    bool marked() const { return marked_; }
    // Whether the shell behind the rescue view ran at the daemon's last look.
    bool shell_running() const { return terminal_was_running_; }

private:
    void note(const char* where, const platform::Status& status);
    void mark_good(std::int64_t now);
    void tend_terminal(const std::vector<std::uint8_t>& typed, std::int64_t now);
    void take_queued_swap();

    DaemonOptions options_;
    Supervisor& supervisor_;
    AppPeer& peer_;
    rescue::DisplayRuntime& runtime_;
    boot::Clock& clock_;
    std::FILE* log_;
    DaemonObserver* observer_;
    RescueTerminal* terminal_;
    bool terminal_was_running_ = false;
    bool terminal_refused_ = false;
    std::int64_t terminal_started_ms_ = 0;
    std::int64_t started_ms_ = 0;
    bool marked_ = false;
    std::int64_t mark_retry_ms_ = 0;
    std::string last_note_;
    // A swap `core swap` queued in <root>/swap.next while no daemon ran: asked for once the supervisor is idle.
    std::string queued_swap_;
    // The swap this daemon started. Abort rolls it back to the last-known-good captured at begin.
    LiveSwap live_;
};

// The daemon's control channel (supervisor.h, control_endpoint): `core swap`, `core rollback` and the other verbs
// reach a running daemon through it, so what they change is what the daemon does (before, they edited the record on
// disk, which the daemon overwrote at its next save). The daemon polls it each frame: one request per connection, one
// line each way. POSIX; on Windows open refuses for now and the verbs work on the record.
class ControlChannel {
public:
    Status open(const std::string& root);
    Status attach(platform::Listener&& listener);
    // Answers the requests waiting now (a few a frame).
    void serve(Daemon& daemon);

private:
    platform::Listener listener_;
    platform::Handle pending_;
    bool open_ = false;
};

// Acquires <root>/supervisor.lock with bounded retry on transient Code::busy probes (H2).
Status acquire_supervisor_lock(const std::string& root, platform::Lock& out_lock, int wait_ms = 500);

}  // namespace nexus::core::supervisor
