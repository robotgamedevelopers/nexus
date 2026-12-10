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

} // namespace nexus
