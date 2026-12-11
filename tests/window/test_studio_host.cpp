// Headless verification of studio_host.cpp's real GPU/recovery, status propagation, and per-window surface-tracking
// code on Prax's memory GPU backend (V2-PORT-PLAN.md, Slice N1b).

#include <cstdio>
#include <initializer_list>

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
    bool simulateLossOnCreate = false;
    bool returnNullDevice = false;
    PrStatus injectedLostStatus = PrStatus_Ok;
    PrStatus rendererCreateStatus = PrStatus_Ok;
    int closeCallbacks = 0;
    int applySurfaceCalls = 0;
    PrStatus applySurfaceStatus = PrStatus_Ok;
    void* appliedHandle = nullptr;
    nexus::NexusStudioHostSurface* resetSurface1 = nullptr;
    nexus::NexusStudioHostSurface* resetSurface2 = nullptr;
};

nexus::NexusStudioHostGpuHooks makeMemoryHooks(TestEnv* env) {
    nexus::NexusStudioHostGpuHooks hooks{};
    hooks.ctx = env;
    hooks.rendererBackend = PrDrawRendererBackend_Cpu;
    hooks.createDevice = [](void* ctx) -> PrGpuDevice* {
        auto* e = static_cast<TestEnv*>(ctx);
        if (e->returnNullDevice)
            return nullptr;
        PrGpuDeviceOptions opts = prGpuDeviceOptionsDefault();
        opts.ready = [](void* rctx, PrGpuDevice*) { static_cast<TestEnv*>(rctx)->readyFired = true; };
        opts.readyContext = e;
        PrGpuDevice* dev = prGpuMemoryCreate(&opts);
        if (dev != nullptr && e->simulateLossOnCreate)
            prGpuDeviceSimulateLoss(dev);
        return dev;
    };
    hooks.isLost = [](void* ctx, const PrGpuDevice* dev) -> bool {
        return static_cast<TestEnv*>(ctx)->injectLost || prGpuDeviceIsLost(dev);
    };
    hooks.lostStatus = [](void* ctx, const PrGpuDevice*) -> PrStatus {
        return static_cast<TestEnv*>(ctx)->injectedLostStatus;
    };
    hooks.onCloseGpu = [](void* ctx) {
        auto* e = static_cast<TestEnv*>(ctx);
        ++e->closeCallbacks;
        if (e->resetSurface1 != nullptr)
            e->resetSurface1->lastSurfaceHandle = nullptr;
        if (e->resetSurface2 != nullptr)
            e->resetSurface2->lastSurfaceHandle = nullptr;
    };
    return hooks;
}

PrStatus applySurfaceCallback(void* ctx, PrSurface s) {
    auto* e = static_cast<TestEnv*>(ctx);
    ++e->applySurfaceCalls;
    e->appliedHandle = s.handle;
    return e->applySurfaceStatus;
}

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
    nexus::NexusStudioHostSurface surface{};
    env.resetSurface1 = &surface;

    PrTextureCacheDesc cacheDesc = prTextureCacheDescDefault(nullptr);
    gpu.textures = prTextureCacheCreate(&cacheDesc);
    CHECK(gpu.textures != nullptr);
    prKitSetTextures(kit, gpu.textures);

    nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
    PrStatus status = PrStatus_InvalidData;

    // 1. Device creation & ready on memory GPU backend via studio_host.cpp
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Ready);
    CHECK(status == PrStatus_Ok);
    CHECK(env.readyFired);
    CHECK(gpu.device != nullptr);
    CHECK(gpu.renderer != nullptr);
    CHECK(gpu.deviceCreates == 1);
    CHECK(gpu.deviceDestroys == 0);

    // 2. First frame + surface tracking
    int surfaceA = 1;
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(status == PrStatus_Ok);
    CHECK(surface.surfaceUpdates == 1);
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
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Ready);
    CHECK(status == PrStatus_Ok);
    CHECK(env.readyFired);
    CHECK(env.closeCallbacks == 1);
    CHECK(gpu.deviceDestroys == 1);
    CHECK(gpu.deviceCreates == 2);
    CHECK(gpu.device != nullptr);
    CHECK(gpu.renderer != nullptr);
    CHECK(surface.lastSurfaceHandle == nullptr);
    runFrame(ui, kit, gpu.textures, 1000.016);

    // 4. Surface change: null surface skips; same surface is a no-op update; new surface updates presenter;
    //    InvalidState from presenter skips frame cleanly.
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_AndroidWindow, nullptr}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Skip);
    CHECK(status == PrStatus_InvalidState);
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(status == PrStatus_Ok);
    const int updatesAfterA = surface.surfaceUpdates;
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(surface.surfaceUpdates == updatesAfterA);
    int surfaceB = 2;
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(surface.surfaceUpdates == updatesAfterA + 1);
    CHECK(env.appliedHandle == &surfaceB);

    env.applySurfaceStatus = PrStatus_InvalidState;
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Skip);
    CHECK(status == PrStatus_InvalidState);

    // 5. Device lost before ever presenting fails cleanly with PrStatus_Lost instead of looping
    gpu.presentedOnce = false;
    env.injectLost = true;
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
    CHECK(status == PrStatus_Lost);

    nexus::nexusStudioHostCloseGpu(&gpu, &hooks);
    CHECK(gpu.device == nullptr && gpu.renderer == nullptr);
    prTextureCacheDestroy(gpu.textures);
    prKitDestroy(kit);
    nexus::destroyUi(ui);
    prLayoutTreeDestroy(tree);
    prFontSetDestroy(fonts);
    prTextShaperDestroy(shaper);
}

