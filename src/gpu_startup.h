#pragma once

#include <string_view>

#include "pr/status.h"

namespace nexus {

// With a task pool Studio keeps trying after a failed creation and its run can return Ok on stop.
// Preserve the first creation error through shutdown. A swap-chain failure already has a device,
// and loss after a successful frame is recoverable. Neither should terminate the application.
struct GpuStartup {
    bool ready = false;
    PrStatus failure = PrStatus_Ok;

    // The selector can fall back to Prax's memory device, which has no swap chains.
    static constexpr PrStatus deviceStatus(PrStatus status, std::string_view backend) {
        if (backend == "memory") return PrStatus_NotSupported;
        return status;
    }

    constexpr bool stopFor(PrStatus status, bool hasDevice) {
        if (hasDevice) ready = true;
        if (ready || status == PrStatus_Ok || failure != PrStatus_Ok) return false;
        failure = status;
        return true;
    }

    template<class Probe, class Run>
    constexpr PrStatus run(bool desktop, Probe probe, Run studio) {
        // Desktop startup tries all default backends synchronously. This also covers an overlay
        // that never gets a frame. Once a device worked, a loss before first reveal is recoverable.
        if (desktop) {
            const PrStatus status = probe();
            if (status != PrStatus_Ok) return status;
            ready = true;
        }
        const PrStatus result = studio();
        return failure == PrStatus_Ok ? result : failure;
    }
};

} // namespace nexus
