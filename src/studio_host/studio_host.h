// nexus's own window host interface (V2-PORT-PLAN.md, Slice N1a), replacing Prax's deleted lib/studio/app
// (pr/studio_app.h, pr/studio_window.h).
//
// Under the fork pin (!NEXUS_PRAX_IS_UPSTREAM), this header is a thin pass-through to Prax's PrStudioApp /
// PrStudioWindow with zero behavioural change. Under the main (upstream) pin (NEXUS_PRAX_IS_UPSTREAM), it declares the
// standalone host interface implemented on upstream Prax primitives (PrApp, PrGpuDevice, PrDrawRenderer,
// PrDrawDisplay, PrDrawPresenter, PrUi, PrKit) in Slice N1b.

#pragma once

#include "prax_compat.h"

#if !NEXUS_PRAX_IS_UPSTREAM
#include "pr/studio_app.h"
#include "pr/studio_window.h"

namespace nexus {

using NexusStudioApp = PrStudioApp;
using NexusStudioAppDesc = PrStudioAppDesc;
using NexusStudioWindow = PrStudioWindow;
using NexusStudioWindowDesc = PrStudioWindowDesc;
using NexusStudioWindowFrameTimes = PrStudioWindowFrameTimes;

inline constexpr PrStudioAppLastWindow NexusStudioAppLastWindow_Stop = PrStudioAppLastWindow_Stop;

inline PrApp* nexusStudioAppApp(NexusStudioApp* app) { return prStudioAppApp(app); }
inline PrGpuDevice* nexusStudioAppDevice(NexusStudioApp* app) { return prStudioAppDevice(app); }
inline PrStatus nexusStudioAppRun(const NexusStudioAppDesc* desc) { return prStudioAppRun(desc); }

inline PrStatus nexusStudioWindowCreate(NexusStudioApp* app, const NexusStudioWindowDesc* desc,
    NexusStudioWindow** out) {
    return prStudioWindowCreate(app, desc, out);
}
inline PrApp* nexusStudioWindowApp(NexusStudioWindow* window) { return prStudioWindowApp(window); }
inline PrAppWindow* nexusStudioWindowAppWindow(NexusStudioWindow* window) { return prStudioWindowAppWindow(window); }
inline PrKit* nexusStudioWindowKit(NexusStudioWindow* window) { return prStudioWindowKit(window); }
inline PrUi* nexusStudioWindowUi(NexusStudioWindow* window) { return prStudioWindowUi(window); }
inline PrTextShaper* nexusStudioWindowShaper(NexusStudioWindow* window) { return prStudioWindowShaper(window); }
inline NexusStudioApp* nexusStudioWindowStudioApp(NexusStudioWindow* window) { return prStudioWindowStudioApp(window); }

} // namespace nexus

#else

#include "pr/app.h"
#include "pr/app_device.h"
#include "pr/app_event.h"
#include "pr/app_window.h"
#include "pr/compress.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/image.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/layout_tree.h"
#include "pr/status.h"
#include "pr/text.h"
#include "pr/ui.h"

