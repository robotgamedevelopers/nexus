// The live-swap caller: start a candidate, hold it through probation, and roll an in-flight
// swap back to the last-known-good captured when it began. A refused swap leaves that build
// running. The caller never exits the process; a dead last-known-good is rescue, still up.
// Held to core/models/LiveSwap.tla.
#pragma once

#include <string>

#include "supervisor/supervisor.h"

namespace nexus::core::supervisor {

enum class LiveSwapOutcome {
    idle,
    in_progress,
    promoted,
    rolled_back,
    rescue,
    refused,
};

class LiveSwap {
public:
    // Snapshot last_good, then Supervisor::swap. A second call while one is open is busy and
    // leaves the open swap tracked.
    Status begin(Supervisor& sup, const std::string& build_id);
    // Read the supervisor. Does not step it.
    void observe(const Supervisor& sup);
    // One supervisor step and its frame tick. Does not sleep or move the clock.
    Status poll(Supervisor& sup);
    // Roll the open swap back to the captured last-known-good. Refuses when none is open,
    // including after promotion (that is a new swap, not this one).
    Status abort(Supervisor& sup);

    bool in_progress() const { return open_; }
    LiveSwapOutcome outcome() const { return outcome_; }
    const std::string& last_known_good() const { return lkg_; }
    const std::string& candidate() const { return candidate_; }

private:
    friend struct LiveSwapFaultAccess;
    void inject_noop_abort_for_test(bool enable) { fault_noop_abort_ = enable; }

    std::string lkg_;
    std::string candidate_;
    LiveSwapOutcome outcome_ = LiveSwapOutcome::idle;
    bool open_ = false;
    bool fault_noop_abort_ = false;
};

}  // namespace nexus::core::supervisor
