// The GPU tracer's surface bridge (THROWAWAY; see NOTES-GPU.md), v2's side. It is app/application/surface_bridge_mac.mm's
// MacSurfaceBridge copied (that class is in an anonymous namespace and hides its IOSurfaces), speaking the same NXIO
// capability protocol to core, with what the GPU path needs and v2's bridge does not give:
//   - the slot's IOSurfaceRef itself, so that a Metal texture can be made over it;
//   - a slot acquired with no CPU lock (a GPU render writes the surface; nothing maps it);
//   - a read-only lock, for the tracer's PNGs;
//   - any number of slots (v2's has three), and the slot's pixel format (BGRA8 as v2's, or half-float RGBA to see
//     whether Metal renders into one; core accepts only BGRA8 and RGBA8 today);
//   - optionally, the capability file made once for a slot instead of once for every frame.
// What the real port needs of v2's bridge is this list.

#pragma once

#include "interface/interface.h"
#include "platform/platform.h"

#include <cstdint>
#include <memory>
#include <string>

namespace tracer {

class GpuBridge {
public:
    virtual ~GpuBridge() = default;
    // Slots of this size, made on the first call and again when the size changes. `generation` counts the makes: a
    // texture made over a slot of an older generation is stale.
    virtual bool resize(std::uint32_t widthPx, std::uint32_t heightPx, std::string& error) = 0;
    virtual std::uint64_t generation() const = 0;
    // The next slot to draw into. With `lock`, its pixels are mapped for writing until the commit (the CPU path);
    // without, nothing is mapped (the GPU path). `surface` is the slot's IOSurfaceRef.
    virtual bool acquire(bool lock, std::uint32_t& slot, void*& surface, std::uint8_t*& pixels, std::uint32_t& stride,
                         std::string& error) = 0;
    // The slot's pixels mapped read-only (the PNGs), and unmapped again.
    virtual bool lockRead(std::uint32_t slot, const std::uint8_t*& pixels, std::uint32_t& stride, std::string& error) = 0;
    virtual void unlockRead(std::uint32_t slot) = 0;
    // The NXIO capability for core, as v2's bridge writes it.
    virtual bool commitAndExport(std::uint32_t slot, std::uint64_t frame, float scale,
                                 nexus::core::interface::Surface& meta, nexus::core::platform::Handle& handle,
                                 std::string& error) = 0;
};

// `slots` IOSurfaces a size (v2's bridge has three). `halfFloat`: RGBA16F slots instead of BGRA8. `capPerSlot`: a
// slot's capability file is made once and its descriptor duplicated for each frame, where v2's bridge makes, writes
// and unlinks a temporary file for every frame.
std::unique_ptr<GpuBridge> makeGpuBridge(std::uint32_t slots, bool halfFloat, bool capPerSlot);

} // namespace tracer
