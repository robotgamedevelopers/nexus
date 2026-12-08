// Software BGRA8 rasterizer for Nexus A11 RenderedFrame + OverlayController zoom/fade
// into IOSurface / shm buffers presented by Core L9 DisplayRuntime.
#pragma once

#include "widget_renderer.h"

#include <cstdint>
#include <string_view>

namespace nexus::app::application {

struct RasterOverlayParams {
    bool visible = true;
    float alpha = 1.0f;
    float zoom = 1.0f;
    std::uint32_t accent_rgba = 0x5CB4EFFFu;
    std::uint32_t background_rgba = 0x0B0F17FFu;
};

void rasterize_frame_bgra8(
    const window::RenderedFrame& frame,
    std::uint32_t width_px,
    std::uint32_t height_px,
    float scale,
    const RasterOverlayParams& overlay,
    std::uint8_t* dst_bgra,
    std::uint32_t dst_stride_bytes) noexcept;

} // namespace nexus::app::application
