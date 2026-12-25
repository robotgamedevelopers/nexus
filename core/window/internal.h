// Internal backend contract for nexus core layer 8 (core/window/).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "window/window.h"

namespace nexus::core::window {

struct SurfaceBacking {
    virtual ~SurfaceBacking() = default;
};

struct BackendHost {
    virtual ~BackendHost() = default;
    virtual BackendKind kind() const noexcept = 0;
    virtual bool has_native_display() const noexcept = 0;
    virtual bool native_close_requested() const noexcept { return false; }
    virtual Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) = 0;
    virtual void close() = 0;
    virtual Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc,
                                  const std::uint8_t* rgba_pixels, platform::Handle native_handle) = 0;
    virtual Status present_surface(const SurfaceBacking* backing, const SurfaceDesc& desc,
                                   const WindowGeometry& geom, bool stretch) = 0;
    virtual void clear_surface() noexcept = 0;
    virtual void unwatch() noexcept {}
    virtual Status wait(const std::vector<platform::native_handle>&, FrameWake&) {
        return Status{Code::invalid, 0, "window wait: this host has no display to wait for"};
    }
    virtual Status poll_events(WindowEvent* out, std::size_t cap, std::size_t& out_count, WindowGeometry& in_out_geom) = 0;
    // The overlay's settings from the application, what it asks of the overlay, and what it is told; nothing elsewhere.
    virtual void configure_overlay(const OverlaySettings& settings) { (void)settings; }
    virtual void hide_overlay(bool hand_off) { (void)hand_off; }
    virtual void show_overlay() {}
    virtual void set_there(bool there) { (void)there; }
    virtual bool take_reopened() { return false; }
    virtual bool take_quit_asked() { return false; }
    virtual void on_terminate(std::function<void()> prepare) { (void)prepare; }
    virtual bool take_overlay_notice(OverlayNotice& out) { (void)out; return false; }
    // Whether the application has anything to draw for: not while its overlay is hidden.
    virtual bool wants_frames() const noexcept { return true; }
    // For an overlay's reveal (window/overlay.h): a tick of this number begins, before its poll_events; and a frame the
    // person may see was just presented, drawn in answer to tick `answers` (Overlay::kUnknownTick when it named none,
    // Overlay::kAnyTick for the rescue view's).
    virtual void tick_begins(std::uint64_t tick) noexcept { (void)tick; }
    virtual void frame_shown(std::uint64_t answers) { (void)answers; }
    virtual Status readback(const SurfaceBacking* backing, const SurfaceDesc& desc,
                            std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) = 0;
};

std::unique_ptr<BackendHost> make_backend_host();
std::unique_ptr<BackendHost> make_headless_backend_host();

inline void swizzle_rgba_bgra(const std::uint8_t* src, std::uint32_t src_stride,
                              std::uint8_t* dst, std::uint32_t dst_stride, std::uint32_t w, std::uint32_t h) noexcept {
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* s = src + static_cast<std::size_t>(y) * src_stride;
        std::uint8_t* d = dst + static_cast<std::size_t>(y) * dst_stride;
        for (std::uint32_t x = 0; x < w; ++x) {
            d[x * 4u + 0u] = s[x * 4u + 2u]; d[x * 4u + 1u] = s[x * 4u + 1u];
            d[x * 4u + 2u] = s[x * 4u + 0u]; d[x * 4u + 3u] = s[x * 4u + 3u];
        }
    }
}

inline void copy_rows_rgba(const std::uint8_t* src, std::uint32_t src_stride,
                           std::uint8_t* dst, std::uint32_t dst_stride, std::uint32_t w, std::uint32_t h) noexcept {
    const std::size_t row_bytes = static_cast<std::size_t>(w) * 4u;
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* s = src + static_cast<std::size_t>(y) * src_stride;
        std::uint8_t* d = dst + static_cast<std::size_t>(y) * dst_stride;
        for (std::size_t b = 0; b < row_bytes; ++b) d[b] = s[b];
    }
}

// `half_floats`: the host can show rgba16f from this surface; one that cannot refuses it rather than read it as bytes.
inline Status validate_surface_upload(const SurfaceDesc& desc, bool has_pixels, std::uint32_t& out_row_bytes, std::size_t& out_need,
                                      bool half_floats = false) noexcept {
    if (desc.format == PixelFormat::rgba16f && !half_floats)
        return Status{Code::invalid, 0, "surface upload: this host shows no half-float surface"};
    if (desc.width_px == 0 || desc.height_px == 0 || desc.width_px > kMaxSurfaceDimension || desc.height_px > kMaxSurfaceDimension)
        return Status{Code::invalid, 0, "surface upload: dimensions out of bounds"};
    const std::uint64_t rb = static_cast<std::uint64_t>(desc.width_px) * bytes_per_pixel(desc.format);
    const std::uint64_t need = rb * static_cast<std::uint64_t>(desc.height_px);
    if (rb > 0x7fffffffull || need > 0x7fffffffull) return Status{Code::too_long, 0, "surface upload: byte size overflow"};
    if (has_pixels) {
        if (desc.stride < rb) return Status{Code::invalid, 0, "surface upload: stride smaller than row bytes"};
        if (static_cast<std::uint64_t>(desc.height_px - 1u) * static_cast<std::uint64_t>(desc.stride) + rb > 0x7fffffffull)
            return Status{Code::too_long, 0, "surface upload: strided buffer overflow"};
    }
    out_row_bytes = static_cast<std::uint32_t>(rb);
    out_need = static_cast<std::size_t>(need);
    return Status{};
}

}  // namespace nexus::core::window
