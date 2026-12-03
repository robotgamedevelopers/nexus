// When the overlay shows and hides: the rules alone, apart from the window that carries them out. main.cpp asks these
// rules at each input and does what they answer through Prax's lib/app (prAppWindowSetVisible, prAppWindowFocus). What
// the window reports, whether it is visible and whether it has the keyboard (prAppWindowIsActive), comes in as
// arguments, so the rules run without a window. No OS, no time.
//
// The owner's rules: the hotkey hides an overlay that is up with the keyboard, and shows it from any other state (so
// after Command-Tab the next press shows it, not merely re-activates it). Escape hides it. Once a shown overlay has had
// the keyboard, losing it (Command-Tab, a click on another app) hides it. One that never took the keyboard is hidden
// when the check after its show finds it without, rather than stand over other apps. The OS's app switcher (Command-Tab
// on macOS; Alt-Tab and Win-Tab on Windows; Alt-Tab and Super-Tab on Linux) hides a shown overlay at once, on the
// switch, whatever its keyboard (Glenn, 2026-12-02: "When ctrl-tab is pressed (handled by OS), please hide nexus
// overlay", "cmd-tab", "it fixes a lot of issues with the focus", "same for other platforms (e.g alt-tab on windows)").
//
// Model: models/Overlay.tla. tests/model/overlay_walk.cpp drives these rules and writes traces that
// models/OverlayTrace.tla checks against the model.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

// What the window does next.
enum class OverlayAct {
    None,
    Show,       // cover the screen, show the window and give it the keyboard, and start the key check
    Hide,       // hide the window
};

class OverlayRules {
public:
    // The hotkey: Hide if the overlay is visible and has the keyboard, Show otherwise.
    OverlayAct hotkey(bool visible, bool active);

    // Escape: Hide if the overlay is visible.
    OverlayAct escape(bool visible);

    // At each frame (a change of either input asks for one): a visible overlay with the keyboard is noted as having had
    // it; one that has had it and lost it is hidden.
    OverlayAct observe(bool visible, bool active);

    // The check after a show: a visible overlay without the keyboard is hidden. One with it is noted as having had it.
    OverlayAct keyCheck(bool visible, bool active);

    // The person used the OS's app switcher (appSwitcherHeld): Hide if the overlay is visible, with the keyboard or
    // without, as the hotkey's hide. main.cpp carries it out as a hand-off: the keyboard is the switcher's to give, so
    // nexus gives none back (overlayReturnsFocus). Model: Overlay.tla Switch, SwitchedIsHidden, SwitchKeepsKeyboard.
    OverlayAct switchedAway(bool visible);

    // True once the overlay has had the keyboard since it was last shown.
    bool keyed() const { return keyed_; }

private:
    OverlayAct act(OverlayAct a);

    bool keyed_ = false;
};

// The OS's app switcher, per platform. Each platform layer reports the keys it can see (platform.h watchAppSwitcher)
// and this alone decides whether they are the switcher:
//   Mac      Command and Tab, read while the overlay has the keyboard (the switch completes on Command's release, by
//            when Tab is up, so a read at the loss of the keyboard misses it; the switcher takes Tab, so it is read
//            from the key state, never from an event).
//   Windows  Alt or Win held as another window takes the front (the switcher's own window, at the press): Alt-Tab,
//            Win-Tab.
//   Linux    Alt or Super held as the overlay loses the keyboard: Alt-Tab, Super-Tab. The compositor takes Tab, so a
//            Wayland client never sees it; the modifiers are the last the compositor sent.
enum class SwitcherOs { Mac, Windows, Linux };
struct HeldKeys {
    bool command = false;   // macOS Command
    bool alt = false;       // Alt (Option on a Mac keyboard)
    bool super = false;     // Win on Windows, Super on Linux
    bool tab = false;
};
bool appSwitcherHeld(SwitcherOs os, HeldKeys held);

// The Linux signal (platform.h watchAppSwitcher): the overlay losing the keyboard, seen at a frame, with the modifiers
// the compositor last reported (Prax's events). keys() at each key event; frame() at each frame, before the rules'
// observe, is true once, when an overlay that had the keyboard at the frame before has lost it with Alt or Super held.
class SwitchOnLoss {
public:
    void keys(HeldKeys held) { held_ = held; }
    bool frame(bool visible, bool active, SwitcherOs os);

private:
    bool had_ = false;
    HeldKeys held_{};
};

