// The overlay's fade on Windows: the rule alone, apart from the window that carries it out. On macOS AppKit fades the
// overlay's panel as it orders it in and out; Win32 shows and hides a window at once, so main.cpp fades the window's
// opacity itself (prAppWindowSetOpacity, a layered window's alpha) by what this answers at each frame. Time is an
// argument, in seconds on any monotonic clock: no OS, no window, no real time.
//
// The fade runs along one progress, 0 (hidden) to 1 (shown), at the same speed both ways, and the opacity is the
// progress through Core Animation's ease-in-ease-out curve (the cubic Bezier 0.42, 0, 0.58, 1: AppKit's default
// timing). A fade out that is turned round (the hotkey pressed again while the overlay fades out) fades in from where it
// is, rather than jumping, and the same the other way.
//
// Model: models/OverlayFade.tla.

#pragma once

namespace nexus {

// How long a whole fade in or out takes, in seconds: AppKit's ordering fade, read by eye on the owner's Mac, not
// measured (AppKit does not publish it).
constexpr double kOverlayFadeSeconds = 0.2;

enum class FadePhase {
    Hidden,     // the window is hidden (or about to be): opacity 0
    In,         // fading in
    Shown,      // shown: opacity 1
    Out,        // fading out; the window is hidden when it ends
};

class OverlayFade {
public:
    explicit OverlayFade(double seconds = kOverlayFadeSeconds) : seconds_(seconds > 0 ? seconds : 0) {}

    // Starts fading in at `now`: from 0 when hidden, from where a fade out has got to when fading out. Nothing when
    // fading in or shown already.
    void fadeIn(double now);

    // Starts fading out at `now`: from 1 when shown, from where a fade in has got to when fading in. Nothing when
    // fading out or hidden already.
    void fadeOut(double now);

    // Moves the fade on to `now` (a time before the last is taken as the last) and returns the opacity to show, 0 to 1.
    // A fade that reaches its end goes to Shown or Hidden: the caller hides the window when this leaves Hidden.
    float step(double now);

    // Hidden at once: the window was hidden without a fade (a hide before its first frame showed).
    void hide() { phase_ = FadePhase::Hidden; progress_ = 0; }

    FadePhase phase() const { return phase_; }
    bool fading() const { return phase_ == FadePhase::In || phase_ == FadePhase::Out; }
    double progress() const { return progress_; }

private:
    double seconds_;
    FadePhase phase_ = FadePhase::Hidden;
    double progress_ = 0;   // 0 hidden .. 1 shown, at `at_`
    double at_ = 0;         // the time `progress_` was taken
};

// Core Animation's ease-in-ease-out (cubic Bezier 0.42, 0, 0.58, 1) at `t`, clamped to 0..1.
float easeInEaseOut(double t);

} // namespace nexus
