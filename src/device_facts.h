// What the device is and what its system shows, read by the shared window code so that each phone and tablet rule is
// written once and keyed on these facts: a platform sets its facts and gets every rule, with no second implementation
// (iOS and iPadOS here; the Android port sets the same facts). The form factor itself is View::idiom ("desktop", "pad"
// or "phone", idiom.h), which the client policy reads as ui.idiom.
#pragma once

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace nexus {

struct DeviceFacts {
    // The system shows the time on screen at all times (the status bar of iOS, iPadOS and Android), so the window's
    // header draws no clock of its own and its room goes to the tabs. Desktops (macOS, Windows, Linux) keep theirs.
    bool systemShowsClock = false;
};

// This build's facts.
constexpr DeviceFacts buildDeviceFacts() {
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__ANDROID__)
    return {.systemShowsClock = true};
#else
    return {.systemShowsClock = false};
#endif
}

} // namespace nexus
