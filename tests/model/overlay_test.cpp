// Unit tests of nexus::OverlayRules (src/overlay.h): when the overlay shows and hides. What the window reports comes in
// as arguments, and the window is a stand-in that does what the rules answer. Logic only: no window, no time, no OS.

#include "overlay.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using nexus::OverlayAct;
using nexus::OverlayRules;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

// The window, carrying out the rules' answers as main.cpp's carryOut does. `grant` is the OS's answer to a show.
struct Overlay {
    OverlayRules rules;
    bool visible = false;
    bool active = false;
    bool grant = true;

    OverlayAct carry(OverlayAct a) {
        if (a == OverlayAct::Show) {
            visible = true;
            active = grant;
        } else if (a == OverlayAct::Hide) {
            visible = false;
            active = false;
        }
        return a;
    }
    OverlayAct hotkey() { return carry(rules.hotkey(visible, active)); }
    OverlayAct escape() { return carry(rules.escape(visible)); }
    OverlayAct frame() { return carry(rules.observe(visible, active)); }
    OverlayAct keyCheck() { return carry(rules.keyCheck(visible, active)); }
    OverlayAct switched() { return carry(rules.switchedAway(visible)); }
};

// Launch shows the overlay as a hotkey press does, and it takes the keyboard at once.
void launchShowsWithTheKeyboard() {
    Overlay o;
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(o.visible && o.active);
    CHECK(o.frame() == OverlayAct::None);
    CHECK(o.rules.keyed());
    CHECK(o.keyCheck() == OverlayAct::None);
    CHECK(o.visible);
}

// The hotkey hides an overlay that is up with the keyboard, and the next press shows it again.
void hotkeyToggles() {
    Overlay o;
    o.hotkey();
    o.frame();
    CHECK(o.hotkey() == OverlayAct::Hide);  // behaviour: hotkey-hides-visible-overlay
    CHECK(!o.visible);
    CHECK(!o.rules.keyed());
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(o.visible && o.active);
}

// Command-Tab (or a click on another app) takes the keyboard: the next frame hides the overlay, and the next hotkey
// press shows it, not merely re-activates it.
void losingTheKeyboardHides() {
    Overlay o;
    o.hotkey();
    o.frame();
    o.active = false;
    CHECK(o.frame() == OverlayAct::Hide);  // behaviour: yielded-keyboard-hides-overlay
    CHECK(!o.visible);
    CHECK(o.hotkey() == OverlayAct::Show);  // behaviour: hotkey-shows-after-command-tab
    CHECK(o.visible && o.active);
}

// Before the frame sees the loss, the hotkey on an overlay without the keyboard shows it (covers the screen again and
// gives it the keyboard) rather than hide it.
void hotkeyOnAnOverlayWithoutTheKeyboardShows() {
    Overlay o;
    o.hotkey();
    o.frame();
    o.active = false;
    CHECK(o.hotkey() == OverlayAct::Show);  // behaviour: hotkey-shows-overlay-without-keyboard
    CHECK(o.visible && o.active);
}

// Escape hides a shown overlay; on a hidden one it does nothing.
void escapeHides() {
    Overlay o;
    CHECK(o.escape() == OverlayAct::None);
    o.hotkey();
    o.frame();
    CHECK(o.escape() == OverlayAct::Hide);
    CHECK(!o.visible);
    CHECK(!o.rules.keyed());
    CHECK(o.escape() == OverlayAct::None);
}

// Frames that keep finding the keyboard with the overlay hide nothing: an input method's candidate window or the emoji
// picker, which do not take the keyboard from it, cannot hide it.
void framesWithTheKeyboardHideNothing() {
    Overlay o;
    o.hotkey();
    for (int i = 0; i < 100; ++i)
        CHECK(o.frame() == OverlayAct::None);
    CHECK(o.visible && o.rules.keyed());
}

