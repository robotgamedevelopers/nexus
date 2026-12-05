// The guard of every test that reaches the window server of the machine it runs on (an NSApplication, an NSWindow or
// panel, the keyboard focus, an activation, a sound): such a test runs only where NEXUS_TEST_DISPLAY=1, which only the
// nightly's Mac jobs set (.github/workflows/nightly.yml, the nexus-nightly Mac: a bench no person works at). Everywhere
// else it refuses, before any AppKit call, and fails loudly: never a skip (.github/ctest.sh fails a skip anyway).
//
// Why (2026-12-04): the pull-request Macs are runners on the Studio, in the owner's login session, and a test there that
// makes a window key or plays a cue does it on the owner's screen and speakers while the owner works. The refusal is
// itself checked (window_unit_display_refused) and every such test is found by its calls (display_guard_scan.cmake).
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nexus_test {

constexpr int kDisplayRefused = 3;   // a failure, never ctest's skip code

// 0 when this test may reach the window server here, else kDisplayRefused after saying why on stderr.
inline int refuseWithoutTestDisplay(const char* test) {
    const char* allowed = std::getenv("NEXUS_TEST_DISPLAY");
    if (allowed != nullptr && std::strcmp(allowed, "1") == 0) return 0;
    std::fprintf(stderr,
        "%s: refused: this test reaches the window server of the machine it runs on (a window, the keyboard focus or a "
        "sound), which may be a person's screen; it runs only with NEXUS_TEST_DISPLAY=1, which the nightly's Mac jobs "
        "set (tests/window/display_guard.h)\n",
        test);
    return kDisplayRefused;
}

}  // namespace nexus_test
