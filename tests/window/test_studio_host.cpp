// Headless verification of studio_host.cpp's real GPU/recovery and surface-tracking code on Prax's memory GPU backend
// (V2-PORT-PLAN.md, Slice N1b): device ready, a frame, lost-device recovery, and surface change.

#include <cstdio>

#include "pr/draw_list.h"
#include "pr/font_set.h"
#include "pr/gpu_memory.h"
#include "pr/kit.h"
#include "pr/kit_box.h"
#include "pr/kit_theme.h"
#include "pr/layout_tree.h"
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

struct TestEnv {
    bool readyFired = false;
    bool injectLost = false;
    int closeCallbacks = 0;
    int applySurfaceCalls = 0;
    PrStatus applySurfaceStatus = PrStatus_Ok;
    void* appliedHandle = nullptr;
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

void testRealStudioHostLifecycle() {
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    CHECK(shaper != nullptr);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrLayoutTreeDesc treeDesc{.shaper = shaper, .targetPixelRatio = 1.0f};
    PrLayoutTree* tree = prLayoutTreeCreate(&treeDesc);
    PrUi* ui = nexus::createUi(tree);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, fonts);
    PrKit* kit = prKitCreate(ui, &theme);

    TestEnv env;
    nexus::NexusStudioHostGpu gpu{};
    PrTextureCacheDesc cacheDesc = prTextureCacheDescDefault(nullptr);
    gpu.textures = prTextureCacheCreate(&cacheDesc);
    CHECK(gpu.textures != nullptr);
    prKitSetTextures(kit, gpu.textures);

    nexus::NexusStudioHostGpuHooks hooks{};
    hooks.ctx = &env;
    hooks.rendererBackend = PrDrawRendererBackend_Cpu;
    hooks.createDevice = [](void* ctx) -> PrGpuDevice* {
        auto* e = static_cast<TestEnv*>(ctx);
        PrGpuDeviceOptions opts = prGpuDeviceOptionsDefault();
        opts.ready = [](void* rctx, PrGpuDevice*) { static_cast<TestEnv*>(rctx)->readyFired = true; };
        opts.readyContext = e;
        return prGpuMemoryCreate(&opts);
    };
    hooks.isLost = [](void* ctx, const PrGpuDevice* dev) -> bool {
        return static_cast<TestEnv*>(ctx)->injectLost || prGpuDeviceIsLost(dev);
    };
    hooks.onCloseGpu = [](void* ctx) { ++static_cast<TestEnv*>(ctx)->closeCallbacks; };

    const auto applySurface = [](void* ctx, PrSurface s) -> PrStatus {
        auto* e = static_cast<TestEnv*>(ctx);
        ++e->applySurfaceCalls;
        e->appliedHandle = s.handle;
        return e->applySurfaceStatus;
    };

    // 1. Device creation & ready on memory GPU backend via studio_host.cpp
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks) == nexus::NexusStudioHostGpuStep::Ready);
    CHECK(env.readyFired);
    CHECK(gpu.device != nullptr);
    CHECK(gpu.renderer != nullptr);
    CHECK(gpu.deviceCreates == 1);
    CHECK(gpu.deviceDestroys == 0);

    // 2. First frame + surface tracking
    int surfaceA = 1;
    CHECK(nexus::nexusStudioHostFollowSurface(&gpu, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurface, &env)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(gpu.surfaceUpdates == 1);
    CHECK(env.appliedHandle == &surfaceA);
    runFrame(ui, kit, gpu.textures, 1000.0);
    gpu.presentedOnce = true;

    // 3. Lost-device recovery via studio_host.cpp: destroys old device/renderer and creates fresh ones
    env.readyFired = false;
    env.injectLost = true;
    // On the recovery step, once closeGpu runs, the new device is healthy:
    hooks.createDevice = [](void* ctx) -> PrGpuDevice* {
        auto* e = static_cast<TestEnv*>(ctx);
        e->injectLost = false;
        PrGpuDeviceOptions opts = prGpuDeviceOptionsDefault();
        opts.ready = [](void* rctx, PrGpuDevice*) { static_cast<TestEnv*>(rctx)->readyFired = true; };
        opts.readyContext = e;
        return prGpuMemoryCreate(&opts);
    };
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks) == nexus::NexusStudioHostGpuStep::Ready);
    CHECK(env.readyFired);
    CHECK(env.closeCallbacks == 1);
    CHECK(gpu.deviceDestroys == 1);
    CHECK(gpu.deviceCreates == 2);
    CHECK(gpu.device != nullptr);
    CHECK(gpu.renderer != nullptr);
    runFrame(ui, kit, gpu.textures, 1000.016);

    // 4. Surface change: null surface skips; same surface is a no-op update; new surface updates presenter;
    //    InvalidState from presenter skips frame cleanly.
    CHECK(nexus::nexusStudioHostFollowSurface(&gpu, PrSurface{PrSurfaceKind_AndroidWindow, nullptr}, applySurface, &env)
        == nexus::NexusStudioHostSurfaceStep::Skip);
    CHECK(nexus::nexusStudioHostFollowSurface(&gpu, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurface, &env)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    const int updatesAfterA = gpu.surfaceUpdates;
    CHECK(nexus::nexusStudioHostFollowSurface(&gpu, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurface, &env)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(gpu.surfaceUpdates == updatesAfterA);
    int surfaceB = 2;
    CHECK(nexus::nexusStudioHostFollowSurface(&gpu, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurface, &env)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(gpu.surfaceUpdates == updatesAfterA + 1);
    CHECK(env.appliedHandle == &surfaceB);

    env.applySurfaceStatus = PrStatus_InvalidState;
    CHECK(nexus::nexusStudioHostFollowSurface(&gpu, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurface, &env)
        == nexus::NexusStudioHostSurfaceStep::Skip);

    // 5. Device lost before ever presenting fails cleanly instead of looping
    gpu.presentedOnce = false;
    env.injectLost = true;
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks) == nexus::NexusStudioHostGpuStep::Failed);

    nexus::nexusStudioHostCloseGpu(&gpu, &hooks);
    CHECK(gpu.device == nullptr && gpu.renderer == nullptr);
    prTextureCacheDestroy(gpu.textures);
    prKitDestroy(kit);
    nexus::destroyUi(ui);
    prLayoutTreeDestroy(tree);
    prFontSetDestroy(fonts);
    prTextShaperDestroy(shaper);
}

} // namespace

int main() {
    testRealStudioHostLifecycle();
    if (gFailures != 0) {
        std::fprintf(stderr, "test_studio_host: %d failure(s)\n", gFailures);
        return 1;
    }
    return 0;
}
