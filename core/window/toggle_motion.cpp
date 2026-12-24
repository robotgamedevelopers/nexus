// nexus core, layer 8: the hotkey's zoom and fade, carried from v1.0.80 src/toggle_motion.cpp.
#include "window/toggle_motion.h"

#include <algorithm>
#include <cmath>

namespace nexus::core::window {
namespace {

// How far into a show (or a hide) its look has `alpha`: the inverse of the ease.
double show_elapsed_for(const ToggleTiming& t, double alpha) noexcept {
    return t.show_seconds * (1 - std::cbrt(1 - std::clamp(alpha, 0.0, 1.0)));
}
double hide_elapsed_for(const ToggleTiming& t, double alpha) noexcept {
    return t.hide_seconds * (1 - std::cbrt(std::clamp(alpha, 0.0, 1.0)));
}
double scale_at(const ToggleTiming& t, double alpha) noexcept {
    const double from = std::clamp(t.scale_from, 0.0, 1.0);
    return from + (1 - from) * alpha;
}

constexpr ToggleLook kWhole{1, 1};

}  // namespace

double toggle_ease(double progress) noexcept {
    const double q = 1 - std::clamp(progress, 0.0, 1.0);
    return 1 - q * q * q;
}

ToggleLook toggle_show_look(const ToggleTiming& timing, double elapsed) noexcept {
    if (!(timing.show_seconds > 0) || elapsed >= timing.show_seconds) return kWhole;
    const double alpha = toggle_ease(std::max(elapsed, 0.0) / timing.show_seconds);
    return {alpha, scale_at(timing, alpha)};
}

ToggleLook toggle_hide_look(const ToggleTiming& timing, double elapsed) noexcept {
    if (!(timing.hide_seconds > 0) || elapsed >= timing.hide_seconds) return {0, scale_at(timing, 0)};
    const double alpha = 1 - toggle_ease(std::max(elapsed, 0.0) / timing.hide_seconds);
    return {alpha, scale_at(timing, alpha)};
}

ToggleShow ToggleMotion::show(bool hotkey, bool on_screen, double now, const ToggleTiming& timing) noexcept {
    if (phase_ == TogglePhase::out) {
        timing_.show_seconds = timing.show_seconds;
        if (hotkey && timing.show_seconds > 0) {
            phase_ = TogglePhase::in;
            start_ = now - show_elapsed_for(timing_, look_.alpha);
        } else {
            phase_ = TogglePhase::still;
            look_ = kWhole;
        }
        return ToggleShow::reverse;
    }
    if (on_screen) return ToggleShow::shown;
    phase_ = TogglePhase::veiled;
    animate_ = hotkey && timing.show_seconds > 0;
    pressed_ = now;
    timing_ = timing;
    look_ = {0, animate_ ? scale_at(timing, 0) : 1};
    return ToggleShow::veil;
}

ToggleLook ToggleMotion::revealed(double now) noexcept {
    if (phase_ != TogglePhase::veiled) return look_;
    if (animate_) {
        start_ = now - std::min(std::max(now - pressed_, 0.0), kLead);
        look_ = toggle_show_look(timing_, now - start_);
        phase_ = look_ == kWhole ? TogglePhase::still : TogglePhase::in;
    } else {
        look_ = kWhole;
        phase_ = TogglePhase::still;
    }
    animate_ = false;
    return look_;
}

bool ToggleMotion::hide(bool hotkey, bool on_screen, double now, const ToggleTiming& timing) noexcept {
    const bool seen = phase_ == TogglePhase::in || (phase_ == TogglePhase::still && look_ == kWhole);
    if (hotkey && on_screen && seen && timing.hide_seconds > 0) {
        // Mid-show it keeps the scale it zoomed in with, so the look goes on unbroken.
        if (phase_ == TogglePhase::still) timing_ = timing;
        timing_.hide_seconds = timing.hide_seconds;
        start_ = now - hide_elapsed_for(timing_, look_.alpha);
        phase_ = TogglePhase::out;
        return true;
    }
    phase_ = TogglePhase::still;
    animate_ = false;
    look_ = {0, 1};
    return false;
}

ToggleMotion::Frame ToggleMotion::frame(double now) noexcept {
    if (phase_ == TogglePhase::in) {
        look_ = toggle_show_look(timing_, now - start_);
        if (look_ == kWhole) phase_ = TogglePhase::still;
        return {look_, false};
    }
    if (phase_ == TogglePhase::out) {
        look_ = toggle_hide_look(timing_, now - start_);
        // Alpha is 0 only at the end (an ease rounded to 1 just before it ends the hide too).
        if (now - start_ < timing_.hide_seconds && look_.alpha > 0) return {look_, false};
        phase_ = TogglePhase::still;
        const Frame last{look_, true};
        look_ = {0, 1};
        return last;
    }
    return {look_, false};
}

}  // namespace nexus::core::window
