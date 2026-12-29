// The Prax window's frame on the GPU (roadmap row 4.10): Prax's Metal renderer draws a draw list straight into the
// IOSurface core shows, from the window child, which has no window of its own. Prax is not changed for it: everything
// here is in its public headers, and the one Metal call made is the texture over the surface. The second window tracer
// proved the way and measured it (docs/design/audit-2026-12-22/16-window-tracers.md).
//
// macOS only: elsewhere the window is drawn by Prax's CPU renderer into shared memory (prax_window.cpp).
#pragma once

#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"

#include <cstdint>
#include <memory>
#include <string>

namespace nexus::app::window_prax {

// The surface a frame is drawn into: one slot of the surface bridge (app/application/surface_bridge.h GpuSlot).
struct GpuTarget {
    std::uint32_t slot = 0;
    void* io_surface = nullptr;    // an IOSurfaceRef, BGRA8 or, with `half_float`, RGBA16F
    std::uint64_t generation = 0;  // another one: the bridge made its slots again
    bool half_float = false;       // light brighter than white: the pixels are extended sRGB
};

class GpuFrame {
public:
    // Metal's device for the window. Null, with the reason, on a machine without one: the window is drawn on the CPU.
    static std::unique_ptr<GpuFrame> create(std::string& error);
    ~GpuFrame();
    GpuFrame(const GpuFrame&) = delete;
    GpuFrame& operator=(const GpuFrame&) = delete;

    // Lets go of the renderer and of every surface, before the glyph decoder and the texture cache they drew with go.
    void stop();

    // The device, for the window's texture cache, which must be on the one its frames are drawn with.
    PrGpuDevice* device() const noexcept;

    // The renderer, drawing glyphs that are pictures with `glyphs` (null: none), which must outlive this. Once.
    bool start(PrDrawGlyphDecoder* glyphs, std::string& error);
    bool started() const noexcept;

    // Makes the pipelines the window draws with, for surfaces of that depth, before a frame needs one: made on first
    // use, each held its frame up for 55 to 285 ms, after every install, update of the app and update of macOS. A small
    // picture that needs each of them is drawn where nobody sees it. A few hundred milliseconds then; nothing later,
    // for Metal keeps what it compiled.
    bool warm(bool half_float, std::string& error);

    // Draws the list over the whole of the surface and returns once the GPU has finished, so that what core is then
    // told of is whole. False with the reason when nothing was drawn.
    // The list is kept until the next draw, as Prax asks (prDrawFramePrepare).
    bool draw(PrDrawList* list, const GpuTarget& target, std::string& error);

    // Of the last draw or warm: what Prax counted, and Metal's own seconds.
    const PrDrawStats& stats() const noexcept;
    double gpu_seconds() const noexcept;

private:
    GpuFrame();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app::window_prax
