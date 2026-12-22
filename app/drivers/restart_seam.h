#pragma once

#include <cstdint>

namespace nexus::app::drivers {

// What the engine does with a driver's submit of one bus wake.
// ok, including turn 0, means the prompt was accepted: turn 0 is the prompt
// queued while Codex is still booting (open_turn_internal), not a reason to
// offer the message again. BusyRetry is Conflict only. Anything else failed.
enum class BootQueueDecision { Accepted, BusyRetry, Failed };

inline BootQueueDecision boot_queue_decision(bool ok, bool conflict, std::uint64_t turn_id) {
    (void)turn_id;
    if (ok) return BootQueueDecision::Accepted;
    if (conflict) return BootQueueDecision::BusyRetry;
    return BootQueueDecision::Failed;
}

}  // namespace nexus::app::drivers
