// nexus's own window host implementation on upstream Prax primitives (V2-PORT-PLAN.md, Slice N1b).
//
// The GPU device/recovery and surface-tracking helpers (nexusStudioHostEnsureGpu, nexusStudioHostCloseGpu,
// nexusStudioHostFollowSurface) compile on both pins so test_studio_host.cpp drives the real production code on the
// memory GPU backend. The full PrApp/PrDrawPresenter host compiles under NEXUS_PRAX_IS_UPSTREAM (the fork pin uses
// studio_host.h's pass-through to Prax's PrStudioApp/PrStudioWindow).

#include "studio_host/studio_host.h"

namespace nexus {

void nexusStudioHostCloseGpu(NexusStudioHostGpu* gpu, const NexusStudioHostGpuHooks* hooks) {
    if (gpu == nullptr)
        return;
    if (hooks != nullptr && hooks->onCloseGpu != nullptr)
        hooks->onCloseGpu(hooks->ctx);
    if (gpu->textures != nullptr)
        prTextureCacheSetDevice(gpu->textures, nullptr);
    prDrawRendererDestroy(gpu->renderer);
    gpu->renderer = nullptr;
    if (gpu->device != nullptr) {
        prGpuDeviceDestroy(gpu->device);
        gpu->device = nullptr;
        ++gpu->deviceDestroys;
    }
    gpu->presentedOnce = false;
}

NexusStudioHostGpuStep nexusStudioHostEnsureGpu(NexusStudioHostGpu* gpu, const NexusStudioHostGpuHooks* hooks,
    PrStatus* outStatus) {
    if (outStatus != nullptr)
        *outStatus = PrStatus_Ok;
    if (gpu == nullptr || hooks == nullptr || hooks->createDevice == nullptr) {
        if (outStatus != nullptr)
            *outStatus = PrStatus_InvalidData;
        return NexusStudioHostGpuStep::Failed;
    }

    const auto deviceLost = [&](const PrGpuDevice* dev) -> bool {
        if (hooks->isLost != nullptr)
            return hooks->isLost(hooks->ctx, dev);
        return prGpuDeviceIsLost(dev);
    };

    const auto deviceLostStatus = [&](const PrGpuDevice* dev) -> PrStatus {
        if (hooks->lostStatus != nullptr) {
            const PrStatus st = hooks->lostStatus(hooks->ctx, dev);
            if (st != PrStatus_Ok)
                return st;
        }
        const PrStatus st = prGpuDeviceLostStatus(dev);
        if (st != PrStatus_Ok)
            return st;
        return PrStatus_Lost;
    };

    if (gpu->device != nullptr && prGpuDeviceIsReady(gpu->device) && deviceLost(gpu->device)) {
        if (!gpu->presentedOnce) {
            if (outStatus != nullptr)
                *outStatus = deviceLostStatus(gpu->device);
            return NexusStudioHostGpuStep::Failed;
        }
        nexusStudioHostCloseGpu(gpu, hooks);
    }

    if (gpu->device == nullptr) {
        gpu->device = hooks->createDevice(hooks->ctx);
        if (gpu->device == nullptr) {
            if (outStatus != nullptr)
                *outStatus = PrStatus_NotSupported;
            return NexusStudioHostGpuStep::Failed;
        }
        ++gpu->deviceCreates;
    }

    if (!prGpuDeviceIsReady(gpu->device))
        return NexusStudioHostGpuStep::Pending;

    if (deviceLost(gpu->device)) {
        if (outStatus != nullptr)
            *outStatus = deviceLostStatus(gpu->device);
        return NexusStudioHostGpuStep::Failed;
    }

    if (gpu->renderer == nullptr) {
        const PrStatus st = hooks->createRenderer != nullptr
            ? hooks->createRenderer(hooks->ctx, gpu->device, &gpu->renderer)
            : prDrawRendererCreate(hooks->rendererBackend, gpu->device, nullptr, &gpu->renderer);
        if (st != PrStatus_Ok) {
            if (outStatus != nullptr)
                *outStatus = st;
            return NexusStudioHostGpuStep::Failed;
        }
        if (gpu->textures != nullptr)
            prTextureCacheSetDevice(gpu->textures, gpu->device);
    }

    return NexusStudioHostGpuStep::Ready;
}

NexusStudioHostSurfaceStep nexusStudioHostFollowSurface(NexusStudioHostSurface* surfaceState, PrSurface surface,
    PrStatus (*applySurface)(void* ctx, PrSurface surface), void* ctx, PrStatus* outStatus) {
    if (outStatus != nullptr)
        *outStatus = PrStatus_Ok;
    if (surfaceState == nullptr) {
        if (outStatus != nullptr)
            *outStatus = PrStatus_InvalidData;
        return NexusStudioHostSurfaceStep::Failed;
    }
    if (surface.handle == nullptr) {
        if (outStatus != nullptr)
            *outStatus = PrStatus_InvalidState;
        return NexusStudioHostSurfaceStep::Skip;
    }
    if (applySurface != nullptr) {
        const PrStatus st = applySurface(ctx, surface);
        if (st == PrStatus_InvalidState) {
            if (outStatus != nullptr)
                *outStatus = st;
            return NexusStudioHostSurfaceStep::Skip;
        }
        if (st != PrStatus_Ok) {
            if (outStatus != nullptr)
                *outStatus = st;
            return NexusStudioHostSurfaceStep::Failed;
        }
    }
    if (surfaceState->lastSurfaceHandle != surface.handle) {
        surfaceState->lastSurfaceHandle = surface.handle;
        ++surfaceState->surfaceUpdates;
    }
    return NexusStudioHostSurfaceStep::Ready;
}

} // namespace nexus

