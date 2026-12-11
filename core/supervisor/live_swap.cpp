// See live_swap.h. The supervisor still owns the phase machine; this only starts it, watches it,
// and asks it to abort an in-flight swap back to the last-known-good taken at begin.
#include "supervisor/live_swap.h"

namespace nexus::core::supervisor {

Status LiveSwap::begin(Supervisor& sup, const std::string& build_id) {
    observe(sup);
    if (open_) {
        return {Code::busy, 0, "live swap: a swap is already in progress"};
    }
    lkg_ = sup.snapshot().last_good;
    const Status started = sup.swap(build_id);
    if (!started.ok()) {
        candidate_.clear();
        outcome_ = LiveSwapOutcome::refused;
        open_ = false;
        return started;
    }
    candidate_ = build_id;
    outcome_ = LiveSwapOutcome::in_progress;
    open_ = true;
    return {};
}

void LiveSwap::observe(const Supervisor& sup) {
    if (!open_) {
        return;
    }
    const StatusSnapshot snap = sup.snapshot();
    if (snap.phase == Phase::rescue) {
        outcome_ = LiveSwapOutcome::rescue;
        open_ = false;
        return;
    }
    if (snap.phase == Phase::running && !candidate_.empty() && snap.last_good == candidate_) {
        outcome_ = LiveSwapOutcome::promoted;
        open_ = false;
        return;
    }
    // Back on the build captured at begin. A running build that is neither that nor the
    // candidate is not claimed: stay open until the supervisor says which one it kept.
    if (snap.phase == Phase::running && snap.last_good == lkg_) {
        outcome_ = LiveSwapOutcome::rolled_back;
        open_ = false;
        return;
    }
    outcome_ = LiveSwapOutcome::in_progress;
}

Status LiveSwap::poll(Supervisor& sup) {
    const Status stepped = sup.step();
    sup.on_frame_tick();
    observe(sup);
    return stepped;
}

Status LiveSwap::abort(Supervisor& sup) {
    observe(sup);
    if (!open_) {
        return {Code::invalid, 0, "live swap: no swap is in progress"};
    }
    if (fault_noop_abort_) {
        observe(sup);
        return {};
    }
    const Status rolled = sup.rollback_to("");
    observe(sup);
    return rolled;
}

}  // namespace nexus::core::supervisor
