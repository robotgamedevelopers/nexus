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
    // A hardware keyboard is attached to a device that also has an on-screen one (a tablet's or a phone's, any OS; Prax's
    // PrAppFrame::hardwareKeyboard, set each frame by the platform's window code). It is the input, preferred to the
    // on-screen keyboard: no keyboard room is kept and the content keeps its whole height (roomAboveKeyboard), and the
    // keys follow the desktop's rules, so a tap outside the prompt does not end editing (FrameHost::watchTap). With
    // none, a tap on the prompt brings up the on-screen keyboard. Never set by the build: false until a frame says so.
    bool hardwareKeyboard = false;
    // The software keyboard occupies part of the viewport this frame (roomAboveKeyboard).
    bool softwareKeyboard = false;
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
