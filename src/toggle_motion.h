// The overlay's zoom and fade on the system hotkey's toggle (Glenn, 2026-12-04: "Hey, you used to have a really cool
// sort of zoom in thing you did on toggle", "with the system hotkey. that is suspiciously not here, as well as the
// quick fade in.", "get it back, and lock that in. we don't lose that. disappointed."). AGENTS.md, "Launch and the
// overlay": a fix for something else never removes it.
//
// Before fd33e8d2 (2026-12-02) it was AppKit's default order-in and order-out animation on the macOS panel, which that
// commit turned off for the flash of 2026-11-30: AppKit drew the panel growing in before nexus's own frame, and kept it
// on screen shrinking at falling alpha for about 337 ms after nexus had hidden it. This is the same look, owned by
// nexus: explicit alpha and scale over a fixed time, from nexus's own frame, and ended exactly, so it cannot outlive a
// hide or show a stale frame. Measured on mini-m5's window server, 2026-12-04, on fd33e8d2's parent: a show grew the
// panel from 0.98 of its size to full in about 130 ms; a hide shrank it to 0.98 as its alpha fell, most of the way in
// 120 ms.
//
// Only the person's hotkey animates: a show at launch (the failed-hotkey exception), a restart's, a notification's,
// and every hide nexus does for another reason (Escape, a loss of the keyboard, the app switcher, a launcher, the key
// check, the lock, shutdown) are at once, as since fd33e8d2.
//
// The rules alone: time is an argument, and where the window is (on screen or not) comes in from the window
// (prAppWindowIsVisible). main.cpp carries out the answers: on macOS the window's alpha (prAppWindowSetOpacity) and its
// scale (platform.h scaleOverlay); on Windows and Linux both inside nexus's own frame (toggle_frame.h); and on every
// desktop its order out (prAppWindowSetVisible). Model: models/ToggleMotion.tla;
// tests/model/toggle_motion_walk.cpp writes traces that models/ToggleMotionTrace.tla checks against it.

#pragma once

namespace nexus {

// ui_style in policy/rules/config.json, live: overlay_show_seconds, overlay_hide_seconds, overlay_scale_from.
struct ToggleTiming {
    double showSeconds = 0.12;  // the zoom and fade in; 0: the hotkey's show is at once
    double hideSeconds = 0.12;  // the zoom and fade out; 0: the hotkey's hide is at once
    double scaleFrom = 0.98;    // the window's size, as a fraction, at the start of a show and the end of a hide
};

// What the window looks like: its alpha and its scale about its centre. Fully shown is exactly {1, 1}.
struct ToggleLook {
    double alpha = 1;
    double scale = 1;
    bool operator==(const ToggleLook&) const = default;
};

// The ease, from 0 to 1: fast at first, settling, as AppKit's: 1 - (1 - p)^3, exactly 0 at 0 and 1 at 1.
double toggleEase(double progress);

// The show's look `elapsed` seconds into it: alpha and scale rise together, and from showSeconds on it is exactly
// {1, 1}. The hide's: they fall together, and from hideSeconds on it is exactly {0, scaleFrom}. In both, scale is
// scaleFrom + (1 - scaleFrom) * alpha, so a hide that starts mid-show, or a show mid-hide, continues from the same look.
ToggleLook toggleShowLook(const ToggleTiming& timing, double elapsed);
ToggleLook toggleHideLook(const ToggleTiming& timing, double elapsed);

enum class TogglePhase {
    Still,      // nothing moves: the window is fully shown, or not on screen
    Veiled,     // a show is ordered in at alpha 0 until nexus's own frame is drawn on it (main.cpp preparingReveal)
    In,         // the hotkey's show: zooming and fading in
    Out,        // the hotkey's hide: zooming and fading out; hidden to the rules (main.cpp overlayVisible), passing clicks
};

// What a show does with the window.
enum class ToggleShow {
    Veil,       // order it in at alpha 0 and draw nexus's own frame first (main.cpp carryOut's reveal)
    Reverse,    // it is fading out: it zooms back in from the look it has, still on screen
    Shown,      // it is shown already: nothing
};

class ToggleMotion {
public:
    // A show (main.cpp carryOut Show) at `now`, by the person's hotkey or not; `onScreen`: the window is on screen. A
    // veiled window takes look(): alpha 0, and for the hotkey's show the size its zoom starts from.
    ToggleShow show(bool hotkey, bool onScreen, double now, const ToggleTiming& timing);

    // nexus's own frame is drawn on the veiled window, at `now`: the look to give it. The hotkey's show starts here,
    // its clock running from the press, by at most kLead, so its first frame is already part of the way in; any other
    // show is fully shown at once.
    ToggleLook revealed(double now);

    // A hide (main.cpp carryOut Hide) at `now`. True when the window stays on screen to zoom and fade out: the hotkey's
    // hide of a window on screen that nexus's frame was drawn on, with hideSeconds above 0. Otherwise false: the window
    // is ordered out now, and nothing moves.
    bool hide(bool hotkey, bool onScreen, double now, const ToggleTiming& timing);

    // A frame at `now`, while moving(): the look to give the window; `orderOut` once a hide has ended, at {0, scaleFrom}.
    struct Frame {
        ToggleLook look;
        bool orderOut = false;
    };
    Frame frame(double now);

    TogglePhase phase() const { return phase_; }
    bool moving() const { return phase_ == TogglePhase::In || phase_ == TogglePhase::Out; }
    bool hiding() const { return phase_ == TogglePhase::Out; }
    ToggleLook look() const { return look_; }
    // Veiled: the show is the hotkey's and will zoom and fade in (toggle_frame.h reads it for the frame drawn first).
    bool animates() const { return phase_ == TogglePhase::Veiled && animate_; }

    // The most of the time between the press and nexus's frame that counts as the show's: one frame at 60 Hz.
    static constexpr double kLead = 1.0 / 60.0;

private:
    TogglePhase phase_ = TogglePhase::Still;
    bool animate_ = false;      // Veiled: the show is the hotkey's
    double pressed_ = 0;        // Veiled: when the hotkey was pressed
    double start_ = 0;          // In, Out: when the look's clock started
    ToggleTiming timing_{};     // In, Out: the timing it started with (a change of profile waits for the next toggle)
    ToggleLook look_{0, 1};     // the look last given (not on screen at launch)
};

} // namespace nexus
