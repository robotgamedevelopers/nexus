#pragma once

#include <memory>

#include "gpu_startup.h"
#include "pr/gpu_select.h"
#include "pr/studio_app.h"
#include "pr/studio_window.h"

namespace nexus {

inline bool stopOnGpuStartupError(GpuStartup& startup, PrStudioWindow* window, PrStatus status) {
    auto* studio = prStudioWindowStudioApp(window);
    if (!startup.stopFor(status, prStudioAppDevice(studio) != nullptr)) return false;
    prStudioAppStop(studio);
    return true;
}

inline PrStatus runStudio(GpuStartup& startup, const PrStudioAppDesc& desc, bool hidden) {
    if (!desc.pool) return PrStatus_NotSupported;
    return startup.run(hidden, []() -> PrStatus {
        // Without a pool the default selector tries the available backends synchronously, as
        // Studio did at startup. Release this device before Studio makes its own.
        std::unique_ptr<PrGpuDevice, decltype(&prGpuDeviceDestroy)> probe(
            prGpuDeviceCreate(PrGpuBackend_Default, nullptr), prGpuDeviceDestroy);
        return probe ? prGpuDeviceLostStatus(probe.get()) : PrStatus_NotSupported;
    }, [&] { return prStudioAppRun(&desc); });
}

} // namespace nexus
