// nexus core: the daemon, `core run` (docs/design/nexus-2.md, "Never brick"). It joins the supervisor (layer 7), the
// window and the rescue view (layers 8 and 9), and stays up through anything an application or the record does: a
// fault in either shows rescue, never an exit. It marks its own core build good on its own health alone, never on the
// application's. Held to its rules by core/models/CoreSupervisor.tla (the daemon's variables) and CoreBoot.tla (the
// good mark); core/tests/supervisor_walk.cpp drives this class for the trace check.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "boot/boot.h"
#include "rescue/rescue.h"
#include "supervisor/supervisor.h"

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

class DaemonObserver {
public:
    virtual ~DaemonObserver() = default;
    // "start", "mark": the daemon's own steps, for the trace check.
    virtual void on_daemon(const char* step) = 0;
};

class Daemon {
public:
    Daemon(DaemonOptions options, Supervisor& supervisor, AppPeer& peer, rescue::DisplayRuntime& runtime,
           boot::Clock& clock, std::FILE* log, DaemonObserver* observer = nullptr);

    // Loads the record and starts the last good application. Any fault (a record that cannot be read or is held, an
    // application that will not start) leaves the supervisor in rescue, and the daemon up.
    void start();

    // One frame: the supervisor's step, the window, the input, and the good mark when it is due. Never ends the
    // daemon: a fault is written to the log and the next frame runs.
    void step();

    bool marked() const { return marked_; }

private:
    void note(const char* where, const platform::Status& status);
    void mark_good();

    DaemonOptions options_;
    Supervisor& supervisor_;
    AppPeer& peer_;
    rescue::DisplayRuntime& runtime_;
    boot::Clock& clock_;
    std::FILE* log_;
    DaemonObserver* observer_;
    std::int64_t started_ms_ = 0;
    bool marked_ = false;
    std::string last_note_;
};

}  // namespace nexus::core::supervisor