// A launcher opening over the overlay hides it (Glenn, 2026-12-03: "whenever I launch quicksilver via control-space, can
// you please hide the nexus window." / "this will remove teh last focus weirdness"). The apps are client policy,
// `hide_when_apps_open` (bundle ids; stock Quicksilver's, com.blacktree.Quicksilver), never code. Quicksilver's
// Control-Space interface is a non-activating borderless panel (its QSBorderlessWindow): it takes the keyboard without
// activating Quicksilver, so macOS posts no NSWorkspaceDidActivateApplicationNotification and Quicksilver posts nothing
// outside its own process. What nexus does see, with no permission asked, is its overlay losing the keyboard, and the
// window list's owners (CGWindowListCopyWindowInfo gives each window's owner and layer without Screen Recording; only
// window titles need it). So at the loss, a window of a listed app that was not on screen when the overlay took the
// keyboard is the launcher opening: main.cpp carries it out as the app switcher's hide (OverlayRules::switchedAway, the
// model's Switch: hidden as the hotkey hides, the keyboard left with the launcher), so the next hotkey shows the
// overlay exactly as it was. platform.h watchLaunchers reads the windows; this decides, with no OS.
struct ScreenWindow {
    std::uint32_t id = 0;       // the window server's number
    std::string bundle;         // the owner's bundle id; empty for an owner with none
    int layer = 0;              // the window's level (kCGWindowLayer)
};
bool launcherListed(const std::vector<std::string>& listed, std::string_view bundle);
class LauncherWatch {
public:
    // The overlay took the keyboard: the listed apps' windows on screen now are not a launcher opening (a shelf, a
    // window already up).
    void keyed(const std::vector<ScreenWindow>& onScreen, const std::vector<std::string>& listed);
    // The overlay lost the keyboard: true when a listed app has a window on screen that was not there at keyed(), other
    // than in the menu bar (its status item). The window found is noted, so one opening is told once.
    bool keyLost(const std::vector<ScreenWindow>& onScreen, const std::vector<std::string>& listed);

private:
    std::vector<std::uint32_t> seen_;
};

// Whether the overlay's window closing means it failed. Prax closes a window whose swap chain cannot be made before
// the window's open, and tells a program that created the window itself only through its close, which comes whether
// or not it opened (Prax 2908525 studio_window.cpp open 377-393, studio_window.h 91). nexus never closes the overlay,
// and the run closes it only after shutdown: so a close before open, outside shutdown, is Prax refusing the window.
// `opened`: main.cpp open() ran; `stopping`: the run's shutdown has begun.
bool overlayCloseFailed(bool opened, bool stopping);
// Eligibility only. Native focus recovery occurs before observe(), and may be refused by the OS.
bool overlayMayRestoreFocus(bool enabled, bool visible, bool keyed, bool yielded);
// After a hide: whether nexus gives the keyboard back to the app that had it before the overlay showed (platform.h
// returnOverlayFocus). Only an overlay that held the keyboard as it hid gives it back: one that had lost it (Command-Tab,
// a click on another app) leaves it where the person put it, and a hide that hands off to the browser (`handOff`)
// leaves it to the browser. Owner, 2026-11-29: after a dismiss, the app from before (Safari) must take the keyboard
// with no click. Model: Overlay.tla HideReturnsKeyboard and HideKeepsOthers.
bool overlayReturnsFocus(bool hadKeyboard, bool handOff);

// Which window takes the keyboard back after a hide, on Windows (platform_win.cpp), apart from the OS so that it runs
// in tests: the choice platform_mac.mm makes among apps (rememberOverlayFocusOwner, returnOverlayFocus), made among
// windows. A window is the system's handle as a number; 0 is none. Only other programs' windows are given in.
class OverlayFocusOwner {
public:
    // Another program's window came to the front. It is the last one the person was in; while the overlay shows, the
    // person went there, so a hand-back after this hide goes to it, never to the window from before the show.
    void otherActivated(std::uintptr_t window, bool overlayShown);
    // At a show: `front`, the window in front if it is another program's (else 0), has the keyboard to give back; with
    // none, the last other window the person was in.
    void shown(std::uintptr_t front);
    // After a hide: the window to give the keyboard to, when `giveBack` (overlayReturnsFocus); 0 for none. The owner is
    // forgotten in any case. One that no longer exists (`alive` false) gives way to `front`, then to the last other
    // window.
    std::uintptr_t hidden(bool giveBack, std::uintptr_t front, const std::function<bool(std::uintptr_t)>& alive);
    std::uintptr_t owner() const { return owner_; }

private:
    std::uintptr_t owner_ = 0;
    std::uintptr_t lastOther_ = 0;
};

} // namespace nexus
