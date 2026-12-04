// The Linux part of platform.h. nexus on Linux is a Wayland client (AGENTS.md, "Platform targets"), and a Wayland
// client neither places nor sizes its own surface: the compositor does. So there is nothing here that reaches under
// Prax, as platform_mac.mm and platform_win.cpp do. Where the compositor has wlr-layer-shell (sway, Hyprland, KDE,
// river, labwc), Prax makes the overlay a surface of the overlay layer, which covers the whole output, bars and panels
// included, above every window; elsewhere (GNOME) it covers its screen by the fullscreen state, which main.cpp asks
// Prax for (prAppWindowSetState).
// Notifications are the desktop's own, over the session bus (desktop_notify.h).

#include "platform.h"

#include <cstdlib>
#include <mutex>

#include "desktop_notify.h"

namespace nexus {

namespace {

std::mutex gWakeMutex;
std::function<void()> gWake;

// The one connection to the session bus, made at the first post. Never destroyed: its reader thread may outlive main.
SessionBusNotices& notices() {
    static SessionBusNotices* const bus = [] {
        const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
        const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        return new SessionBusNotices(address ? address : "", runtime ? runtime : "", [] {
            std::function<void()> wake;
            {
                std::lock_guard<std::mutex> hold(gWakeMutex);
                wake = gWake;
            }
            if (wake) wake();
        });
    }();
    return *bus;
}

} // namespace

// The window's error lines stay on stderr: the journal's when the login item starts the window (a systemd user unit),
// the terminal's when a person does.
std::string startErrorLog(const std::string&) {
    return {};
}

// A notice from the desktop as well as the line on stderr, which the caller has written already: started by the login
// item, the window has no terminal, and the journal is not where a person looks. Session 0: a launch error has no
// session, and a click on it does nothing.
void showLaunchError(const std::string& text) {
    notices().post(0, "nexus", text);
}

// The keyboard is the compositor's to give and to take: a Wayland client can do neither.
void protectOverlayFocus(const PrSurface&, bool, bool) {}

// A Wayland client has no key state to read: the switch is seen at the loss of the keyboard, with the modifiers Prax
// last delivered (main.cpp, overlay.h SwitchOnLoss).
void watchAppSwitcher(const PrSurface&, std::function<void()>) {}

// True for a Wayland surface: the compositor gives an overlay-layer surface or a fullscreen one its whole output, panels
// included. False for any other surface, which nexus on Linux never has.
bool coverScreen(const PrSurface& surface) {
    return surface.kind == PrSurfaceKind_Wayland && surface.handle != nullptr;
}

void notificationsStart(std::function<void()> wake) {
    std::lock_guard<std::mutex> hold(gWakeMutex);
    gWake = std::move(wake);
}

void postNotification(std::uint64_t session, const std::string& title, const std::string& body, bool sound,
                      bool whenActive, bool active) {
    notices().post(session, title, body, noticeLook(sound, whenActive, active));
}

void withdrawNotification(std::uint64_t session) {
    notices().withdraw(session);
}

std::vector<std::uint64_t> takeNotificationClicks() {
    return notices().takeClicks();
}

} // namespace nexus
