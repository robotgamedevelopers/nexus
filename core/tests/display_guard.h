// The guard of a test that reaches the window server of the machine it runs on: a window, the keyboard focus, an
// activation. From v1.0.80 tests/window/display_guard.h. The Macs that run pull-request jobs are logged in as a person,
// so such a test runs only where NEXUS_TEST_DISPLAY=1 says that nobody is at the screen; elsewhere it refuses before any
// AppKit call, and fails.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace display_guard {

inline bool allowed(const char* test) {
    const char* value = std::getenv("NEXUS_TEST_DISPLAY");
    if (value != nullptr && std::strcmp(value, "1") == 0) return true;
    std::fprintf(stderr, "%s: refused: it opens windows and moves the keyboard focus on this machine's screen, which may "
                 "be a person's; set NEXUS_TEST_DISPLAY=1 on a Mac nobody is using\n", test);
    return false;
}

}  // namespace display_guard
