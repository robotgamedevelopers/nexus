// The GPU frame (gpu_frame.h) on this Mac's Metal device, with no window: the picture in the IOSurface is the CPU
// renderer's, a surface the bridge made again gets a texture of its own, and warming makes every pipeline the window
// draws with. A Mac without Metal (a virtual machine) says so and passes: the window there is drawn on the CPU.
#include "gpu_frame.h"

#include "app/application/surface_bridge.h"

#include <IOSurface/IOSurface.h>

#include "pr/draw_select.h"
#include "pr/geom.h"
#include "pr/gpu_select.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace nexus::app::window_prax;
namespace na = nexus::app::application;

namespace {

int failures = 0;
bool check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "gpu_frame_test: FAILED: %s\n", what.c_str());
        ++failures;
    }
    return ok;
}

PrDrawList* picture() {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 400, 240}, {.color = PrColor{0.1f, 0.1f, 0.12f, 1.0f}});
    prDrawListCornerRect(list, prCornerRectRound(PrRect{20, 20, 200, 120}, 16), {.color = PrColor{0.2f, 0.5f, 0.9f, 1.0f}});
    prDrawListRect(list, PrRect{100, 60, 360, 200}, {.color = PrColor{0.9f, 0.3f, 0.2f, 0.5f}});
    return list;
}

struct Difference { int worst = 0; int over8 = 0; };

Difference compare(void* io_surface, const std::vector<std::uint8_t>& cpu, std::uint32_t w, std::uint32_t h) {
    const auto surface = static_cast<IOSurfaceRef>(io_surface);
    Difference d;
    IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
    const auto* base = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(surface));
    const std::size_t stride = IOSurfaceGetBytesPerRow(surface);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w * 4u; ++x) {
            const int off = std::abs(int(base[y * stride + x]) - int(cpu[(std::size_t(y) * w * 4u) + x]));
            if (off > d.worst) d.worst = off;
            if (off > 8) ++d.over8;
        }
    }
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
    return d;
}

std::vector<std::uint8_t> on_cpu(const PrDrawList* list, std::uint32_t w, std::uint32_t h) {
    std::vector<std::uint8_t> bgra(std::size_t(w) * h * 4u, 0);
    PrGpuDevice* memory = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
    PrDrawRenderer* renderer = nullptr;
    const PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    check(prDrawRendererCreate(PrDrawRendererBackend_Cpu, memory, &options, &renderer) == PrStatus_Ok, "the CPU renderer");
    const PrPixels pixels{bgra.data(), std::size_t(w) * 4u, PrUVec2{w, h}};
    check(prDrawRendererRenderPixels(renderer, list, pixels, PrPixelFormat_Bgra8) == PrStatus_Ok, "the CPU's picture");
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(memory);
    return bgra;
}

std::string undrawn(const PrDrawStats& stats) {
    // The pipelines a window's draws use. The others are for blend modes and filters, which the window's look has none of.
    static const char* const wanted[] = {"basic", "basic clipped", "layer", "layer clipped", "image", "image clipped",
                                         "round", "round clipped", "shadow", "shadow clipped", "opaque", "general"};
    std::string missing;
    for (const char* name : wanted) {
        bool drawn = false;
        for (std::uint32_t i = 0; i < stats.pipelineCount; ++i) {
            const PrStringView n = stats.pipelines[i].name;
            if (n.size == std::strlen(name) && std::memcmp(n.data, name, n.size) == 0) drawn = stats.pipelines[i].draws > 0;
        }
        if (!drawn) missing += std::string(missing.empty() ? "" : ", ") + name;
    }
    return missing;
}

}  // namespace

int main() {
    std::string error;
    auto gpu = GpuFrame::create(error);
    if (!gpu) {
        std::printf("gpu_frame_test: no Metal here (%s): nothing to test\n", error.c_str());
        return 0;
    }
    if (!check(gpu->start(nullptr, error), "start: " + error)) return 1;
    for (const bool half : {false, true}) {
        check(gpu->warm(half, error), "warm: " + error);
        const std::string missing = undrawn(gpu->stats());
        check(missing.empty(), "warming leaves pipelines to the first frame that needs them: " + missing);
    }

    auto bridge = na::make_surface_bridge();
    PrDrawList* list = picture();
    std::uint64_t first_generation = 0;
    for (const auto& [w, h] : {std::pair{400u, 240u}, std::pair{401u, 240u}}) {   // 401: rows padded by the system
        if (!check(bridge->resize_to(w, h, na::SurfaceDepth::bgra8, error), "resize: " + error)) break;
        const auto cpu = on_cpu(list, w, h);
        for (int frame = 0; frame < 4; ++frame) {   // round the slots and over the first again
            na::GpuSlot slot;
            if (!check(bridge->acquire_gpu_slot(slot, error), "slot: " + error)) break;
            check(gpu->draw(list, GpuTarget{slot.slot, slot.io_surface, slot.generation, false}, error), "draw: " + error);
            const Difference d = compare(slot.io_surface, cpu, w, h);
            // The two renderers differ along rounded edges alone (tracer 2: never by more than 64, under 1.3% of pixels).
            check(d.worst <= 64 && d.over8 < int(w * h * 4u / 50u),
                  "the GPU's picture is not the CPU's: worst " + std::to_string(d.worst) + ", over 8: " + std::to_string(d.over8));
            nexus::core::interface::Surface meta;
            nexus::core::platform::Handle handle;
            check(bridge->commit_and_export(slot.slot, std::uint64_t(frame) + 1, 1.0f, meta, handle, error), "commit: " + error);
            check(handle.valid() && meta.width_px == w && meta.stride >= w * 4u && meta.format == 2u, "the frame core is told of");
            if (first_generation == 0) first_generation = slot.generation;
            else if (w == 401u) check(slot.generation != first_generation, "a new size makes new slots");
        }
    }

    // Half floats hold light brighter than white.
    PrDrawList* bright = prDrawListCreate();
    prDrawListRect(bright, PrRect{0, 0, 64, 64}, {.color = PrColor{2.0f, 2.0f, 2.0f, 1.0f}});
    na::GpuSlot slot;
    check(bridge->resize_to(64, 64, na::SurfaceDepth::rgba16f, error) && bridge->acquire_gpu_slot(slot, error), "half: " + error);
    check(gpu->draw(bright, GpuTarget{slot.slot, slot.io_surface, slot.generation, true}, error), "half draw: " + error);
    const auto surface = static_cast<IOSurfaceRef>(slot.io_surface);
    IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
    const float red = static_cast<const __fp16*>(IOSurfaceGetBaseAddress(surface))[0];
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
    check(red > 1.9f && red < 2.1f, "a colour twice as bright as white came out as " + std::to_string(red));
    nexus::core::interface::Surface meta;
    nexus::core::platform::Handle handle;
    check(bridge->commit_and_export(slot.slot, 9, 1.0f, meta, handle, error) &&
              meta.format == nexus::core::interface::surface_format::rgba16f &&
              meta.color_space == nexus::core::interface::color_space::extended_srgb, "the half-float frame core is told of");
    std::uint32_t index = 0, stride = 0;
    std::uint8_t* bgra = nullptr;
    check(!bridge->acquire_write_slot(index, bgra, stride, error), "the CPU is not given a half-float slot as bytes");

    prDrawListRelease(bright);
    prDrawListRelease(list);
    if (failures == 0) std::printf("gpu_frame_test: ok\n");
    return failures == 0 ? 0 : 1;
}
