// Cross-OS shared surface bridge for Nexus v2 libnexus_application:
//   - macOS: triple-buffered IOSurfaceRef + Mach port RPC server matching core::window::AppleHost ("NXIO")
//   - Linux: triple-buffered memfd_create/shm mmap matching core::window::LinuxHost
#pragma once

#include "interface/interface.h"
#include "platform/platform.h"

#include <cstdint>
#include <memory>
#include <string>

namespace nexus::app::application {

inline constexpr std::size_t kBridgeSlotCount = 3;

// What a surface's pixels are.
enum class SurfaceDepth : std::uint8_t {
    bgra8,    // 8 bits a channel, sRGB
    rgba16f,  // half floats, extended sRGB: light brighter than white, for a display that shows it (macOS)
};

// A slot for the GPU to draw into (macOS): the IOSurface itself, not locked for the CPU. `generation` changes when the
// bridge makes its slots again (a new size or depth), so whoever keeps a texture over a slot knows to make another.
struct GpuSlot {
    std::uint32_t slot = 0;
    void* io_surface = nullptr;  // an IOSurfaceRef, the bridge's
    std::uint64_t generation = 0;
};

class SurfaceBridge {
public:
    virtual ~SurfaceBridge() = default;

    [[nodiscard]] virtual bool init(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) = 0;
    [[nodiscard]] virtual bool resize(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) = 0;
    // As above, at this depth from now on. False where the platform has no surface of that depth.
    [[nodiscard]] virtual bool resize_to(std::uint32_t width_px, std::uint32_t height_px, SurfaceDepth depth, std::string& out_error) {
        if (depth == SurfaceDepth::bgra8) return resize(width_px, height_px, out_error);
        out_error = "no half-float surfaces here";
        return false;
    }
    // The next slot for the GPU. commit_and_export it once the GPU has finished: core shows it from then on.
    [[nodiscard]] virtual bool acquire_gpu_slot(GpuSlot& out, std::string& out_error) {
        (void)out;
        out_error = "no GPU surfaces here";
        return false;
    }
    // The next slot for the CPU, its rows BGRA8, whatever is in it now.
    [[nodiscard]] virtual bool acquire_write_slot(
        std::uint32_t& out_slot,
        std::uint8_t*& out_bgra,
        std::uint32_t& out_stride,
        std::string& out_error) = 0;
    [[nodiscard]] virtual bool commit_and_export(
        std::uint32_t slot,
        std::uint64_t frame_seq,
        float scale,
        core::interface::Surface& out_meta,
        core::platform::Handle& out_handle,
        std::string& out_error) = 0;
    virtual void shutdown() = 0;

    [[nodiscard]] virtual std::uint32_t width_px() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t height_px() const noexcept = 0;
};

[[nodiscard]] std::unique_ptr<SurfaceBridge> make_surface_bridge();

} // namespace nexus::app::application
