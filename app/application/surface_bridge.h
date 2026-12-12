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
inline constexpr std::uint32_t kMaxSurfaceDimensionPx = 16384u;
inline constexpr std::size_t kMaxSurfaceSlotBytes = 256u * 1024u * 1024u;

class SurfaceBridge {
public:
    virtual ~SurfaceBridge() = default;

    [[nodiscard]] virtual bool init(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) = 0;
    [[nodiscard]] virtual bool resize(std::uint32_t width_px, std::uint32_t height_px, std::string& out_error) = 0;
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
