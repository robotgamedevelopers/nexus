// macOS: Command-Escape for the window's view. AppKit never gives a view a keyDown: for Command-Escape: once no
// performKeyEquivalent: takes the chord, NSWindow turns it into a cancel command (doCommandBySelector: cancel:, or
// cancelOperation:), as it does Command-Period. Prax's view forwards every Command chord from its keyDown: and drops
// such commands (app_appkit_window.mm keyDown:, doCommandBySelector:), so the chord never reached nexus: its stop
// binding (policy/rules/client/window.star, Command+Escape) did nothing, and with no responder for the cancel AppKit
// beeped (owner, 2026-11-29). forwardCommandEscape takes the chord ahead of AppKit's dispatch, in a local event
// monitor, while the view's window is the key window, and hands it to `deliver` instead, with the other modifiers held.
//
// tests/window/key_forward_test.mm drives the chord through NSApp sendEvent: and the real responder chain.

#pragma once

#include <functional>

namespace nexus {

// The modifiers held with Command, beyond it.
enum KeyForwardModifier : unsigned { kForwardShift = 1, kForwardControl = 2, kForwardAlt = 4 };

// Starts forwarding Command-Escape pressed while the window of `view` (an NSView*, a PrSurface's handle) is key:
// `deliver` is called with the other modifiers, once per press (not for its repeats), and AppKit sees nothing of it.
// The returned monitor stops with stopForwarding. Null when `view` is null.
void* forwardCommandEscape(void* view, std::function<void(unsigned modifiers)> deliver);
void stopForwarding(void* monitor);

} // namespace nexus
