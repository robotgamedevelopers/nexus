// Prax's two pins, seen from nexus's sources (cmake/prax.cmake): the fork pin, the default (the fork's nexus-android, on
// Prax's old layout), and the main pin, the fork's main (upstream pdoane/prax main and its split backend layout, with
// the fork's branches merged). The main pin defines NEXUS_PRAX_UPSTREAM=1, for upstream's layout; the fork pin defines
// nothing.
//
// Each difference between the two that a call site meets gets a small inline shim here, its fork side and its upstream
// side chosen by NEXUS_PRAX_UPSTREAM, so a call site is written once and builds at both pins. The port's slices add them
// (working/prax-latest/V2-PORT-PLAN.md, section 5): the window surface getter, the compositor's play, the icon kind,
// the terminal's frame, the display's colour. The flip (the plan's N8) deletes every fork side, and then this file
// once nothing is left in it.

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

// The kit's icons (the plan's N2). Upstream renamed Studio's icon set PrIconKind (lib/icons, pr/icon.h), with the same
// glyphs in the same order. Call sites use upstream's names; at the fork pin each is an alias of the fork's
// PrStudioIconKind (pr/studio_icon.h, which pr/kit.h includes there). Only the values nexus names are aliased: a site
// that names another adds it here. Present wherever the kit is on the include path.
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

// Prax's terminal (the plan's N2), wherever it is on the include path: lib/studio/terminal at the fork pin,
// lib/terminal (prax::terminal, which cmake/prax.cmake links in place of studio_terminal) at the main pin.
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

// True when nexus is built at the main pin (upstream's layout).
inline constexpr bool kPraxUpstream = NEXUS_PRAX_IS_UPSTREAM != 0;

#if NEXUS_PRAX_IS_UPSTREAM
// The call nexus's window host makes before every frame that it presents with a Prax draw presenter, before
// prDrawPresenterWait and prDrawPresenterPresent: it hands the presenter its window's surface as it is now
// (prDrawPresenterSetSurface, the fork's d270d583). A window's surface changes while the window lives: Android takes the
// activity's native window away when it goes to the background and gives a new one on every resume, and a presenter
// still holding the old one shows black for good. The call costs nothing while the surface is the same; on a new one
// the presenter makes its swap chain again.
//
// Returns Ok when the presenter can present this frame; InvalidState while the window has no surface (Android between
// pause and resume), and then the frame is skipped and the next frame calls again; otherwise prGpuSwapChainCreate's
// failure, and the presenter presents nothing until a later call succeeds.
//
// The fork pin has no draw presenter: its studio window owns the swap chain and follows the surface itself (the fork's
// 8dbacfad), so there is nothing to call there.
inline PrStatus praxPresenterFollowWindow(PrDrawPresenter* presenter, const PrAppWindow* window) {
    return prDrawPresenterSetSurface(presenter, prAppWindowSurface(window));
}
#endif

#if NEXUS_PRAX_HAS_TERMINAL
#if NEXUS_PRAX_IS_UPSTREAM
// The shaper each terminal draws its screen's text with, by terminal: upstream's terminal takes a shaper the caller
// owns (PrTerminalDesc.shaper, which must outlive it), where the fork's made one of its own and destroyed it with
// itself. A shaper is for one thread at a time (pr/text.h), and nexus frames a terminal on its start thread before it
// hands it to the frame thread (terminals.cpp), so each terminal keeps one of its own here, as at the fork pin.
struct PraxTerminalShapers {
    std::mutex lock;
    std::map<const PrTerminal*, PrTextShaper*> byTerminal;
};
inline PraxTerminalShapers& praxTerminalShapers() {
    static PraxTerminalShapers shapers;
    return shapers;
}
#endif

// prTerminalCreate, with the terminal's own shaper at the main pin (above). Destroy it with praxTerminalDestroy.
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

// prTerminalDestroy, and at the main pin the terminal's shaper after it. Null does nothing, as prTerminalDestroy.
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

// prTerminalFrame in the window whose kit is `kit`. The fork's terminal took the kit, and read its context and its
// theme's colours from it; upstream's is kit-free and takes the context and a palette of what each colour is for
// (PrUiPalette), which the kit's theme gives (prKitUiPalette): the same window, in the same theme's colours.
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