#if NEXUS_PRAX_IS_UPSTREAM

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "pr/app_select.h"
#include "pr/draw_display.h"
#include "pr/draw_list.h"
#include "pr/geom.h"
#include "pr/gpu_select.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text_select.h"
#include "pr/time.h"

namespace nexus {

struct NexusStudioWindow {
    NexusStudioApp* studio = nullptr;
    NexusStudioWindowDesc desc{};
    PrAppWindow* window = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrDrawList* list = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrDrawPresenter* presenter = nullptr;
    NexusStudioHostSurface surface{};
    PrKitWindow chrome{};
    PrVec2 buildExtent{};
    bool opened = false;
    bool closed = false;
    bool hasDrawStatus = false;
    PrStatus lastDrawStatus = PrStatus_Ok;
    double lastFrameEndMs = 0.0;
};

struct NexusStudioApp {
    NexusStudioAppDesc desc{};
    PrApp* app = nullptr;
    PrTaskPool* pool = nullptr;
    NexusStudioHostGpu gpu{};
    PrDrawDisplay* display = nullptr;
    PrStatus status = PrStatus_Ok;
    std::vector<std::unique_ptr<NexusStudioWindow>> windows;
};

namespace {

PrStringView cstrView(const char* s) {
    return s != nullptr ? PrStringView{s, std::strlen(s)} : PrStringView{nullptr, 0};
}

void reportDrawStatus(NexusStudioWindow* w, PrStatus status) {
    if (w->desc.drawStatus == nullptr) return;
    if (!w->hasDrawStatus || w->lastDrawStatus != status) {
        w->hasDrawStatus = true;
        w->lastDrawStatus = status;
        w->desc.drawStatus(w->desc.context, w, status);
    }
}

NexusStudioHostGpuHooks makeGpuHooks(NexusStudioApp* studio) {
    NexusStudioHostGpuHooks hooks{};
    hooks.ctx = studio;
    hooks.rendererBackend = PrDrawRendererBackend_Default;
    hooks.createDevice = [](void* ctx) -> PrGpuDevice* {
        auto* s = static_cast<NexusStudioApp*>(ctx);
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = s->pool;
        options.ready = [](void* readyCtx, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(readyCtx)); };
        options.readyContext = s->app;
        return prGpuDeviceCreate(PrGpuBackend_Default, &options);
    };
    hooks.onCloseGpu = [](void* ctx) {
        auto* s = static_cast<NexusStudioApp*>(ctx);
        for (auto& w : s->windows) {
            prDrawPresenterDestroy(w->presenter);
            w->presenter = nullptr;
            w->surface.lastSurfaceHandle = nullptr;
        }
        prDrawDisplayDestroy(s->display);
        s->display = nullptr;
    };
    return hooks;
}

bool ensureGpuAndPresenter(NexusStudioWindow* w) {
    NexusStudioApp* studio = w->studio;
    const NexusStudioHostGpuHooks hooks = makeGpuHooks(studio);
    PrStatus gpuStatus = PrStatus_Ok;
    const NexusStudioHostGpuStep step = nexusStudioHostEnsureGpu(&studio->gpu, &hooks, &gpuStatus);
    if (step == NexusStudioHostGpuStep::Failed) {
        reportDrawStatus(w, gpuStatus);
        studio->status = gpuStatus;
        prAppExit(studio->app, 1);
        return false;
    }
    if (step == NexusStudioHostGpuStep::Pending)
        return false;

    if (studio->display == nullptr) {
        studio->display = prDrawDisplayCreate(studio->gpu.device);
        if (studio->display == nullptr) {
            reportDrawStatus(w, PrStatus_NotSupported);
            studio->status = PrStatus_NotSupported;
            prAppExit(studio->app, 1);
            return false;
        }
    }

    if (w->presenter == nullptr) {
        const PrSurface surface = prAppWindowSurface(w->window);
        if (surface.handle == nullptr)
            return false;
        PrGpuSwapChainDesc swapChain{};
        swapChain.intent = w->desc.intent;
        // Wayland surfaces present the newest frame so hide/show does not block the frame thread (fork c396c417).
        if (surface.kind == PrSurfaceKind_Wayland)
            swapChain.sync = PrGpuSwapChainSync_Latest;
        PrDrawPresenterDesc desc{
            .renderer = studio->gpu.renderer,
            .display = studio->display,
            .surface = surface,
            .swapChain = swapChain,
        };
        const PrStatus st = prDrawPresenterCreate(&desc, &w->presenter);
        if (st != PrStatus_Ok) {
            reportDrawStatus(w, st);
            if (st == PrStatus_NotSupported) {
                studio->status = PrStatus_NotSupported;
                prAppExit(studio->app, 1);
            }
            return false;
        }
    }
    return true;
}

void buildRound(void* context, PrUi*, const PrUiRound*) {
    auto* w = static_cast<NexusStudioWindow*>(context);
    const PrKitWindowParts parts = prKitWindow(w->kit, &w->chrome);
    if (w->desc.build != nullptr)
        w->desc.build(w->desc.context, w, parts.content, w->buildExtent);
}

void captureWindow(void* context, PrAppCapturedFn captured, void* capturedContext) {
    auto* w = static_cast<NexusStudioWindow*>(context);
    if (w->presenter != nullptr)
        prDrawPresenterRequestCapture(w->presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

void destroyWindowResources(NexusStudioWindow* w, PrStatus reason) {
    if (!w->closed) {
        w->closed = true;
        if (w->opened && w->desc.close != nullptr)
            w->desc.close(w->desc.context, w, reason);
    }
    prDrawPresenterDestroy(w->presenter);
    w->presenter = nullptr;
    prKitDestroy(w->kit);
    w->kit = nullptr;
    prUiDestroy(w->ui);
    w->ui = nullptr;
    if (w->window != nullptr) {
        prAppWindowDestroy(w->window);
        w->window = nullptr;
    }
    prDrawListRelease(w->list);
    w->list = nullptr;
    prLayoutCompositorDestroy(w->compositor);
    w->compositor = nullptr;
    prLayoutTreeDestroy(w->tree);
    w->tree = nullptr;
    prTextShaperDestroy(w->shaper);
    w->shaper = nullptr;
}

bool onWindowOpen(void* context, PrAppWindow* window, const PrAppFrame*) {
    auto* w = static_cast<NexusStudioWindow*>(context);
    if (w->desc.open != nullptr && !w->desc.open(w->desc.context, w)) {
        // Prax destroys `window` when `open` returns false: clear `w->window` before releasing our kit/ui/tree
        // so destroyWindowResources does not double-destroy `window`, and do not fire `close` for an unopened window.
        w->window = nullptr;
        destroyWindowResources(w, PrStatus_Cancelled);
        return false;
    }
    w->opened = true;
    prAppWindowRequestFrame(window);
    return true;
}

PrAppOutput onWindowFrame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    auto* w = static_cast<NexusStudioWindow*>(context);
    NexusStudioApp* studio = w->studio;
    if (w->closed || !w->opened)
        return PrAppOutput{};

    const double t0 = prTimeMonotonicMilliseconds();
    const double gapMs = w->lastFrameEndMs > 0.0 ? std::max(0.0, t0 - w->lastFrameEndMs) : 0.0;

    if (!ensureGpuAndPresenter(w))
        return PrAppOutput{.settling = true};

    // Follow the window's surface across pause/resume (Android gives a new ANativeWindow on resume, fork 8dbacfad).
    PrStatus surfaceStatus = PrStatus_Ok;
    const NexusStudioHostSurfaceStep surfaceStep = nexusStudioHostFollowSurface(
        &w->surface, prAppWindowSurface(window),
        [](void* ctx, PrSurface s) { return prDrawPresenterSetSurface(static_cast<PrDrawPresenter*>(ctx), s); },
        w->presenter, &surfaceStatus);
    if (surfaceStep == NexusStudioHostSurfaceStep::Skip)
        return PrAppOutput{.settling = true};
    if (surfaceStep == NexusStudioHostSurfaceStep::Failed) {
        reportDrawStatus(w, surfaceStatus);
        return PrAppOutput{.settling = true};
    }

    const double tWait0 = prTimeMonotonicMilliseconds();
    prDrawPresenterWait(w->presenter);
    const double tWait1 = prTimeMonotonicMilliseconds();

    if (studio->gpu.textures != nullptr)
        prTextureCacheSetTime(studio->gpu.textures, f->time);

    if (w->desc.palette != nullptr) {
        PrKitPalette pal = prKitPaletteStudio(prKitThemeVariantFromColorScheme(f->preferences.colorScheme));
        w->desc.palette(w->desc.context, w, &f->preferences, &pal);
        prKitSetPalette(w->kit, &pal);
    } else {
        prKitSetStudioPalette(w->kit, f->preferences.colorScheme);
    }

    if (w->desc.beginFrame != nullptr)
        w->desc.beginFrame(w->desc.context, w, f);

    w->chrome = prKitWindowFromAppFrame(f, window, PrAppWindowDecoration_System);
    w->buildExtent = PrVec2{
        std::max(0.0f, f->extent.x - f->safeArea.left - f->safeArea.right),
        std::max(0.0f, f->extent.y - f->safeArea.top - f->safeArea.bottom),
    };

    const double tBuild0 = prTimeMonotonicMilliseconds();
    PrUiFrameDesc frameDesc = prUiFrameDescFromAppFrame(f);
    prUiFrame(w->ui, &frameDesc, buildRound, w);
    const double tBuild1 = prTimeMonotonicMilliseconds();

    bool wantAnotherFrame = false;
    if (w->desc.laidOut != nullptr)
        wantAnotherFrame = w->desc.laidOut(w->desc.context, w);

    const float ratio = f->display.pixelRatio;
    const double tPlay0 = prTimeMonotonicMilliseconds();
    prDrawListClear(w->list);
    const PrColor16 canvas = prLayoutCompositorPlay(w->compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), w->list);
    const double tPlay1 = prTimeMonotonicMilliseconds();

    PrDrawPresentDesc present{
        .list = w->list,
        .extent = prAppFrameTargetExtent(f),
        .clear = w->desc.transparent ? PrColor16{} : canvas,
        .display = f->display.color,
    };
    const double tRender0 = prTimeMonotonicMilliseconds();
    const PrStatus presentStatus = prDrawPresenterPresent(w->presenter, &present);
    const double tRender1 = prTimeMonotonicMilliseconds();

    if (presentStatus == PrStatus_Ok) {
        studio->gpu.presentedOnce = true;
        reportDrawStatus(w, PrStatus_Ok);
    } else {
        reportDrawStatus(w, presentStatus);
    }

    if (studio->gpu.textures != nullptr)
        prTextureCacheTrim(studio->gpu.textures);

    w->lastFrameEndMs = tRender1;
    if (w->desc.trace != nullptr) {
        NexusStudioWindowFrameTimes times{
            .total = tRender1 - t0,
            .wait = tWait1 - tWait0,
            .build = tBuild1 - tBuild0,
            .scene = 0.0,
            .play = tPlay1 - tPlay0,
            .render = tRender1 - tRender0,
            .gap = gapMs,
            .inputWait = 0.0,
            .extent = f->extent,
        };
        w->desc.trace(w->desc.context, &times);
    }

    PrAppOutput output = prUiOutput(w->ui);
    if (studio->gpu.textures != nullptr) {
        const double next = prTextureCacheNextFrame(studio->gpu.textures);
        if (next != 0.0 && (output.frameTime == 0.0 || next < output.frameTime))
            output.frameTime = next;
    }
    if (wantAnotherFrame)
        prAppWindowRequestFrame(window);
    return output;
}

void onWindowEvent(void* context, PrAppWindow* window, const PrAppEvent* e) {
    auto* w = static_cast<NexusStudioWindow*>(context);
    NexusStudioApp* studio = w->studio;
    if (w->closed)
        return;

    if (e->kind == PrAppEventKind_CloseRequested) {
        destroyWindowResources(w, PrStatus_Ok);
        const bool anyOpen = std::any_of(studio->windows.begin(), studio->windows.end(),
            [](const auto& item) { return !item->closed; });
        if (!anyOpen && studio->desc.lastWindow == NexusStudioAppLastWindow_Stop)
            prAppStop(studio->app);
        return;
    }

    if (w->desc.event != nullptr && w->desc.event(w->desc.context, w, e)) {
        prAppWindowRequestFrame(window);
        return;
    }

    prUiPushEvent(w->ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

bool onAppStart(void* context, PrApp* app) {
    auto* studio = static_cast<NexusStudioApp*>(context);
    studio->app = app;
    studio->pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);

    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.tasks = studio->pool;
    texturesDesc.arrived = [](void* ctx) { prAppWake(static_cast<PrApp*>(ctx)); };
    texturesDesc.arrivedContext = app;
    studio->gpu.textures = prTextureCacheCreate(&texturesDesc);

    if (studio->desc.start != nullptr && !studio->desc.start(studio->desc.context, studio)) {
        if (studio->status == PrStatus_Ok)
            studio->status = PrStatus_Cancelled;
        prAppExit(app, 1);
        return false;
    }

    if (studio->desc.window != nullptr) {
        const PrStatus st = nexusStudioWindowCreate(studio, studio->desc.window, nullptr);
        if (st != PrStatus_Ok) {
            studio->status = st;
            prAppExit(app, 1);
            return false;
        }
    }
    return true;
}

void onAppEvent(void* context, PrApp*, const PrAppEvent* e) {
    auto* studio = static_cast<NexusStudioApp*>(context);
    if (e->kind == PrAppEventKind_Wake) {
        for (auto& w : studio->windows) {
            if (!w->closed && w->window != nullptr)
                prAppWindowRequestFrame(w->window);
        }
    }
    if (studio->desc.event != nullptr)
        studio->desc.event(studio->desc.context, studio, e);
}

void onAppShutdown(void* context, PrApp*) {
    auto* studio = static_cast<NexusStudioApp*>(context);
    if (studio->desc.shutdown != nullptr)
        studio->desc.shutdown(studio->desc.context, studio);
    for (auto& w : studio->windows)
        destroyWindowResources(w.get(), PrStatus_Ok);
    const NexusStudioHostGpuHooks hooks = makeGpuHooks(studio);
    nexusStudioHostCloseGpu(&studio->gpu, &hooks);
    studio->windows.clear();
    prTextureCacheDestroy(studio->gpu.textures);
    studio->gpu.textures = nullptr;
    prTaskPoolDestroy(studio->pool);
    studio->pool = nullptr;
}

} // namespace

PrApp* nexusStudioAppApp(NexusStudioApp* app) { return app != nullptr ? app->app : nullptr; }
PrGpuDevice* nexusStudioAppDevice(NexusStudioApp* app) { return app != nullptr ? app->gpu.device : nullptr; }

PrStatus nexusStudioAppRun(const NexusStudioAppDesc* desc) {
    if (desc == nullptr)
        return PrStatus_InvalidData;
    PrApp* app = prAppCreate(PrAppBackend_Default, desc->options);
    if (app == nullptr)
        return PrStatus_NotSupported;

    NexusStudioApp studio{};
    studio.desc = *desc;
    studio.app = app;
    const int exitCode = prAppRun(app, PrAppHandler{
        .context = &studio,
        .start = onAppStart,
        .event = onAppEvent,
        .shutdown = onAppShutdown,
    });
    if (studio.status != PrStatus_Ok)
        return studio.status;
    return exitCode == 0 ? PrStatus_Ok : PrStatus_InvalidState;
}

PrStatus nexusStudioWindowCreate(NexusStudioApp* app, const NexusStudioWindowDesc* desc, NexusStudioWindow** out) {
    if (out != nullptr) *out = nullptr;
    if (app == nullptr || desc == nullptr)
        return PrStatus_InvalidData;

    auto w = std::make_unique<NexusStudioWindow>();
    w->studio = app;
    w->desc = *desc;
    w->shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    if (w->shaper == nullptr)
        return PrStatus_NotSupported;

    PrLayoutTreeDesc treeDesc{.shaper = w->shaper};
    w->tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutCompositorDesc compositorDesc{.canvasFilled = !desc->transparent};
    w->compositor = prLayoutCompositorCreate(&compositorDesc);
    w->list = prDrawListCreate();
    PrUiDesc uiDesc{.tree = w->tree, .compositor = w->compositor};
    w->ui = prUiCreate(&uiDesc);

    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, app->desc.fonts);
    w->kit = prKitCreate(w->ui, &theme);
    if (app->gpu.textures != nullptr)
        prKitSetTextures(w->kit, app->gpu.textures);

