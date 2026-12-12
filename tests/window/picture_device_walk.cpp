// A pending source crosses a device loss. Use real memory devices with no task pool so that
// a worker touching the cache is visible in its counters immediately. No clock or GPU.
#include "view.h"
#include "pr/gpu_memory.h"
#include "pr/texture_cache.h"

#include <fstream>
#include <string_view>

int main(int argc, char** argv) {
    // SIMPLEWALK: the seed selects when the source opens, followed by <steps> complete loss cycles.
    if (argc != 4 && argc != 5) return 2;
    const int phase = std::stoi(argv[1]);
    const int steps = std::stoi(argv[2]);
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-worker";
    if (phase < 1 || phase > 3 || steps < 1 || (argc == 5 && !faulty)) return 2;
    using Device = std::unique_ptr<PrGpuDevice, decltype(&prGpuDeviceDestroy)>;
    Device device(prGpuMemoryCreate(nullptr), prGpuDeviceDestroy);
    if (!device) return 1;
    auto desc = prTextureCacheDescDefault(device.get());
    std::unique_ptr<PrTextureCache, decltype(&prTextureCacheDestroy)> cache(
        prTextureCacheCreate(&desc), prTextureCacheDestroy);
    if (!cache) return 1;

    // A synthetic 2 x 2 RGBA PNG.
    constexpr unsigned char png[] = {
        137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 2,
        0, 0, 0, 2, 8, 6, 0, 0, 0, 114, 182, 13, 36, 0, 0, 0, 17, 73, 68, 65,
        84, 120, 156, 99, 248, 111, 100, 243, 31, 132, 25, 96, 12, 0, 87, 46, 9, 177, 142, 41,
        34, 252, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130,
    };
    const auto bytes = std::make_shared<const std::string>(reinterpret_cast<const char*>(png), sizeof png);
    nexus::PictureLoads loads;
    std::function<void()> job;
    loads.runner = [&](auto load) { job = std::move(load); };
    const auto picture = loads.want(bytes);
    if (!picture || picture->done || !job) return 1;
    std::ofstream out(argv[3]);
    out << "---- MODULE PictureDeviceTraceData ----\nTrace == <<\n";
    bool first = true;
    const auto record = [&](const char* op) {
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", opened |-> "
            << (picture->source ? "TRUE" : "FALSE")
            << ", loads |-> " << prTextureCacheInfo(cache.get()).realizations << "]";
        first = false;
    };
    const auto draw = [&] {
        PrTextureRegion region{};
        const auto* source = picture->source;
        return source && prTextureCacheRealize(cache.get(), source,
            prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &region) == PrTextureCacheState_Ready;
    };
    const auto complete = [&] {
        job();
        job = {};
        loads.poll();
        if (faulty) (void)draw();    // old eager realization before the frame's ask
        record("open");
    };
    for (int i = 0; i < steps; ++i) {
        record("begin");
        if (!i && phase == 1) complete();
        prTextureCacheSetDevice(cache.get(), nullptr);
        device.reset();
        record("detach");
        if (!i && phase == 2) complete();
        device.reset(prGpuMemoryCreate(nullptr));
        if (!device) return 1;
        prTextureCacheSetDevice(cache.get(), device.get());
        record("restore");
        if (!i && phase == 3) complete();
        for (int j = 0; j < 2; ++j) {
            if (!draw()) return 1;
            record("draw");
        }
    }
    out << "\n>>\n====\n";
    return out && loads.started() == 1 ? 0 : 1;
}