namespace nexus {

struct NexusStudioApp;
struct NexusStudioWindow;

enum NexusStudioAppLastWindow {
    NexusStudioAppLastWindow_KeepRunning,
    NexusStudioAppLastWindow_Stop,
};

struct NexusStudioWindowFrameTimes {
    double total = 0;
    double wait = 0;
    double build = 0;
    double scene = 0;
    double play = 0;
    double render = 0;
    double gap = 0;
    double inputWait = 0;
    PrVec2 extent{};
};

struct NexusStudioWindowDesc {
    const char* title = nullptr;
    PrUVec2 extent{};
    PrAppWindowRole role = PrAppWindowRole_Normal;
    PrAppWindowBackdrop backdrop = PrAppWindowBackdrop_Opaque;
    bool transparent = false;
    bool hidden = false;
    PrAppWindowPlacement placement = PrAppWindowPlacement_Default;
    PrGpuSwapChainIntent intent = PrGpuSwapChainIntent_Sdr;
    bool (*open)(void* context, NexusStudioWindow* window) = nullptr;
    void (*palette)(void* context, NexusStudioWindow* window, const PrAppUserPreferences* preferences,
        PrKitPalette* out) = nullptr;
    void (*beginFrame)(void* context, NexusStudioWindow* window, const PrAppFrame* frame) = nullptr;
    bool (*event)(void* context, NexusStudioWindow* window, const PrAppEvent* event) = nullptr;
    void (*build)(void* context, NexusStudioWindow* window, PrLayoutNode root, PrVec2 extent) = nullptr;
    bool (*laidOut)(void* context, NexusStudioWindow* window) = nullptr;
    void (*drawStatus)(void* context, NexusStudioWindow* window, PrStatus status) = nullptr;
    void (*close)(void* context, NexusStudioWindow* window, PrStatus status) = nullptr;
    void (*trace)(void* context, const NexusStudioWindowFrameTimes* times) = nullptr;
    void* context = nullptr;
};

struct NexusStudioAppDesc {
    PrFontSet* fonts = nullptr;
    const PrAppOptions* options = nullptr;
    PrCompressCodecSet* compress = nullptr;
    PrImageCodecSet* images = nullptr;
    const NexusStudioWindowDesc* window = nullptr;
    NexusStudioAppLastWindow lastWindow = NexusStudioAppLastWindow_Stop;
    bool (*start)(void* context, NexusStudioApp* app) = nullptr;
    void (*event)(void* context, NexusStudioApp* app, const PrAppEvent* event) = nullptr;
    void (*shutdown)(void* context, NexusStudioApp* app) = nullptr;
    void* context = nullptr;
};

PrApp* nexusStudioAppApp(NexusStudioApp* app);
PrGpuDevice* nexusStudioAppDevice(NexusStudioApp* app);
PrStatus nexusStudioAppRun(const NexusStudioAppDesc* desc);

PrStatus nexusStudioWindowCreate(NexusStudioApp* app, const NexusStudioWindowDesc* desc, NexusStudioWindow** out);
PrApp* nexusStudioWindowApp(NexusStudioWindow* window);
PrAppWindow* nexusStudioWindowAppWindow(NexusStudioWindow* window);
PrKit* nexusStudioWindowKit(NexusStudioWindow* window);
PrUi* nexusStudioWindowUi(NexusStudioWindow* window);
PrTextShaper* nexusStudioWindowShaper(NexusStudioWindow* window);
NexusStudioApp* nexusStudioWindowStudioApp(NexusStudioWindow* window);

} // namespace nexus

#endif

#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/gpu.h"
#include "pr/surface.h"
#include "pr/texture_cache.h"

namespace nexus {

// Shared GPU device state driven by studio_host.cpp (and tested directly by test_studio_host.cpp on the memory GPU
// backend on both fork and upstream pins).
struct NexusStudioHostGpu {
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrTextureCache* textures = nullptr;
    bool presentedOnce = false;
    int deviceCreates = 0;
    int deviceDestroys = 0;
};

// Per-window surface-tracking state driven by studio_host.cpp.
struct NexusStudioHostSurface {
    void* lastSurfaceHandle = nullptr;
    int surfaceUpdates = 0;
};

enum class NexusStudioHostGpuStep {
    Ready,
    Pending,
    Failed,
};

enum class NexusStudioHostSurfaceStep {
    Ready,
    Skip,
    Failed,
};

struct NexusStudioHostGpuHooks {
    PrGpuDevice* (*createDevice)(void* ctx) = nullptr;
    PrStatus (*createRenderer)(void* ctx, PrGpuDevice* device, PrDrawRenderer** out) = nullptr;
    bool (*isLost)(void* ctx, const PrGpuDevice* device) = nullptr;
    PrStatus (*lostStatus)(void* ctx, const PrGpuDevice* device) = nullptr;
    PrDrawRendererBackend rendererBackend = PrDrawRendererBackend_Default;
    void (*onCloseGpu)(void* ctx) = nullptr;
    void* ctx = nullptr;
};

void nexusStudioHostCloseGpu(NexusStudioHostGpu* gpu, const NexusStudioHostGpuHooks* hooks = nullptr);
NexusStudioHostGpuStep nexusStudioHostEnsureGpu(NexusStudioHostGpu* gpu, const NexusStudioHostGpuHooks* hooks,
    PrStatus* outStatus = nullptr);
NexusStudioHostSurfaceStep nexusStudioHostFollowSurface(NexusStudioHostSurface* surfaceState, PrSurface surface,
    PrStatus (*applySurface)(void* ctx, PrSurface surface), void* ctx, PrStatus* outStatus = nullptr);

} // namespace nexus
