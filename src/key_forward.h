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

// macOS: Command-H for the window's view, hide mode's key (docs/policy.md, "Hide mode"; Glenn, 2026-11-30: "For example,
// if I go cmd-h"). Prax's application menu (app_appkit_menu.mm applicationMenuItem, which nexus cannot change: Prax is
// pinned) gives Hide the key equivalent Command-H, and AppKit asks the main menu for a key equivalent before the view
// sees the key, so the press hid the whole app. releaseHideKey takes the key from every item of the main menu that
// hides the app (the action hide:): Hide stays in the menu with no key, and Command-H goes on to the view, as every
// other Command chord does. Hide Others keeps Command-Option-H. Returns how many items it changed.
int releaseHideKey();

} // namespace nexus