    PrAppWindowDesc winDesc{
        .title = cstrView(desc->title),
        .extent = desc->extent,
        .role = desc->role,
        .backdrop = desc->backdrop,
        .transparent = desc->transparent,
        .hidden = desc->hidden,
        .placement = desc->placement,
        .handler = {
            .context = w.get(),
            .open = onWindowOpen,
            .frame = onWindowFrame,
            .event = onWindowEvent,
        },
    };
    const PrStatus st = prAppWindowCreate(app->app, &winDesc, &w->window);
    if (st != PrStatus_Ok) {
        destroyWindowResources(w.get(), st);
        return st;
    }

    prAppWindowSetCapture(w->window, captureWindow, w.get());
    prUiSetWindow(w->ui, w->window);
    prAppWindowSetSemantics(w->window, prUiWindowSemantics, prUiWindowAct, w->ui);

    NexusStudioWindow* raw = w.get();
    app->windows.push_back(std::move(w));
    if (out != nullptr) *out = raw;
    return PrStatus_Ok;
}

PrApp* nexusStudioWindowApp(NexusStudioWindow* window) {
    return window != nullptr && window->studio != nullptr ? window->studio->app : nullptr;
}
PrAppWindow* nexusStudioWindowAppWindow(NexusStudioWindow* window) { return window != nullptr ? window->window : nullptr; }
PrKit* nexusStudioWindowKit(NexusStudioWindow* window) { return window != nullptr ? window->kit : nullptr; }
PrUi* nexusStudioWindowUi(NexusStudioWindow* window) { return window != nullptr ? window->ui : nullptr; }
PrTextShaper* nexusStudioWindowShaper(NexusStudioWindow* window) { return window != nullptr ? window->shaper : nullptr; }
NexusStudioApp* nexusStudioWindowStudioApp(NexusStudioWindow* window) { return window != nullptr ? window->studio : nullptr; }

} // namespace nexus

#endif // NEXUS_PRAX_IS_UPSTREAM
