// Prax's two pins, seen from nexus's sources (cmake/prax.cmake): the fork pin, the default, and the upstream pin, the
// fork's nexus-v2-upstream over upstream pdoane/prax main. The upstream pin defines NEXUS_PRAX_UPSTREAM=1; the fork pin
// defines nothing.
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

namespace nexus {

// True when nexus is built at the upstream pin.
inline constexpr bool kPraxUpstream = NEXUS_PRAX_IS_UPSTREAM != 0;

} // namespace nexus
