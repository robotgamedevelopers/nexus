#pragma once

// Swap row 3.10 (t-sp-upgrade-keeps): an upgrade's drain, as v1.0.80's (src/server/drain.h). The engine asks it each
// time core asks for the build's handover (UnifiedServerEngine::save_handover). Model: models/AppUpgradeDrain.tla,
// bound to this code by tests/upgrade_drain_walk.cpp (models/AppUpgradeDrainTrace.tla).

#include "sessions.h"

#include <cstdint>
#include <string>

namespace nexus::app::drivers {

// How long a drain waits for work before it is withdrawn (v1.0.80 src/server/drain.h:33, kDrainMs).
inline constexpr std::uint64_t kUpgradeDrainMs = 10ull * 60ull * 1000ull;

// Reversed witnesses for the trace walk only; the engine never sets them.
struct UpgradeDrainFaults {
    bool waits_on_idle = false;  // v2 before row 3.10: an idle live driver is a reason to wait, and is never stopped
    bool no_deadline = false;    // the drain is never withdrawn
    bool stops_busy = false;     // a driver at work is stopped as well (its turn cut)
    bool marks_down = false;     // an idle driver is stopped as a crash: down, a RETURNED owed
    bool stops_early = false;    // idle drivers are stopped at every ask, before the quiet point (not v1)
};

class UpgradeDrain {
public:
    enum class Verdict { hand_over, wait, withdrawn };
    struct Answer {
        Verdict verdict = Verdict::wait;
        // Each session's AI that holds work, with the work (DriverSessionManager::upgrade_work), comma separated.
        std::string waiting;
        // A quiet stop that failed (the session's record not written): the ask answers wait and names it.
        std::string stop_failed;
    };

    explicit UpgradeDrain(std::uint64_t limit_ms = kUpgradeDrainMs, UpgradeDrainFaults faults = {})
        : limit_ms_(limit_ms), faults_(faults) {}

    // One ask (AppUpgradeDrain.tla Ask). The first ask starts the drain, its deadline limit_ms from now_ms; that is
    // all a drain does to running work (v1 server.cpp:1591-1598). With no work held, every idle driver is stopped
    // quietly (stop_idle_for_upgrade) and the answer is hand_over; with work held before the deadline, wait, and
    // nothing is stopped; at or past it, withdrawn, and the drain ends (a later ask starts a new one).
    Answer ask(DriverSessionManager& drivers, std::uint64_t now_ms);

    // A drain runs: asked, not withdrawn, and its deadline not reached.
    bool draining(std::uint64_t now_ms) const noexcept { return deadline_ms_ != 0 && now_ms < deadline_ms_; }
    // When the running drain is withdrawn; 0 when none was asked or the last was withdrawn.
    std::uint64_t deadline_ms() const noexcept { return deadline_ms_; }

private:
    std::uint64_t limit_ms_;
    UpgradeDrainFaults faults_;
    std::uint64_t deadline_ms_ = 0;
};

}  // namespace nexus::app::drivers