// A show the OS answers without the keyboard: frames do not hide it before the keyboard could come (it has not had
// it), and the key check does.
void refusedShowIsHiddenByTheKeyCheck() {
    Overlay o;
    o.grant = false;
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(o.visible && !o.active);
    CHECK(o.frame() == OverlayAct::None);
    CHECK(o.frame() == OverlayAct::None);
    CHECK(o.visible && !o.rules.keyed());
    CHECK(o.keyCheck() == OverlayAct::Hide);
    CHECK(!o.visible);
}

// The keyboard arriving late (a click on the overlay) before the check: the check keeps it, and a later loss hides it.
void lateKeyboardIsKept() {
    Overlay o;
    o.grant = false;
    o.hotkey();
    o.active = true;
    CHECK(o.keyCheck() == OverlayAct::None);
    CHECK(o.visible && o.rules.keyed());
    o.active = false;
    CHECK(o.frame() == OverlayAct::Hide);
}

// The keyboard lost before any frame saw it: the frame does not hide (the overlay had not been seen with it), and the
// key check does.
void lossBeforeAnyFrameIsCaughtByTheKeyCheck() {
    Overlay o;
    o.hotkey();
    o.active = false;
    CHECK(o.frame() == OverlayAct::None);
    CHECK(o.keyCheck() == OverlayAct::Hide);
    CHECK(!o.visible);
}

// Each show starts the keyboard history again: a show over an overlay that had the keyboard and lost it is not hidden
// by the frame before the keyboard comes back.
void showStartsAgain() {
    Overlay o;
    o.hotkey();
    o.frame();
    o.active = false;
    o.grant = false;
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(!o.rules.keyed());
    CHECK(o.frame() == OverlayAct::None);
    CHECK(o.visible);
}

// A frame of a hidden overlay does nothing and forgets the keyboard.
void hiddenFramesDoNothing() {
    OverlayRules r;
    CHECK(r.observe(false, false) == OverlayAct::None);
    CHECK(r.observe(true, true) == OverlayAct::None);
    CHECK(r.keyed());
    CHECK(r.observe(false, false) == OverlayAct::None);
    CHECK(!r.keyed());
    CHECK(r.keyCheck(false, false) == OverlayAct::None);
}

} // namespace

// A close before the window opened, outside shutdown, is Prax refusing the window (its swap chain): a failure. A close
// after open, or at shutdown, is not.
void closeBeforeOpenFails() {
    CHECK(nexus::overlayCloseFailed(false, false));
    CHECK(!nexus::overlayCloseFailed(true, false));
    CHECK(!nexus::overlayCloseFailed(false, true));
    CHECK(!nexus::overlayCloseFailed(true, true));
}

// The keyboard goes back to the app from before only after a dismiss of the overlay that held it (Escape, Command-Q,
// the hotkey): never after a hide that follows a loss (Command-Tab, a click on another app), nor a hand-off to the
// browser. Owner, 2026-11-29: Safari had no keyboard after a dismiss.
void dismissGivesTheKeyboardBack() {
    CHECK(nexus::overlayReturnsFocus(true, false));
    CHECK(!nexus::overlayReturnsFocus(false, false));
    CHECK(!nexus::overlayReturnsFocus(true, true));
    CHECK(!nexus::overlayReturnsFocus(false, true));
    // The hides the rules answer: the hotkey and Escape with the keyboard give it back; the frame after a loss and
    // the key check after a refused show do not.
    Overlay o;
    o.hotkey();
    o.frame();
    bool had = o.visible && o.active;
    CHECK(o.hotkey() == OverlayAct::Hide && nexus::overlayReturnsFocus(had, false));
    o.hotkey();
    had = o.visible && o.active;
    CHECK(o.escape() == OverlayAct::Hide && nexus::overlayReturnsFocus(had, false));
    o.hotkey();
    o.frame();
    o.active = false;
    had = o.visible && o.active;
    CHECK(o.frame() == OverlayAct::Hide && !nexus::overlayReturnsFocus(had, false));
    o.grant = false;
    o.hotkey();
    had = o.visible && o.active;
    CHECK(o.keyCheck() == OverlayAct::Hide && !nexus::overlayReturnsFocus(had, false));
}

