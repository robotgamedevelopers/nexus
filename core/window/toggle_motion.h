// The overlay's zoom and fade on the hotkey: v1.0.80's (src/toggle_motion.h, src/toggle_motion.cpp). The look is owned
// by nexus: alpha and scale over a fixed time, from nexus's own frame, ended exactly, so it cannot outlive a hide or
// show a stale frame. Only the hotkey animates; every other show and hide is at once.
//
// Time is an argument. window/overlay.h carries out the answers. Model: core/models/CoreToggleMotion.tla.
#pragma once

#include <cstdint>

namespace nexus::core::window {

struct ToggleTiming {
    double show_seconds = 0.12;  // 0: the hotkey's show is at once
    double hide_seconds = 0.12;  // 0: the hotkey's hide is at once
    double scale_from = 0.98;    // the size, as a fraction, at the start of a show and the end of a hide
};

// The window's alpha, and its scale about its centre. Fully shown is exactly {1, 1}.
struct ToggleLook {
    double alpha = 1, scale = 1;
    bool operator==(const ToggleLook& o) const noexcept { return alpha == o.alpha && scale == o.scale; }
};

// 1 - (1 - p)^3: exactly 0 at 0 and 1 at 1.
double toggle_ease(double progress) noexcept;
// In both, scale is scale_from + (1 - scale_from) * alpha, so a motion turned back goes on from the look it has.
ToggleLook toggle_show_look(const ToggleTiming& timing, double elapsed) noexcept;
ToggleLook toggle_hide_look(const ToggleTiming& timing, double elapsed) noexcept;

enum class TogglePhase : std::uint8_t {
    still = 0,  // nothing moves: fully shown, or not on the screen
    veiled,     // ordered in at alpha 0 until nexus's own frame is on it
    in,         // the hotkey's show
    out,        // the hotkey's hide: hidden to the rules, passing clicks
};

enum class ToggleShow : std::uint8_t {
    veil = 0,  // order it in at alpha 0 and wait for nexus's frame
    reverse,   // it is fading out: it comes back from the look it has
    shown,     // it is shown already
};

class ToggleMotion {
public:
    // `on_screen`: the window is on the screen. A veiled window takes look().
    ToggleShow show(bool hotkey, bool on_screen, double now, const ToggleTiming& timing) noexcept;
    // nexus's own frame is on the veiled window: the look to give it. The hotkey's show runs from the press, by at most
    // kLead, so its first frame is already part of the way in.
    ToggleLook revealed(double now) noexcept;
    // True when the window stays on the screen to fade out; false when it is ordered out now.
    bool hide(bool hotkey, bool on_screen, double now, const ToggleTiming& timing) noexcept;

    struct Frame { ToggleLook look; bool order_out = false; };
    Frame frame(double now) noexcept;

    TogglePhase phase() const noexcept { return phase_; }
    bool moving() const noexcept { return phase_ == TogglePhase::in || phase_ == TogglePhase::out; }
    bool hiding() const noexcept { return phase_ == TogglePhase::out; }
    ToggleLook look() const noexcept { return look_; }

    static constexpr double kLead = 1.0 / 60.0;

private:
    TogglePhase phase_ = TogglePhase::still;
    bool animate_ = false;   // veiled: the show is the hotkey's
    double pressed_ = 0;     // veiled: when the hotkey was pressed
    double start_ = 0;       // in, out: when the look's clock started
    ToggleTiming timing_{};  // in, out: the timing it started with
    ToggleLook look_{0, 1};
};

}  // namespace nexus::core::window
