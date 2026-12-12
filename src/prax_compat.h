// Prax's two pins, seen from nexus's sources (cmake/prax.cmake): combined N2 + N3 shims.

#pragma once

#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#define NEXUS_PRAX_IS_UPSTREAM 1
#else
#define NEXUS_PRAX_IS_UPSTREAM 0
#endif

#if NEXUS_PRAX_IS_UPSTREAM
#include "pr/app_window.h"
#include "pr/draw_display.h"
#endif

#if __has_include("pr/app_display.h")
#include "pr/app_display.h"
#define NEXUS_PRAX_HAS_APP_DISPLAY 1
#else
#define NEXUS_PRAX_HAS_APP_DISPLAY 0
#endif

#if __has_include("pr/app_window.h")
#include "pr/app_window.h"
#define NEXUS_PRAX_HAS_APP_WINDOW 1
#else
#define NEXUS_PRAX_HAS_APP_WINDOW 0
#endif

#if __has_include("pr/layout_compositor.h")
#include "pr/geom.h"
#include "pr/layout_compositor.h"
#define NEXUS_PRAX_HAS_LAYOUT_COMPOSITOR 1
#else
#define NEXUS_PRAX_HAS_LAYOUT_COMPOSITOR 0
#endif

#if __has_include("pr/layout_style.h")
#include "pr/layout_style.h"
#define NEXUS_PRAX_HAS_LAYOUT_STYLE 1
#else
#define NEXUS_PRAX_HAS_LAYOUT_STYLE 0
#endif

#if __has_include("pr/ui.h")
#include "pr/ui.h"
#define NEXUS_PRAX_HAS_UI 1
#else
#define NEXUS_PRAX_HAS_UI 0
#endif

// N2: kit icons
#if !NEXUS_PRAX_IS_UPSTREAM && __has_include("pr/studio_icon.h")
#include "pr/studio_icon.h"
using PrIconKind = PrStudioIconKind;
inline constexpr PrIconKind PrIconKind_None = PrStudioIconKind_None;
inline constexpr PrIconKind PrIconKind_Alert = PrStudioIconKind_Alert;
inline constexpr PrIconKind PrIconKind_Audio = PrStudioIconKind_Audio;
inline constexpr PrIconKind PrIconKind_ChevronDown = PrStudioIconKind_ChevronDown;
inline constexpr PrIconKind PrIconKind_ChevronLeft = PrStudioIconKind_ChevronLeft;
inline constexpr PrIconKind PrIconKind_ChevronRight = PrStudioIconKind_ChevronRight;
inline constexpr PrIconKind PrIconKind_More = PrStudioIconKind_More;
inline constexpr PrIconKind PrIconKind_Script = PrStudioIconKind_Script;
inline constexpr PrIconKind PrIconKind_Stop = PrStudioIconKind_Stop;
#endif

// N2: terminal
#if __has_include("pr/terminal.h")
#define NEXUS_PRAX_HAS_TERMINAL 1
#include "pr/kit.h"
#include "pr/terminal.h"
#if NEXUS_PRAX_IS_UPSTREAM
#include "pr/kit_theme.h"
#include "pr/text_select.h"
#include <map>
#include <mutex>
#endif
#else
#define NEXUS_PRAX_HAS_TERMINAL 0
#endif


