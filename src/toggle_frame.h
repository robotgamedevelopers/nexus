// How Windows and Linux carry out the system hotkey's zoom and fade (toggle_motion.h; Glenn, 2026-12-04: "get it back,
// and lock that in. we don't lose that." and "we need to get this working on the other platforms too... =p").
//
// macOS fades and scales the window itself, on the window server (main.cpp applyLook, platform.h scaleOverlay). On
// Windows and Linux nexus draws the look inside its own frame instead: the window part, the outermost box of the
// window's tree, is drawn at the look's alpha and scaled by the look's scale about its centre (View::toggleLook,
// view.cpp), as one layer, over a backdrop that presents alpha, so that what is behind the overlay shows through as
// the frame fades and round it as the frame shrinks. Why the frame and not the window:
//   - Linux: nexus is a Wayland client (AGENTS.md, "Platform targets"), and neither a wlr-layer-shell surface nor an
//     xdg toplevel has an alpha or a scale a client can set (Prax's Wayland backend has no opacity: it is a no-op);
//     there is no X11 backend, so no _NET_WM_WINDOW_OPACITY either.
//   - Windows: a layered window's alpha (SetLayeredWindowAttributes, which prAppWindowSetOpacity sets) fades, but no
//     documented call scales a top-level window as the window server does on macOS; DirectComposition's transforms
//     act on visuals inside a window, and Prax's swap chain visual is its own.
//   - One look, one place: alpha and scale come from the same frame and cannot be a frame apart, and the frame drawn is
//     always nexus's current one, so it cannot be stale.
// The window itself is whole whenever anything of the frame is seen, and transparent (prAppWindowSetOpacity 0, which
// Windows applies; Wayland has none and needs none, see below) while a show is veiled, until nexus's frame is drawn.
//
// The frame drawn first, while a show is veiled, is the look the show starts from: for the hotkey's, alpha 0, nothing
// seen, so the frames after it rise from nothing; for any other show, whole, so that it is whole at once when the window
// shows it (on Wayland the window shows its first frame as it is committed, with no veil). A frame at alpha 0 (that one,
// and a hide's last, as the window goes off the screen) is drawn at scale 1: it shows nothing at any scale, and the
// frame after it places what it places from queries of its layout (view.cpp laidOut), exactly when that is unscaled.
//
// Where the overlay's backdrop presents no alpha (overlay_blur, or a desktop that gives the window none), a fade drawn
// in the frame would fade to the canvas's colour rather than to what is behind: there the hotkey shows and hides at
// once, as every other show and hide, and main.cpp says so once on stderr (carryOut).

#pragma once

#include "toggle_motion.h"

namespace nexus {

// What the window is given for a look of the toggle: its own opacity (prAppWindowSetOpacity) and the look nexus draws
// its frame with (View::toggleLook).
struct ToggleCarry {
    double windowOpacity = 1;
    ToggleLook frame{1, 1};
    bool operator==(const ToggleCarry&) const = default;
};

// For `look`, the look ToggleMotion answered, in `phase` (the motion's phase after the answer), where `animates` is
// ToggleMotion::animates (a veiled show is the hotkey's). Veiled: the window transparent, the frame the look the show
// starts from (above). Otherwise, while any of the look is seen (alpha above 0): the window whole, the frame the look
// itself; at alpha 0 (a hide's last frame, as the window goes off the screen): the window transparent, the frame
// {0, 1}.
ToggleCarry toggleCarry(TogglePhase phase, ToggleLook look, bool animates);

} // namespace nexus
