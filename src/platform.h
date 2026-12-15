// The one thing the overlay needs from the system that Prax's lib/app does not give: covering the whole screen, the
// menu bar or the taskbar included. Everything else about the overlay (a borderless panel above other apps, on every
// Space and beside fullscreen apps, see-through, no Dock icon, the global hotkey, the keyboard) is Prax's (main.cpp).
// Each system's code is beside this file: platform_mac.mm (AppKit), platform_win.cpp (Win32) and platform_linux.cpp
// (Wayland, where the compositor sizes the surface and there is nothing to reach under Prax for).
//
// A request for Prax's author: Prax holds an overlay's size and position to the screen's work area, below the menu bar
// and above the Dock or the taskbar. On macOS (visibleFrame): at create (lib/app/backends/cocoa/src/app_cocoa.mm:
// 2767-2770), in prAppWindowSetExtent (:1912-1917, :1926-1927) and in prAppWindowSetPosition (:1105-1116). On Windows
// (rcWork): lib/app/backends/win32/src/app_win32.cpp placeNewWindow and its placement (:3373). An overlay placement
// that fills a display's whole frame would make these files go.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "build_parts.h"
#include "overlay.h"
#include "pr/surface.h"
#include "pr/geom.h"

namespace nexus {

// Where the window's error lines (stderr) go when it has no terminal. On Windows nexus is a GUI program, whose stderr
// goes nowhere unless whoever started it redirected it: then stderr is reopened, appending, onto nexus.log in `home`,
// the window's home (%USERPROFILE%\.nexus\client, client_home.h), and that path is returned. With `home` empty, or on
// macOS, stderr stays as it is, and the result is empty. Called once, first thing in main().
std::string startErrorLog(const std::string& home);

#if defined(_WIN32)
// Windows: stderr appended to the file at `path` (UTF-8), opened so that other programs may read it while nexus runs
// (FILE_SHARE_READ). False, with stderr as it was, when the file cannot be opened. startErrorLog's open, kept apart so
// that platform_win_unit checks it.
bool appendStderrTo(const std::string& path);
#endif

// Shows `text` to the person, for the one failure that launch must explain because nothing else would (the hotkey that
// did not register). On Windows a message box, which also names the error log; on Linux a desktop notification
// (desktop_notify.h), since the login item gives the window no terminal; on macOS nothing more than the line on stderr,
// which the caller has written already.
void showLaunchError(const std::string& text);

// Gives the window behind `surface` (prAppWindowSurface) the whole frame of the screen with the pointer on it, or of
// the main screen, menu bar or taskbar included. Returns false, changing nothing, if the surface is not this system's
// kind, the view has no window, or there is no screen. On iOS and iPadOS a scene's window is the system's to size and
// always fills the scene: true for a UIKit surface with a view in a window, else false. On Linux the overlay is a
// fullscreen Wayland surface, which main.cpp asks Prax for: true for a Wayland surface, else false.
#if NEXUS_MACOS
void prioritizeOverlayTransition(bool enabled);
void trackForegroundPriority(const PrSurface& surface, const std::function<void()>& hide, bool enabled);
void updateForegroundPriority(const PrSurface& surface, bool enabled);
// Display obstruction intersecting this view, in top-left logical view coordinates; empty on an unobscured display.
PrRect displayNotch(const PrSurface& surface);
#endif

// Desktop overlay only: block unsolicited focus changes where the OS supports it, or recover the keyboard.
// `restore` is true only after this showing has owned the keyboard. Hidden windows never acquire focus.
// Disable before an intentional hide, external browser handoff, or shutdown.
// On Linux nothing: a Wayland client can neither refuse nor take the keyboard, which is the compositor's to give.
#if NEXUS_MACOS || defined(_WIN32) || defined(__linux__)
void protectOverlayFocus(const PrSurface& surface, bool enabled, bool restore);
#endif

// Desktop overlay on macOS only, once as start creates it, while it is hidden:
//   - AppKit's own order-in and order-out animation off (animationBehavior None). AppKit's default zoom and fade ran on
//     its own clock, apart from nexus's frames: measured on the window server 2026-11-30, a show grew the panel in
//     before nexus's own frame was on it, and a hide kept it on screen shrinking at falling alpha for 337 ms after
//     nexus had hidden it (2 ms with None). That was the flash (Glenn, 2026-11-30: "i saw the nexus window flash again
//     just then"). The zoom and fade itself is kept, owned by nexus (toggle_motion.h, scaleOverlay below): the system
//     hotkey's show zooms and fades in from nexus's own frame, and its hide zooms and fades out and is off the screen
//     when it ends (Glenn, 2026-12-04: "get it back, and lock that in. we don't lose that."). A fix for something else
//     never removes it (AGENTS.md, "Launch and the overlay").
//   - never restored (restorable NO): AppKit never puts it back at launch; only a show (main.cpp carryOut) does.
#if NEXUS_MACOS
void prepareOverlayPanel(const PrSurface& surface);

// Desktop overlay on macOS only: the window drawn at `scale` of its size about its centre, by the window server (the
// transform AppKit's own zoom used), so nexus's frame is not drawn again or resized; 1 is as it is. False when the
// window server's transform cannot be set (then the toggle fades without the zoom, and says so once on stderr).
bool scaleOverlay(const PrSurface& surface, double scale);
#endif

// Desktop overlay on macOS only: the keyboard goes back to the app the person was in. The overlay is a non-activating
// panel, and its hide (Prax's setVisible, orderOut) asks nothing of the app from before: the keyboard was left to the
// window server, and after a dismiss Safari had no keyboard until clicked (owner, 2026-11-29).
// rememberOverlayFocusOwner, at each show, notes the app that has the keyboard: the frontmost app, or when nexus itself
// is frontmost the last other app that was. returnOverlayFocus, after the window is hidden, activates that app again
// when `giveBack` (overlay.h overlayReturnsFocus), and in any case forgets it. Nothing here shows or focuses the
// overlay, so no focus recovery can follow a hide.
// On Windows the same, among windows (overlay.h OverlayFocusOwner): the window in front at the show, or the other
// program's window the person went to while the overlay showed, is brought to the front again (SetForegroundWindow,
// which Windows allows nexus as the process that took the dismissing key or hotkey).
#if NEXUS_MACOS || defined(_WIN32)
void rememberOverlayFocusOwner(const PrSurface& surface);
void returnOverlayFocus(const PrSurface& surface, bool giveBack);
#endif

#if defined(_WIN32)
// Desktop overlay on Windows: `activated` is called, on the window's thread, when another program's window comes to the
// front while the overlay behind `surface` is visible, as macOS's NSWorkspaceDidActivateApplicationNotification hides
// it (trackForegroundPriority). nexus's own windows (a menu, a file dialog) taking the front never call it. A
// foreground WinEvent hook (SetWinEventHook, out of context, skipping nexus's own process); it also notes each other
// window the person goes to, for returnOverlayFocus.
void watchOtherPrograms(const PrSurface& surface, std::function<void()> activated);
#endif

// Desktop overlay: `switched` is called, on the window's thread, when the person uses the OS's app switcher while the
// overlay behind `surface` shows; main.cpp asks the rules (overlay.h OverlayRules::switchedAway), which hide it. Each
// platform reports the keys it can see and overlay.h appSwitcherHeld decides. On macOS, while the overlay has the
// keyboard and Command is held, Tab's key state is read each 8 ms (a local flagsChanged monitor starts and stops the
// read; CGEventSourceKeyState asks no permission), so the overlay hides on the press, while the switcher is up. On
// Windows, Alt or Win held as another program's window takes the front (the foreground hook of watchOtherPrograms,
// which must be set up first). On Linux the signal is main.cpp's (overlay.h SwitchOnLoss, over Prax's modifiers), as a
// Wayland client has no key state to read, so this is nothing there.
#if NEXUS_MACOS || defined(_WIN32) || defined(__linux__)
void watchAppSwitcher(const PrSurface& surface, std::function<void()> switched);
#endif

// Desktop overlay, macOS: `opened` is called, on the window's thread, when a launcher the client policy lists
// (`hide_when_apps_open`, which `listed` gives as it is now) opens over the overlay behind `surface` and takes its
// keyboard; main.cpp asks the rules (OverlayRules::switchedAway), which hide it. The decision is overlay.h
// LauncherWatch: at the overlay taking the keyboard the listed apps' on-screen windows are noted, and at its losing it
// a new one is the launcher (checked at the loss and again a moment after, for a panel ordered in just after it took
// the keyboard). The windows come from CGWindowListCopyWindowInfo, owner and layer only, which asks no permission; no
// key is registered or intercepted. The loss is marked a yield first, so the focus protection never takes the keyboard
// back from the launcher. trackForegroundPriority must be set up first. Elsewhere nothing yet.
#if NEXUS_MACOS
void watchLaunchers(const PrSurface& surface, std::function<std::vector<std::string>()> listed,
                    std::function<void()> opened);
// Tests only: where the on-screen windows are read from (CGWindowListCopyWindowInfo when unset).
void setScreenWindowSource(std::function<std::vector<ScreenWindow>()> source);
// What the person holds at the overlay's loss of the keyboard: Command and Tab (the app switcher) or a mouse button
// pressed at a point (screen coordinates) outside the overlay, either of which makes the loss a yield the focus
// protection never takes back.
struct HeldInput {
    bool command = false;
    bool tab = false;
    bool mouseButton = false;
    double mouseX = 0;
    double mouseY = 0;
};
// Tests only: where the held input is read from (the login session's own keyboard and mouse when unset). A test that
// reads the session's input decides by whatever the person at that machine holds (a CI runner on a desktop in use).
void setHeldInputSource(std::function<HeldInput()> source);
#endif

bool coverScreen(const PrSurface& surface);

// System notifications, for the sessions that need the person (frame_host.h FrameHost::notify,
// docs/ui-configuration.md "Attention"): on macOS the notification centre's (UserNotifications), on Windows a balloon on
// a notification-area icon, which Windows shows as a toast (platform_win.cpp says why not a WinRT toast; notice_tray.h
// keeps whose balloon is up). notificationsStart, once at launch: `wake`, called on any thread when a click arrives (on
// macOS also the delegate that takes it). postNotification shows one for `session` (replacing that session's earlier
// one; on Windows the balloon of the latest post is the one up, and the icon stands while any session's notice does);
// on macOS the first post asks the person's permission, once, and a refusal is said once on stderr; on Windows a shell
// that refuses the icon or the balloon is said once on stderr. withdrawNotification takes a session's away (its mark was
// read on some window). takeNotificationClicks: the sessions whose notification the person clicked since the last call,
// oldest first (on Windows a click on the icon is the newest outstanding session's). Nothing happens on macOS in a
// process with no bundle identifier (a test binary), which the notification centre refuses. `sound`
// (ui_flags.notification_sound) plays the system's notification sound with it on macOS, Windows (the balloon without
// NIIF_NOSOUND, notice_tray.h balloonFlags) and Linux (the desktop's message-new-instant sound, desktop_notify.h), and
// keeps each quiet without it. `whenActive` (ui_flags.notification_when_active) shows it, banner and sound, while nexus
// is the active app too; off, a notice posted while nexus is active is kept without either (notice_look.h): in macOS's
// list, in the Linux desktop's history (low urgency), or behind Windows' notification-area icon. `active` is whether
// nexus's window has the keyboard now (main.cpp); macOS's centre knows that for itself and ignores it.
// On iOS and iPadOS the notification centre's, as on macOS (platform_ios.mm), while the app runs: one in the
// background is suspended and its link with it, so a notice there wants a push, which is not built.
// On Linux the desktop's notification service over the session bus (desktop_notify.h), connected at the first post:
// no permission is asked (the desktop has none to ask), a click is the notice's default action, and a desktop with no
// notification server is said once on stderr.
#if NEXUS_MACOS || defined(_WIN32) || defined(__linux__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
void notificationsStart(std::function<void()> wake);
void postNotification(std::uint64_t session, const std::string& title, const std::string& body, bool sound = true,
                      bool whenActive = true, bool active = false);
void withdrawNotification(std::uint64_t session);
std::vector<std::uint64_t> takeNotificationClicks();
#endif

#if !NEXUS_PROCESSES
// Lets the UIKit view behind `surface` go as the first responder, so that Prax, raising the keyboard at the end of this
// frame, makes it the first responder afresh and the system presents its keyboard whole (keyboard_start.h). Nothing
// for any other surface.
void releaseFirstResponder(const PrSurface& surface);
// Lets the window's sounds (ui_sounds.h) mix with what other apps play and keep to the Ring/Silent switch, as a
// keyboard's clicks do (AVAudioSessionCategoryAmbient). Without it the app's audio session is the system's default, solo
// ambient, and the first cue would stop the person's music. Called once at launch; the voice (voice/speech_apple.mm)
// sets a category of its own while it listens or speaks.
void mixSoundsWithOthers();
#endif

} // namespace nexus