namespace nexus {

inline constexpr bool kPraxUpstream = NEXUS_PRAX_IS_UPSTREAM != 0;

#if NEXUS_PRAX_IS_UPSTREAM
inline PrStatus praxPresenterFollowWindow(PrDrawPresenter* presenter, const PrAppWindow* window) {
    return prDrawPresenterSetSurface(presenter, prAppWindowSurface(window));
}
#endif

#if NEXUS_PRAX_HAS_APP_WINDOW
// prAppWindowSurface: the fork returned PrStatus and wrote `out`; upstream returns PrSurface directly
// (surface.handle == nullptr when the window has no surface).
inline PrStatus praxAppWindowSurface(const PrAppWindow* window, PrSurface* out) {
#if NEXUS_PRAX_IS_UPSTREAM
    const PrSurface surface = prAppWindowSurface(window);
    if (surface.handle == nullptr) return PrStatus_InvalidState;
    *out = surface;
    return PrStatus_Ok;
#else
    return prAppWindowSurface(window, out);
#endif
}
#endif

#if NEXUS_PRAX_HAS_APP_DISPLAY
// PrAppDisplay's headroom moved into PrAppDisplay::color (PrColorDisplay, upstream #151).
inline float praxDisplayHeadroom(const PrAppDisplay& display) {
#if NEXUS_PRAX_IS_UPSTREAM
    return display.color.headroom;
#else
    return display.headroom;
#endif
}

inline void praxDisplaySetHeadroom(PrAppDisplay& display, float headroom) {
#if NEXUS_PRAX_IS_UPSTREAM
    display.color.headroom = display.color.potentialHeadroom = headroom;
#else
    display.headroom = display.potentialHeadroom = headroom;
#endif
}
#endif

#if NEXUS_PRAX_HAS_LAYOUT_COMPOSITOR
// prLayoutCompositorPlay: upstream added a PrAffine2 transform parameter before `list`.
inline PrColor16 praxLayoutCompositorPlay(PrLayoutCompositor* compositor, uint64_t embed, PrDrawList* list) {
#if NEXUS_PRAX_IS_UPSTREAM
    return prLayoutCompositorPlay(compositor, embed, prAffine2Identity(), list);
#else
    return prLayoutCompositorPlay(compositor, embed, list);
#endif
}
#endif

#if NEXUS_PRAX_HAS_LAYOUT_STYLE
// PrLayoutBackgroundBox split into PrLayoutVisualBox (origin) and PrLayoutBackgroundClip (clip) upstream (#126).
inline void praxSetBackgroundBorderBox(PrLayoutBackgroundLayer& layer) {
#if NEXUS_PRAX_IS_UPSTREAM
    layer.origin = PrLayoutVisualBox_BorderBox;
    layer.clip = PrLayoutBackgroundClip_BorderBox;
#else
    layer.origin = layer.clip = PrLayoutBackgroundBox_BorderBox;
#endif
}
#endif

#if NEXUS_PRAX_HAS_UI
// PrUiFrameDesc::maxRounds moved to prUiSetRoundLimit / PrUiDesc::roundLimit upstream (#131).
inline void praxUiSetMaxRounds(PrUi* ui, PrUiFrameDesc& desc, uint32_t maxRounds) {
#if NEXUS_PRAX_IS_UPSTREAM
    (void)desc;
    prUiSetRoundLimit(ui, maxRounds);
#else
    (void)ui;
    desc.maxRounds = maxRounds;
#endif
}
#endif

#if NEXUS_PRAX_HAS_TERMINAL
#if NEXUS_PRAX_IS_UPSTREAM
struct PraxTerminalShapers {
    std::mutex lock;
    std::map<const PrTerminal*, PrTextShaper*> byTerminal;
};
inline PraxTerminalShapers& praxTerminalShapers() {
    static PraxTerminalShapers shapers;
    return shapers;
}
#endif

inline PrTerminal* praxTerminalCreate(PrTerminalDesc* desc) {
#if NEXUS_PRAX_IS_UPSTREAM
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    if (shaper == nullptr) return nullptr;
    desc->shaper = shaper;
    PrTerminal* terminal = prTerminalCreate(desc);
    desc->shaper = nullptr;
    if (terminal == nullptr) {
        prTextShaperDestroy(shaper);
        return nullptr;
    }
    PraxTerminalShapers& shapers = praxTerminalShapers();
    std::lock_guard<std::mutex> held(shapers.lock);
    shapers.byTerminal[terminal] = shaper;
    return terminal;
#else
    return prTerminalCreate(desc);
#endif
}

inline void praxTerminalDestroy(PrTerminal* terminal) {
#if NEXUS_PRAX_IS_UPSTREAM
    if (terminal == nullptr) return;
    prTerminalDestroy(terminal);
    PrTextShaper* shaper = nullptr;
    {
        PraxTerminalShapers& shapers = praxTerminalShapers();
        std::lock_guard<std::mutex> held(shapers.lock);
        if (auto it = shapers.byTerminal.find(terminal); it != shapers.byTerminal.end()) {
            shaper = it->second;
            shapers.byTerminal.erase(it);
        }
    }
    prTextShaperDestroy(shaper);
#else
    prTerminalDestroy(terminal);
#endif
}

inline void praxTerminalFrame(PrTerminal* terminal, PrKit* kit, PrLayoutNode parent, PrTerminalBackground background) {
#if NEXUS_PRAX_IS_UPSTREAM
    const PrUiPalette palette = prKitUiPalette(&kit->theme.palette);
    prTerminalFrame(terminal, kit->ui, &palette, parent, background);
#else
    prTerminalFrame(terminal, kit, parent, background);
#endif
}
#endif

} // namespace nexus
