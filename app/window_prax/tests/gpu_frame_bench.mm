// How long the window child works on a frame drawn by the GPU (roadmap row 4.10; the audit's page 16 measured the
// tracer this way): the tree given, laid out, drawn into the surface and committed to core's side, with no window and
// no screen. The tree is a page full of text whose last line grows, as a reply does, with a tab strip's worth of
// buttons over it; so every frame lays out and draws anew. Each size runs in 8 bits a channel and in half floats.
//
//   app_window_prax_gpu_bench [frames] [WIDTHxHEIGHT@SCALE ...]
//
// It fails when a size's 95th percentile is over a 120 Hz display's interval, 8.3 ms. Nightly, and by hand on a quiet
// Mac: the figures are this machine's.
#include "prax_painter.h"

#include "app/application/surface_bridge.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <string>
#include <vector>

using namespace nexus::app;

namespace {

std::string page(int frame) {
    std::string tree = R"({"kind":"panel","key":"window","background":"app","width_percent":100,"height_percent":100,"children":[{"kind":"column","key":"page","children":[{"kind":"row","key":"head","children":[)";
    for (int i = 0; i < 9; ++i) {
        tree += std::string(i > 0 ? "," : "") + R"({"kind":"button","key":"tab)" + std::to_string(i) + R"(","text":"Tab )" + std::to_string(i) + "\"}";
    }
    tree += "]}";
    for (int line = 0; line < 60; ++line) {
        tree += R"(,{"kind":"label","key":"line)" + std::to_string(line) + R"(","text":"The quick brown fox jumps over the lazy dog, line )" +
                std::to_string(line);
        if (line == 59) tree += " " + std::string(static_cast<std::size_t>(frame % 80), 'x');
        tree += "\"}";
    }
    return tree + "]}]}";
}

}  // namespace

int main(int argc, char** argv) {
    const int frames = argc > 1 ? std::max(20, std::atoi(argv[1])) : 300;
    std::vector<std::string> sizes;
    for (int i = 2; i < argc; ++i) sizes.emplace_back(argv[i]);
    if (sizes.empty()) sizes = {"2000x1560@2", "3024x1964@2", "5120x2880@2"};

    auto painter = window_prax::make_prax_painter();
    if (!painter->draws_on_gpu()) {
        std::printf("gpu_frame_bench: no Metal here: nothing to measure\n");
        return 0;
    }
    auto bridge = application::make_surface_bridge();
    bool within = true;
    double time_s = 1.0;
    for (const std::string& size : sizes) {
        unsigned width = 0, height = 0;
        float scale = 0.0f;
        if (std::sscanf(size.c_str(), "%ux%u@%f", &width, &height, &scale) != 3 || width == 0 || height == 0 || !(scale > 0.0f)) {
            std::fprintf(stderr, "gpu_frame_bench: a size is WIDTHxHEIGHT@SCALE, not %s\n", size.c_str());
            return 2;
        }
        for (const auto depth : {application::SurfaceDepth::bgra8, application::SurfaceDepth::rgba16f}) {
            const bool half = depth == application::SurfaceDepth::rgba16f;
            std::vector<double> work;
            double first = 0.0;
            for (int frame = 0; frame <= frames; ++frame) {
                const std::string tree = page(frame);
                time_s += 1.0 / 120.0;
                std::string error;
                engine::WindowPainter::Events events;
                application::GpuSlot slot;
                nexus::core::interface::Surface meta;
                nexus::core::platform::Handle handle;
                const auto began = std::chrono::steady_clock::now();
                bool ok = painter->show(R"({"variant":"dark"})", tree, error) &&
                          bridge->resize_to(width, height, depth, error) && bridge->acquire_gpu_slot(slot, error);
                if (ok) {
                    const engine::FrameSurface surface{slot.slot, slot.io_surface, slot.generation, half};
                    engine::WindowPaint paint;
                    paint.time_s = time_s;
                    paint.width_px = width;
                    paint.height_px = height;
                    paint.scale = scale;
                    paint.surface = &surface;
                    if (half) paint.headroom = paint.potential_headroom = 2.0f;
                    ok = painter->paint(paint, events, error) &&
                         bridge->commit_and_export(slot.slot, static_cast<std::uint64_t>(frame) + 1, scale, meta, handle, error);
                }
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
                if (!ok) {
                    std::fprintf(stderr, "gpu_frame_bench: %s: %s\n", size.c_str(), error.c_str());
                    return 1;
                }
                if (frame == 0) first = ms;   // the surfaces and, once for each depth, the pipelines
                else work.push_back(ms);
            }
            std::sort(work.begin(), work.end());
            const double p95 = work[work.size() * 95 / 100];
            within = within && p95 < 8.3;
            std::printf("GPU FRAME %s %s: work mean %.2f p50 %.2f p95 %.2f max %.2f ms over %zu frames; the first %.1f ms%s\n",
                        size.c_str(), half ? "half floats" : "8 bits", std::accumulate(work.begin(), work.end(), 0.0) / double(work.size()),
                        work[work.size() / 2], p95, work.back(), work.size(), first, p95 < 8.3 ? "" : " OVER 8.3 ms");
        }
    }
    return within ? 0 : 1;
}
