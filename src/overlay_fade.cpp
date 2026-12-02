#include "overlay_fade.h"

namespace nexus {

namespace {

// A step within this of an end lands on it: times in seconds are sums of doubles, and 10.2 - 10 is not 0.2.
constexpr double kEnd = 1e-9;

// One coordinate of the cubic Bezier from (0, 0) to (1, 1) with control points at `a` and `b`, at parameter `s`.
double bezier(double a, double b, double s) {
    const double r = 1 - s;
    return 3 * r * r * s * a + 3 * r * s * s * b + s * s * s;
}

} // namespace

float easeInEaseOut(double t) {
    if (!(t > 0)) return 0;     // also NaN
    if (t >= 1) return 1;
    // x(s) rises monotonically on 0..1 for these control points, so halving finds the s whose x is t.
    double lo = 0;
    double hi = 1;
    for (int i = 0; i < 40; ++i) {
        const double mid = (lo + hi) / 2;
        if (bezier(0.42, 0.58, mid) < t)
            lo = mid;
        else
            hi = mid;
    }
    return float(bezier(0.0, 1.0, (lo + hi) / 2));
}

void OverlayFade::fadeIn(double now) {
    if (phase_ == FadePhase::In || phase_ == FadePhase::Shown) return;
    step(now);
    if (phase_ == FadePhase::Hidden) progress_ = 0;
    phase_ = FadePhase::In;
}

void OverlayFade::fadeOut(double now) {
    if (phase_ == FadePhase::Out || phase_ == FadePhase::Hidden) return;
    step(now);
    if (phase_ == FadePhase::Shown) progress_ = 1;
    phase_ = FadePhase::Out;
}

float OverlayFade::step(double now) {
    if (now < at_) now = at_;
    const double moved = seconds_ > 0 ? (now - at_) / seconds_ : 1;
    at_ = now;
    if (phase_ == FadePhase::In) {
        progress_ += moved;
        if (progress_ >= 1 - kEnd) {
            progress_ = 1;
            phase_ = FadePhase::Shown;
        }
    } else if (phase_ == FadePhase::Out) {
        progress_ -= moved;
        if (progress_ <= kEnd) {
            progress_ = 0;
            phase_ = FadePhase::Hidden;
        }
    }
    return easeInEaseOut(progress_);
}

} // namespace nexus
