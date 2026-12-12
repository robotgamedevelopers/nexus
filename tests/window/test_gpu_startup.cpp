// Synthetic Studio run, including a window that may never get its first frame.
#include "gpu_startup.h"

namespace {
constexpr bool checkStartup() {
    nexus::GpuStartup hidden;
    int probes = 0, runs = 0;
    const auto unavailable = [&] { ++probes; return PrStatus_NotSupported; };
    const auto run = [&] { ++runs; return PrStatus_Ok; };
    if (hidden.run(true, unavailable, run) != PrStatus_NotSupported || probes != 1 || runs != 0) return false;

    nexus::GpuStartup mobile;
    int stops = 0;
    const auto status = mobile.run(false, unavailable, [&] {
        // Pending creation is fine. A real creation error stops the run once. Studio itself
        // returns Ok when asked to stop, even when it never created a device.
        if (mobile.stopFor(PrStatus_Ok, false)) ++stops;
        if (mobile.stopFor(PrStatus_NotSupported, false)) ++stops;
        if (mobile.stopFor(PrStatus_Lost, false)) ++stops;
        return PrStatus_Ok;
    });
    if (status != PrStatus_NotSupported || probes != 1 || stops != 1) return false;

    nexus::GpuStartup memory;
    const auto memoryOnly = [] { return nexus::GpuStartup::deviceStatus(PrStatus_Ok, "memory"); };
    if (memory.run(true, memoryOnly, run) != PrStatus_NotSupported || runs != 0) return false;
    nexus::GpuStartup desktop;
    const auto fallback = [] { return nexus::GpuStartup::deviceStatus(PrStatus_Ok, "vulkan"); };
    if (desktop.run(true, fallback, [&] {
        // Even a loss before the overlay first draws must recover after a successful probe.
        return desktop.stopFor(PrStatus_Lost, false) ? PrStatus_Lost : PrStatus_Ok;
    }) != PrStatus_Ok || !desktop.ready) return false;
    nexus::GpuStartup swap;
    if (swap.stopFor(PrStatus_NotSupported, true) || swap.stopFor(PrStatus_Lost, false)) return false;
    nexus::GpuStartup other;
    return other.run(true, run, [] { return PrStatus_InvalidState; }) == PrStatus_InvalidState && runs == 1;
}
static_assert(checkStartup());
} // namespace

int main() {
    return checkStartup() ? 0 : 1;
}