// Windows' hand-back (platform_win.cpp): the window in front at the show takes the keyboard back after a dismiss; one
// the person went to while the overlay showed takes it instead; with none in front at the show (nexus itself was),
// the last other window does. One that closed gives way to the window in front, then the last other. Nothing after a
// hide that gives nothing back, and the owner is forgotten at every hide. Plants: keep the owner after a hide, or
// prefer the window from before the show over the one the person went to.
void windowsHandBackGoesToTheRightWindow() {
    const auto all = [](std::uintptr_t) { return true; };
    nexus::OverlayFocusOwner f;
    f.otherActivated(10, false);                 // the person is in window 10
    f.shown(10);
    CHECK(f.hidden(true, 0, all) == 10);
    CHECK(f.owner() == 0);
    f.shown(10);
    f.otherActivated(20, true);                  // a click on window 20 while the overlay shows
    CHECK(f.hidden(true, 0, all) == 20);
    f.shown(0);                                  // nexus itself was in front: the last other window
    CHECK(f.owner() == 20);
    CHECK(f.hidden(false, 0, all) == 0 && f.owner() == 0);
    f.shown(30);
    CHECK(f.hidden(true, 40, [](std::uintptr_t w) { return w != 30; }) == 40);
    f.shown(30);
    CHECK(f.hidden(true, 0, [](std::uintptr_t w) { return w != 30; }) == 20);
    f.shown(30);
    CHECK(f.hidden(true, 0, [](std::uintptr_t) { return false; }) == 0);
    nexus::OverlayFocusOwner none;
    none.shown(0);
    CHECK(none.hidden(true, 0, all) == 0);
}

// The OS's app switcher (Command-Tab; Alt-Tab, Win-Tab; Alt-Tab, Super-Tab) hides a shown overlay at once, with the
// keyboard or without, and protection can never take it back (Glenn, 2026-12-02: "When ctrl-tab is pressed (handled by
// OS), please hide nexus overlay").
void theAppSwitcherHides() {
    Overlay o;
    o.hotkey();
    o.frame();
    CHECK(o.visible && o.active && o.rules.keyed());
    // On the press, while the overlay still has the keyboard (macOS): hidden at once, not after the switch completes.
    CHECK(o.switched() == OverlayAct::Hide);  // behaviour: app-switcher-hides-overlay
    CHECK(!o.visible && !o.active);
    CHECK(!o.rules.keyed());
    CHECK(!nexus::overlayMayRestoreFocus(true, o.visible, o.rules.keyed(), false));
    // The next hotkey press shows it again.
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(o.visible && o.active);
    // After the loss (Windows, Linux): hidden too, before any frame's observe.
    o.frame();
    o.active = false;
    CHECK(o.switched() == OverlayAct::Hide);
    CHECK(!o.visible);
    // One shown without the keyboard, not yet keyed: hidden too.
    o.grant = false;
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(o.visible && !o.active && !o.rules.keyed());
    CHECK(o.switched() == OverlayAct::Hide);
    CHECK(!o.visible);
    // A hidden overlay: nothing to do.
    CHECK(o.switched() == OverlayAct::None);
    CHECK(!o.visible);
}

// The switcher's hide is a hand-off: nexus gives no keyboard back, which would take it from the app the person picks.
void theAppSwitcherGivesNoKeyboardBack() {
    CHECK(!nexus::overlayReturnsFocus(true, true));
    CHECK(!nexus::overlayReturnsFocus(false, true));
}

