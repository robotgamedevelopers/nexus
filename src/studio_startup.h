#pragma once

#include <memory>

#include "gpu_startup.h"
#include "pr/app_application.h"
#include "pr/gpu_select.h"
#include "pr/studio_app.h"
#include "pr/studio_window.h"

namespace nexus {

inline PrStatus windowDeviceStatus(const PrGpuDevice* device) {
    const auto backend = prGpuDeviceInfo(device).backend;
    return GpuStartup::deviceStatus(prGpuDeviceLostStatus(device),
        backend.data ? std::string_view(backend.data, backend.size) : std::string_view{});
}

inline bool stopOnGpuStartupError(GpuStartup& startup, PrStudioWindow* window, PrStatus status) {
    auto* studio = prStudioWindowStudioApp(window);
    const auto* device = prStudioAppDevice(studio);
    if (!startup.ready && device && windowDeviceStatus(device) == PrStatus_NotSupported) {
        status = PrStatus_NotSupported;
        device = nullptr;
    }
    if (!startup.stopFor(status, device != nullptr)) return false;
    prStudioAppStop(studio);
    return true;
}

inline PrStatus runStudio(GpuStartup& startup, const PrStudioAppDesc& desc) {
    if (!desc.pool) return PrStatus_NotSupported;
    const bool desktop = desc.options && desc.options->windowModel == PrAppWindowModel_Desktop;
    return startup.run(desktop, []() -> PrStatus {
        // Without a pool the default selector tries the available backends synchronously, as
        // Studio did at startup. Release this device before Studio makes its own.
        std::unique_ptr<PrGpuDevice, decltype(&prGpuDeviceDestroy)> probe(
            prGpuDeviceCreate(PrGpuBackend_Default, nullptr), prGpuDeviceDestroy);
        return probe ? windowDeviceStatus(probe.get()) : PrStatus_NotSupported;
    }, [&] { return prStudioAppRun(&desc); });
}

} // namespace nexus
