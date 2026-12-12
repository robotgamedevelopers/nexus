#pragma once

#include "pr/status.h"

namespace nexus {

// With a task pool Studio keeps trying after a failed creation and its run can return Ok on stop.
// Preserve the first creation error through shutdown. A swap-chain failure already has a device,
// and loss after a successful frame is recoverable. Neither should terminate the application.
struct GpuStartup {
    bool ready = false;
    PrStatus failure = PrStatus_Ok;

    constexpr bool stopFor(PrStatus status, bool hasDevice) {
        if (hasDevice) ready = true;
        if (ready || status == PrStatus_Ok || failure != PrStatus_Ok) return false;
        failure = status;
        return true;
    }

    template<class Probe, class Run>
    constexpr PrStatus run(bool hidden, Probe probe, Run studio) {
        // A hidden window may never get a draw-status callback.
        if (hidden) {
            const PrStatus status = probe();
            if (status != PrStatus_Ok) return status;
        }
        const PrStatus result = studio();
        return failure == PrStatus_Ok ? result : failure;
    }
};

} // namespace nexus
