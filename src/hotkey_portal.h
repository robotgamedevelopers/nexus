// The overlay's hotkey through the desktop's GlobalShortcuts portal (org.freedesktop.portal.GlobalShortcuts), where the
// desktop's xdg-desktop-portal has it: KDE Plasma, Hyprland, GNOME 48 and later. The window asks the portal for one
// shortcut, `toggle`, with Alt-backtick as its preferred trigger; the desktop binds it (KDE asks the person once, in a
// dialog of its own; Hyprland binds what its config names), and each activation is a press of the hotkey, as a request
// on the toggle socket is (overlay_toggle.h). The socket stays: it is the way in where the portal is missing (sway,
// river, labwc, GNOME 46), and what the desktop shortcut that `nexus server setup` binds or prints runs.
//
// GNOME and KDE Plasma are left to setup's own binding (a custom shortcut on Alt-backtick running `nexus --toggle`,
// docs/setup.md; on KDE setup also takes the key from KWin's walk through the windows of an application), which works
// there and asks nothing; the portal would bind the same key a second time, after a dialog.
//
// The portal's D-Bus is sd-bus, loaded at run time (dbus_linux.h). Everything happens on a thread of the object's own,
// which owns the bus; a desktop without the portal or without D-Bus costs one line on stderr and nothing else.

#pragma once

#include <functional>
#include <memory>
#include <string>

namespace nexus {

// The object path of a portal request made by the connection `uniqueName` (":1.42") with `token`, which the portal's
// Response signal comes on: /org/freedesktop/portal/desktop/request/1_42/<token> (the portal's Request documentation).
std::string portalRequestPath(const std::string& uniqueName, const std::string& token);

// Whether the window asks the portal for its hotkey on the desktop that XDG_CURRENT_DESKTOP names (a colon-separated
// list, or null): everywhere but GNOME and KDE, whose hotkey setup binds.
bool portalHotkeyWanted(const char* currentDesktop);

class PortalHotkey {
public:
    // Starts asking the portal, on the object's thread; `wake` is called from that thread on each activation. Lines
    // on stderr say whether the portal bound the shortcut, or why not.
    static std::unique_ptr<PortalHotkey> start(std::function<void()> wake);
    virtual ~PortalHotkey() = default;
    // The activations since the last take.
    virtual unsigned take() = 0;
};

} // namespace nexus