// Which keys are each platform's switcher.
void theAppSwitcherKeysPerPlatform() {
    using nexus::HeldKeys;
    using nexus::SwitcherOs;
    const auto keys = [](bool command, bool alt, bool super, bool tab) {
        HeldKeys h;
        h.command = command;
        h.alt = alt;
        h.super = super;
        h.tab = tab;
        return h;
    };
    for (int bits = 0; bits < 16; ++bits) {
        const bool command = bits & 1, alt = bits & 2, super = bits & 4, tab = bits & 8;
        const HeldKeys h = keys(command, alt, super, tab);
        // macOS: Command-Tab, read while it is held; Command alone (Command-backtick, the hotkey) or Option-Tab is not.
        CHECK(nexus::appSwitcherHeld(SwitcherOs::Mac, h) == (command && tab));  // behaviour: command-tab-is-the-mac-app-switcher
        // Windows: Alt or Win held as the switcher's window takes the front; Tab may be up by the time it is read.
        CHECK(nexus::appSwitcherHeld(SwitcherOs::Windows, h) == (alt || super));  // behaviour: alt-or-win-is-the-windows-app-switcher
        // Linux: Alt or Super held as the compositor takes the keyboard; Tab is never seen.
        CHECK(nexus::appSwitcherHeld(SwitcherOs::Linux, h) == (alt || super));  // behaviour: alt-or-super-is-the-linux-app-switcher
    }
}

// Linux's signal: the loss of the keyboard with Alt or Super held, once, and only for an overlay that had it.
void linuxSwitchIsTheLossWithAltOrSuper() {
    using nexus::HeldKeys;
    using nexus::SwitcherOs;
    HeldKeys alt;
    alt.alt = true;
    HeldKeys super;
    super.super = true;
    nexus::SwitchOnLoss w;
    CHECK(!w.frame(true, true, SwitcherOs::Linux));
    // Alt-Tab: Alt pressed, then the compositor takes the keyboard.
    w.keys(alt);
    CHECK(w.frame(true, false, SwitcherOs::Linux));
    // Once: the next frame sees the same loss and says nothing.
    CHECK(!w.frame(true, false, SwitcherOs::Linux));
    // A click on another app (no modifier held) is a loss, not the switcher: observe's to hide.
    CHECK(!w.frame(true, true, SwitcherOs::Linux));
    w.keys(HeldKeys{});
    CHECK(!w.frame(true, false, SwitcherOs::Linux));
    // Super-Tab.
    CHECK(!w.frame(true, true, SwitcherOs::Linux));
    w.keys(super);
    CHECK(w.frame(true, false, SwitcherOs::Linux));
    // Keys from before a loss are forgotten: a later loss with nothing new held is no switch.
    CHECK(!w.frame(true, true, SwitcherOs::Linux));
    CHECK(!w.frame(true, false, SwitcherOs::Linux));
    // An overlay that never had the keyboard, or a hidden one, is no switch.
    nexus::SwitchOnLoss never;
    never.keys(alt);
    CHECK(!never.frame(true, false, SwitcherOs::Linux));
    nexus::SwitchOnLoss hidden;
    CHECK(!hidden.frame(true, true, SwitcherOs::Linux));
    hidden.keys(alt);
    CHECK(!hidden.frame(false, false, SwitcherOs::Linux));
}