void testSurfaceStatusPropagation() {
    TestEnv env;
    nexus::NexusStudioHostSurface surface{};
    int surfaceA = 1;
    int surfaceB = 2;
    PrStatus status = PrStatus_Ok;

    // Initial surface succeeds with Ok.
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_Wayland, &surfaceA}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(status == PrStatus_Ok);
    CHECK(surface.lastSurfaceHandle == &surfaceA);
    CHECK(surface.surfaceUpdates == 1);

    // Non-InvalidState errors from prDrawPresenterSetSurface propagate their exact PrStatus and leave tracking untouched.
    for (PrStatus err : {PrStatus_Lost, PrStatus_NotSupported, PrStatus_Limit, PrStatus_Io}) {
        env.applySurfaceStatus = err;
        status = PrStatus_Ok;
        CHECK(nexus::nexusStudioHostFollowSurface(
                  &surface, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurfaceCallback, &env, &status)
            == nexus::NexusStudioHostSurfaceStep::Failed);
        CHECK(status == err);
        CHECK(surface.lastSurfaceHandle == &surfaceA);
        CHECK(surface.surfaceUpdates == 1);
    }

    // InvalidState skips without mutating tracking state.
    env.applySurfaceStatus = PrStatus_InvalidState;
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Skip);
    CHECK(status == PrStatus_InvalidState);
    CHECK(surface.lastSurfaceHandle == &surfaceA);
    CHECK(surface.surfaceUpdates == 1);

    // Null state fails with InvalidData.
    CHECK(nexus::nexusStudioHostFollowSurface(
              nullptr, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Failed);
    CHECK(status == PrStatus_InvalidData);

    // Recovery to Ok applies the pending new handle.
    env.applySurfaceStatus = PrStatus_Ok;
    CHECK(nexus::nexusStudioHostFollowSurface(
              &surface, PrSurface{PrSurfaceKind_AndroidWindow, &surfaceB}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(status == PrStatus_Ok);
    CHECK(surface.lastSurfaceHandle == &surfaceB);
    CHECK(surface.surfaceUpdates == 2);
}

void testPerWindowSurfaceTracking() {
    TestEnv env;
    nexus::NexusStudioHostGpu gpu{};
    nexus::NexusStudioHostSurface win1{};
    nexus::NexusStudioHostSurface win2{};
    env.resetSurface1 = &win1;
    env.resetSurface2 = &win2;

    nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
    PrStatus status = PrStatus_Ok;
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Ready);

    int handle1 = 10;
    int handle2 = 20;
    int handle2Next = 21;

    // First frame on window 1 and window 2 each record 1 update independently.
    CHECK(nexus::nexusStudioHostFollowSurface(
              &win1, PrSurface{PrSurfaceKind_Wayland, &handle1}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(win1.lastSurfaceHandle == &handle1 && win1.surfaceUpdates == 1);
    CHECK(win2.lastSurfaceHandle == nullptr && win2.surfaceUpdates == 0);

    CHECK(nexus::nexusStudioHostFollowSurface(
              &win2, PrSurface{PrSurfaceKind_Wayland, &handle2}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(win1.lastSurfaceHandle == &handle1 && win1.surfaceUpdates == 1);
    CHECK(win2.lastSurfaceHandle == &handle2 && win2.surfaceUpdates == 1);

    // Alternating frames across two windows must not oscillate or bump surfaceUpdates.
    for (int i = 0; i < 4; ++i) {
        CHECK(nexus::nexusStudioHostFollowSurface(
                  &win1, PrSurface{PrSurfaceKind_Wayland, &handle1}, applySurfaceCallback, &env, &status)
            == nexus::NexusStudioHostSurfaceStep::Ready);
        CHECK(nexus::nexusStudioHostFollowSurface(
                  &win2, PrSurface{PrSurfaceKind_Wayland, &handle2}, applySurfaceCallback, &env, &status)
            == nexus::NexusStudioHostSurfaceStep::Ready);
    }
    CHECK(win1.surfaceUpdates == 1);
    CHECK(win2.surfaceUpdates == 1);

    // Changing only window 2's surface increments only window 2.
    CHECK(nexus::nexusStudioHostFollowSurface(
              &win2, PrSurface{PrSurfaceKind_AndroidWindow, &handle2Next}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(win1.lastSurfaceHandle == &handle1 && win1.surfaceUpdates == 1);
    CHECK(win2.lastSurfaceHandle == &handle2Next && win2.surfaceUpdates == 2);

    // GPU teardown clears per-window lastSurfaceHandle via onCloseGpu; subsequent frames re-track per window.
    nexus::nexusStudioHostCloseGpu(&gpu, &hooks);
    CHECK(win1.lastSurfaceHandle == nullptr && win2.lastSurfaceHandle == nullptr);
    CHECK(nexus::nexusStudioHostFollowSurface(
              &win1, PrSurface{PrSurfaceKind_Wayland, &handle1}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(nexus::nexusStudioHostFollowSurface(
              &win2, PrSurface{PrSurfaceKind_AndroidWindow, &handle2Next}, applySurfaceCallback, &env, &status)
        == nexus::NexusStudioHostSurfaceStep::Ready);
    CHECK(win1.surfaceUpdates == 2);
    CHECK(win2.surfaceUpdates == 3);
}

void testGpuSetupStatusPropagation() {
    PrStatus status = PrStatus_Ok;

    // 1. Null arguments report InvalidData.
    CHECK(nexus::nexusStudioHostEnsureGpu(nullptr, nullptr, &status) == nexus::NexusStudioHostGpuStep::Failed);
    CHECK(status == PrStatus_InvalidData);

    nexus::NexusStudioHostGpu gpu{};
    nexus::NexusStudioHostGpuHooks emptyHooks{};
    CHECK(nexus::nexusStudioHostEnsureGpu(&gpu, &emptyHooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
    CHECK(status == PrStatus_InvalidData);

    // 2. Null device creation reports NotSupported.
    {
        TestEnv env;
        env.returnNullDevice = true;
        nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
        nexus::NexusStudioHostGpu localGpu{};
        CHECK(nexus::nexusStudioHostEnsureGpu(&localGpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
        CHECK(status == PrStatus_NotSupported);
    }

    // 3. Real prGpuDeviceSimulateLoss on newly created ready device fails immediately with Lost (not Pending/NotSupported).
    {
        TestEnv env;
        env.simulateLossOnCreate = true;
        nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
        nexus::NexusStudioHostGpu localGpu{};
        CHECK(nexus::nexusStudioHostEnsureGpu(&localGpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
        CHECK(status == PrStatus_Lost);
        nexus::nexusStudioHostCloseGpu(&localGpu, &hooks);
    }

    // 4. Hooked lostStatus propagates specific cause before presenting.
    {
        TestEnv env;
        env.injectLost = true;
        env.injectedLostStatus = PrStatus_Io;
        nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
        nexus::NexusStudioHostGpu localGpu{};
        CHECK(nexus::nexusStudioHostEnsureGpu(&localGpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
        CHECK(status == PrStatus_Io);
        nexus::nexusStudioHostCloseGpu(&localGpu, &hooks);
    }

    // 5. Real prDrawRendererCreate failure (Canvas backend on memory GPU) propagates NotSupported.
    {
        TestEnv env;
        nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
        hooks.rendererBackend = PrDrawRendererBackend_Canvas;
        nexus::NexusStudioHostGpu localGpu{};
        CHECK(nexus::nexusStudioHostEnsureGpu(&localGpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
        CHECK(status == PrStatus_NotSupported);
        nexus::nexusStudioHostCloseGpu(&localGpu, &hooks);
    }

    // 6. Non-NotSupported renderer setup failure propagates its exact PrStatus instead of generic NotSupported.
    for (PrStatus err : {PrStatus_Limit, PrStatus_Lost, PrStatus_Io}) {
        TestEnv env;
        env.rendererCreateStatus = err;
        nexus::NexusStudioHostGpuHooks hooks = makeMemoryHooks(&env);
        hooks.createRenderer = [](void* ctx, PrGpuDevice*, PrDrawRenderer**) -> PrStatus {
            return static_cast<TestEnv*>(ctx)->rendererCreateStatus;
        };
        nexus::NexusStudioHostGpu localGpu{};
        CHECK(nexus::nexusStudioHostEnsureGpu(&localGpu, &hooks, &status) == nexus::NexusStudioHostGpuStep::Failed);
        CHECK(status == err);
        nexus::nexusStudioHostCloseGpu(&localGpu, &hooks);
    }
}

} // namespace

int main() {
    testRealStudioHostLifecycle();
    testSurfaceStatusPropagation();
    testPerWindowSurfaceTracking();
    testGpuSetupStatusPropagation();
    if (gFailures != 0) {
        std::fprintf(stderr, "test_studio_host: %d failure(s)\n", gFailures);
        return 1;
    }
    return 0;
}
