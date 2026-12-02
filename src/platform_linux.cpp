// The Linux part of platform.h. nexus on Linux is a Wayland client (AGENTS.md, "Platform targets"), and a Wayland
// client neither places nor sizes its own surface: the compositor does. So there is nothing here that reaches under
// Prax, as platform_mac.mm and platform_win.cpp do. Where the compositor has wlr-layer-shell (sway, Hyprland, KDE,
// river, labwc), Prax makes the overlay a surface of the overlay layer, which covers the whole output, bars and panels
// included, above every window; elsewhere (GNOME) it covers its screen by the fullscreen state, which main.cpp asks
// Prax for (prAppWindowSetState).

#include "platform.h"

namespace nexus {

// The window's error lines stay on stderr: the journal's when the login item starts the window (a systemd user unit),
// the terminal's when a person does.
std::string startErrorLog(const std::string&) {
    return {};
}

// Nothing more than the line on stderr, which the caller has written already.
void showLaunchError(const std::string&) {}

// The keyboard is the compositor's to give and to take: a Wayland client can do neither.
void protectOverlayFocus(const PrSurface&, bool, bool) {}

// True for a Wayland surface: the compositor gives an overlay-layer surface or a fullscreen one its whole output, panels
// included. False for any other surface, which nexus on Linux never has.
bool coverScreen(const PrSurface& surface) {
    return surface.kind == PrSurfaceKind_Wayland && surface.handle != nullptr;
}

} // namespace nexus
