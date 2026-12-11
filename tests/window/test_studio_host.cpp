// Headless verification of the studio_host GPU/frame lifecycle on Prax's memory GPU backend
// (V2-PORT-PLAN.md, Slice N1b): device ready, a frame, lost-device recovery, and surface change.

#include <cstdio>
#include <cstdlib>

#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/kit.h"
#include "pr/kit_box.h"
#include "pr/kit_theme.h"
#include "pr/layout_tree.h"
#include "pr/surface.h"
#include "pr/text.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/text_select.h"
#endif

#include "prax_compat.h"
#include "studio_host/studio_host.h"
#include "ui_compositor.h"

namespace {

int gFailures = 0;

void check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::fprintf(stderr, "test_studio_host.cpp:%d: FAILED: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

struct HeadlessHost {
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrTextureCache* textures = nullptr;
    bool readyFired = false;
    int presenterCreates = 0;
    void* activeSurfaceHandle = nullptr;

    void openDevice() {
        PrGpuDeviceOptions opts = prGpuDeviceOptionsDefault();
        opts.ready = [](void* ctx, PrGpuDevice*) { static_cast<HeadlessHost*>(ctx)->readyFired = true; };
        opts.readyContext = this;
        device = prGpuMemoryCreate(&opts);
        CHECK(device != nullptr);
        if (device != nullptr) {
            CHECK(prGpuDeviceIsReady(device));
            CHECK(!prGpuDeviceIsLost(device));
            CHECK(prDrawRendererCreate(PrDrawRendererBackend_Cpu, device, nullptr, &renderer) == PrStatus_Ok);
            CHECK(renderer != nullptr);
            if (textures != nullptr)
                prTextureCacheSetDevice(textures, device);
        }
    }

    void closeDevice() {
        if (textures != nullptr)
            prTextureCacheSetDevice(textures, nullptr);
        prDrawRendererDestroy(renderer);
        renderer = nullptr;
        prGpuDeviceDestroy(device);
        device = nullptr;
        activeSurfaceHandle = nullptr;
    }

    // Mirrors studio_host's surface tracking across Android pause/resume:
    // null handle -> skip frame; unchanged handle -> keep presenter; new handle -> recreate presenter.
    bool followSurface(PrSurface surface) {
        if (surface.handle == nullptr)
            return false;
        if (activeSurfaceHandle != surface.handle) {
            activeSurfaceHandle = surface.handle;
            ++presenterCreates;
        }
        return true;
    }
};

void runFrame(PrUi* ui, PrKit* kit, PrTextureCache* textures, double time) {
    PrUiFrameDesc desc{};
    desc.time = time;
    desc.delta = 1.0 / 60.0;
    desc.extent = PrVec2{800, 600};
    desc.display = prAppDisplayDefault();
#if !NEXUS_PRAX_IS_UPSTREAM
    desc.maxRounds = 4;
#else
    prUiSetRoundLimit(ui, 4);
#endif
    prUiFrame(ui, &desc, [](void* ctx, PrUi*, const PrUiRound*) {
        auto* k = static_cast<PrKit*>(ctx);
        prKitBox(k, kPrLayoutNodeNone, {}, {.place = {.width = prKitPercent(100), .height = prKitPercent(100)}});
    }, kit);
    PrDrawList* list = prDrawListCreate();
#if NEXUS_PRAX_IS_UPSTREAM
    prLayoutCompositorPlay(prUiCompositor(ui), 0, prAffine2Identity(), list);
#else
    prLayoutCompositorPlay(prUiCompositor(ui), 0, list);
#endif
    prDrawListRelease(list);
    prTextureCacheTrim(textures);
}

void testDeviceReadyFrameRecoveryAndSurfaceChange() {
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    CHECK(shaper != nullptr);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrLayoutTreeDesc treeDesc{.shaper = shaper, .targetPixelRatio = 1.0f};
    PrLayoutTree* tree = prLayoutTreeCreate(&treeDesc);
    PrUi* ui = nexus::createUi(tree);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, fonts);
    PrKit* kit = prKitCreate(ui, &theme);

    HeadlessHost host;
    PrTextureCacheDesc cacheDesc = prTextureCacheDescDefault(nullptr);
    host.textures = prTextureCacheCreate(&cacheDesc);
    CHECK(host.textures != nullptr);
    prKitSetTextures(kit, host.textures);

    // 1. Device ready on memory GPU backend
    host.openDevice();
    CHECK(host.readyFired);

    // 2. First frame
    int surfaceA = 1;
    CHECK(host.followSurface(PrSurface{PrSurfaceKind_Wayland, &surfaceA}));
    CHECK(host.presenterCreates == 1);
    runFrame(ui, kit, host.textures, 1000.0);

    // 3. Lost-device recovery: tear down GPU objects, recreate device/renderer, run another frame
    host.readyFired = false;
    host.closeDevice();
    host.openDevice();
    CHECK(host.readyFired);
    CHECK(host.followSurface(PrSurface{PrSurfaceKind_Wayland, &surfaceA}));
    CHECK(host.presenterCreates == 2);
    runFrame(ui, kit, host.textures, 1000.016);

    // 4. Surface change: pause (null surface) skips frame; same surface keeps presenter; new surface recreates
    CHECK(!host.followSurface(PrSurface{PrSurfaceKind_AndroidWindow, nullptr}));
    CHECK(host.presenterCreates == 2);
    CHECK(host.followSurface(PrSurface{PrSurfaceKind_Wayland, &surfaceA}));
    CHECK(host.presenterCreates == 2);
    int surfaceB = 2;
    CHECK(host.followSurface(PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}));
    CHECK(host.presenterCreates == 3);
    runFrame(ui, kit, host.textures, 1000.033);

    host.closeDevice();
    prTextureCacheDestroy(host.textures);
    prKitDestroy(kit);
    nexus::destroyUi(ui);
    prLayoutTreeDestroy(tree);
    prFontSetDestroy(fonts);
    prTextShaperDestroy(shaper);
}

} // namespace

int main() {
    testDeviceReadyFrameRecoveryAndSurfaceChange();
    if (gFailures != 0) {
        std::fprintf(stderr, "test_studio_host: %d failure(s)\n", gFailures);
        return 1;
    }
    return 0;
}
