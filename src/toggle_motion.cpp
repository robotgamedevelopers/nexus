#include "toggle_motion.h"

#include <algorithm>
#include <cmath>

namespace nexus {

namespace {

// How far into a show (or a hide) its look has `alpha`: the inverse of the ease, so that a hide that starts mid-show
// (or a show mid-hide) goes on from the look the window has.
double showElapsedFor(const ToggleTiming& t, double alpha) {
    return t.showSeconds * (1 - std::cbrt(1 - std::clamp(alpha, 0.0, 1.0)));
}

double hideElapsedFor(const ToggleTiming& t, double alpha) {
    return t.hideSeconds * (1 - std::cbrt(std::clamp(alpha, 0.0, 1.0)));
}

double scaleAt(const ToggleTiming& t, double alpha) {
    const double from = std::clamp(t.scaleFrom, 0.0, 1.0);
    return from + (1 - from) * alpha;
}

} // namespace

double toggleEase(double progress) {
    const double q = 1 - std::clamp(progress, 0.0, 1.0);
    return 1 - q * q * q;
}

ToggleLook toggleShowLook(const ToggleTiming& timing, double elapsed) {
    if (!(timing.showSeconds > 0) || elapsed >= timing.showSeconds) return {1, 1};
    const double alpha = toggleEase(std::max(elapsed, 0.0) / timing.showSeconds);
    return {alpha, scaleAt(timing, alpha)};
}

ToggleLook toggleHideLook(const ToggleTiming& timing, double elapsed) {
    if (!(timing.hideSeconds > 0) || elapsed >= timing.hideSeconds) return {0, scaleAt(timing, 0)};
    const double alpha = 1 - toggleEase(std::max(elapsed, 0.0) / timing.hideSeconds);
    return {alpha, scaleAt(timing, alpha)};
}

ToggleShow ToggleMotion::show(bool hotkey, bool onScreen, double now, const ToggleTiming& timing) {
    if (phase_ == TogglePhase::Out) {
        // Still on screen, fading out: the hotkey zooms it back in from where it is; any other show is whole at once.
        timing_.showSeconds = timing.showSeconds;
        if (hotkey && timing.showSeconds > 0) {
            phase_ = TogglePhase::In;
            start_ = now - showElapsedFor(timing_, look_.alpha);
        } else {
            phase_ = TogglePhase::Still;
            look_ = {1, 1};
        }
        return ToggleShow::Reverse;
    }
    if (onScreen) return ToggleShow::Shown;
    phase_ = TogglePhase::Veiled;
    animate_ = hotkey && timing.showSeconds > 0;
    pressed_ = now;
    timing_ = timing;
    // Unseen until nexus's frame is on it; the hotkey's at the size its zoom starts from.
    look_ = {0, animate_ ? scaleAt(timing, 0) : 1};
    return ToggleShow::Veil;
}

ToggleLook ToggleMotion::revealed(double now) {
    if (phase_ != TogglePhase::Veiled) return look_;
    if (animate_) {
        start_ = now - std::min(std::max(now - pressed_, 0.0), kLead);
        look_ = toggleShowLook(timing_, now - start_);
        phase_ = look_ == ToggleLook{1, 1} ? TogglePhase::Still : TogglePhase::In;
    } else {
        look_ = {1, 1};
        phase_ = TogglePhase::Still;
    }
    animate_ = false;
    return look_;
}

bool ToggleMotion::hide(bool hotkey, bool onScreen, double now, const ToggleTiming& timing) {
    const bool seen = phase_ == TogglePhase::In || (phase_ == TogglePhase::Still && look_ == ToggleLook{1, 1});
    if (hotkey && onScreen && seen && timing.hideSeconds > 0) {
        // Mid-show it keeps the scale it zoomed in with, so the look goes on unbroken.
        if (phase_ == TogglePhase::Still) timing_ = timing;
        timing_.hideSeconds = timing.hideSeconds;
        start_ = now - hideElapsedFor(timing_, look_.alpha);
        phase_ = TogglePhase::Out;
        return true;
    }
    phase_ = TogglePhase::Still;
    animate_ = false;
    look_ = {0, 1};
    return false;
}

ToggleMotion::Frame ToggleMotion::frame(double now) {
    if (phase_ == TogglePhase::In) {
        look_ = toggleShowLook(timing_, now - start_);
        if (look_ == ToggleLook{1, 1}) phase_ = TogglePhase::Still;
        return {look_, false};
    }
    if (phase_ == TogglePhase::Out) {
        look_ = toggleHideLook(timing_, now - start_);
        // Seen until the end: alpha is 0 only there (an ease rounded to 1 just before it ends the hide too).
        if (now - start_ < timing_.hideSeconds && look_.alpha > 0) return {look_, false};
        // The hide's end: the window goes off screen in this frame, at alpha 0, and nothing of it stays.
        phase_ = TogglePhase::Still;
        const Frame last{look_, true};
        look_ = {0, 1};
        return last;
    }
    return {look_, false};
}

} // namespace nexus