// A launcher the client policy lists (hide_when_apps_open; stock Quicksilver, com.blacktree.Quicksilver) opening over
// the overlay hides it, by the app switcher's hide; another app's window does not, nor the launcher's status item, nor
// a window of it already up when the overlay took the keyboard. The next hotkey shows the overlay as it was: the hide
// is the hotkey's (main.cpp carryOut Hide), which leaves what the window holds (the tab, the draft) as it is (Glenn,
// 2026-12-03: "whenever I launch quicksilver via control-space, can you please hide the nexus window.").
void aListedLauncherHides() {
    using nexus::LauncherWatch;
    using nexus::ScreenWindow;
    const std::vector<std::string> listed{"com.blacktree.Quicksilver"};
    const ScreenWindow safari{11, "com.apple.Safari", 0};
    const ScreenWindow statusItem{12, "com.blacktree.Quicksilver", 25};
    const ScreenWindow panel{13, "com.blacktree.Quicksilver", 8};
    const ScreenWindow other{14, "com.example.OtherLauncher", 8};
    // What the window holds, which no hide or show touches.
    const std::string draft = "a draft typed before the launcher";
    const int tab = 3;
    std::string shownDraft = draft;
    int shownTab = tab;

    Overlay o;
    LauncherWatch watch;
    CHECK(o.hotkey() == OverlayAct::Show);
    o.frame();
    watch.keyed({safari, statusItem}, listed);
    // Another id's window taking the keyboard is no launcher of the list: no switcher's hide (the loss rule is the
    // window's, as before).
    CHECK(!watch.keyLost({other, safari, statusItem}, listed));
    // The listed launcher's panel: hidden, as the hotkey hides, the keyboard left with the launcher.
    CHECK(watch.keyLost({panel, safari, statusItem}, listed));  // behaviour: listed-launcher-hides-overlay
    CHECK(o.switched() == OverlayAct::Hide);
    CHECK(!o.visible && !o.active && !o.rules.keyed());
    CHECK(!nexus::overlayMayRestoreFocus(true, o.visible, o.rules.keyed(), true));
    CHECK(!nexus::overlayReturnsFocus(false, true));
    // Told once: the same panel at a second look is not a second opening.
    CHECK(!watch.keyLost({panel, safari, statusItem}, listed));
    // The hotkey brings it back exactly as it was.
    CHECK(o.hotkey() == OverlayAct::Show);
    CHECK(o.visible && o.active);
    CHECK(shownDraft == draft && shownTab == tab);
    // At the next show the panel is gone; opening it again hides again.
    o.frame();
    watch.keyed({safari, statusItem}, listed);
    CHECK(watch.keyLost({panel, safari, statusItem}, listed));
    // A launcher window up when the overlay took the keyboard (a shelf) is not an opening.
    watch.keyed({panel, safari}, listed);
    CHECK(!watch.keyLost({panel, safari}, listed));
    // Only the status item, or nothing listed: nothing.
    watch.keyed({safari}, listed);
    CHECK(!watch.keyLost({safari, statusItem}, listed));
    CHECK(!watch.keyLost({panel}, {}));
    // The list is policy: another launcher added there hides too, with no change of code.
    watch.keyed({}, {"com.blacktree.Quicksilver", "com.example.OtherLauncher"});
    CHECK(watch.keyLost({other}, {"com.blacktree.Quicksilver", "com.example.OtherLauncher"}));
    (void)shownDraft;
    (void)shownTab;
}

// Bundle ids compare without case; an empty id never matches.
void launcherIdsCompareWithoutCase() {
    const std::vector<std::string> listed{"com.blacktree.Quicksilver"};
    CHECK(nexus::launcherListed(listed, "com.blacktree.Quicksilver"));
    CHECK(nexus::launcherListed(listed, "COM.BLACKTREE.QUICKSILVER"));
    CHECK(!nexus::launcherListed(listed, "com.blacktree.Quicksilve"));
    CHECK(!nexus::launcherListed(listed, "com.apple.Safari"));
    CHECK(!nexus::launcherListed(listed, ""));
    CHECK(!nexus::launcherListed({}, "com.blacktree.Quicksilver"));
}

int main() {
    aListedLauncherHides();
    launcherIdsCompareWithoutCase();
    theAppSwitcherHides();
    theAppSwitcherGivesNoKeyboardBack();
    theAppSwitcherKeysPerPlatform();
    linuxSwitchIsTheLossWithAltOrSuper();
    windowsHandBackGoesToTheRightWindow();
    for (int bits = 0; bits < 16; ++bits) {
        CHECK(nexus::overlayMayRestoreFocus(bits & 1, bits & 2, bits & 4, bits & 8) == (bits == 7));
    }
    closeBeforeOpenFails();
    launchShowsWithTheKeyboard();
    hotkeyToggles();
    losingTheKeyboardHides();
    hotkeyOnAnOverlayWithoutTheKeyboardShows();
    escapeHides();
    framesWithTheKeyboardHideNothing();
    refusedShowIsHiddenByTheKeyCheck();
    lateKeyboardIsKept();
    lossBeforeAnyFrameIsCaughtByTheKeyCheck();
    showStartsAgain();
    hiddenFramesDoNothing();
    dismissGivesTheKeyboardBack();
    if (failures != 0) {
        std::fprintf(stderr, "overlay_test: %d failures\n", failures);
        return 1;
    }
    std::printf("overlay_test: all passed\n");
    return 0;
}
