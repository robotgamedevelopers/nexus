#include "touch_pan.h"

#include <algorithm>
#include <cmath>

#include "finger_scroll.h"

namespace nexus {

namespace {

// The coast's decay per second, as an exponent: v(t) = v0 e^(kDecay t), UIScrollView's normal rate.
const double kDecay = 1000 * std::log(kFlingDecayPerMs);

// How far a coast at v0 has gone after t seconds.
double coasted(double v0, double t) {
    return v0 * (std::exp(kDecay * t) - 1) / kDecay;
}

bool touch(const PrAppEvent& e) {
    return e.pointer.type == PrAppPointerType_Touch;
}

} // namespace

const char* touchPanPhaseName(TouchPanPhase phase) {
    switch (phase) {
        case TouchPanPhase::Idle: return "Idle";
        case TouchPanPhase::Track: return "Track";
        case TouchPanPhase::Pan: return "Pan";
        case TouchPanPhase::Coast: return "Coast";
    }
    return "?";
}

PrAppEvent TouchPan::scroll(PrAppScrollPhase phase, double delta, double time) const {
    PrAppEvent s{};
    s.kind = PrAppEventKind_Scroll;
    s.time = time;
    s.scroll.position = at_;
    s.scroll.delta = PrVec2{0, float(delta)};
    s.scroll.unit = PrAppScrollUnit_Pixel;
    s.scroll.phase = phase;
    return s;
}

double TouchPan::speedAt(double t) const {
    // The finger's speed over its moves within tuning.velocity_window_seconds of the lift, down the screen positive.
    const std::size_t n = std::min(samples_, times_.size());
    if (n < 2) return 0;
    const std::size_t last = (samples_ - 1) % times_.size();
    std::size_t first = last;
    for (std::size_t i = 1; i < n; ++i) {
        const std::size_t j = (samples_ - 1 - i) % times_.size();
        if (t - times_[j] > tuning.velocity_window_seconds) break;
        first = j;
    }
    const double dt = times_[last] - times_[first];
    if (first == last || dt <= 0 || t - times_[last] > tuning.velocity_window_seconds) return 0;
    return (ys_[last] - ys_[first]) / dt;
}

void TouchPan::event(const PrAppEvent& e, bool pans, std::vector<PrAppEvent>& out) {
    const bool pointerEvent = e.kind == PrAppEventKind_PointerDown || e.kind == PrAppEventKind_PointerMove ||
        e.kind == PrAppEventKind_PointerUp || e.kind == PrAppEventKind_PointerCancel;
    if (!pointerEvent) {
        out.push_back(e);
        return;
    }
    const bool ours = holding() && e.pointer.id == pointer_;
    // A finger that stopped a coast is no press: its events are taken until it lifts.
    if (caught_ && ours) {
        if (e.kind == PrAppEventKind_PointerUp || e.kind == PrAppEventKind_PointerCancel) caught_ = false;
        return;
    }
    if (e.kind == PrAppEventKind_PointerDown && touch(e)) {
        if (phase_ == TouchPanPhase::Coast) {
            at_ = e.pointer.position;
            out.push_back(scroll(PrAppScrollPhase_End, 0, e.time));
            phase_ = TouchPanPhase::Idle;
            caught_ = true;
            pointer_ = e.pointer.id;
            return;
        }
        if (phase_ == TouchPanPhase::Idle && !caught_ && pans) {
            phase_ = TouchPanPhase::Track;
            pointer_ = e.pointer.id;
            y0_ = e.pointer.position.y;
            at_ = e.pointer.position;
        }
        out.push_back(e);
        return;
    }
    if (!ours) {
        out.push_back(e);
        return;
    }
    const double y = e.pointer.position.y;
    switch (phase_) {
        case TouchPanPhase::Track:
            if (e.kind == PrAppEventKind_PointerMove && std::fabs(y - y0_) >= tuning.touch_slop) {
                // Past the slop: the pointer is cancelled, and the drag pans from here, the slop's way included.
                PrAppEvent cancel = e;
                cancel.kind = PrAppEventKind_PointerCancel;
                out.push_back(cancel);
                at_ = e.pointer.position;
                out.push_back(scroll(PrAppScrollPhase_Begin, 0, e.time));
                out.push_back(scroll(PrAppScrollPhase_Change, y0_ - y, e.time));
                phase_ = TouchPanPhase::Pan;
                y_ = y;
                samples_ = 0;
                times_[samples_ % times_.size()] = e.time;
                ys_[samples_ % ys_.size()] = y;
                ++samples_;
                return;
            }
            if (e.kind == PrAppEventKind_PointerUp || e.kind == PrAppEventKind_PointerCancel)
                phase_ = TouchPanPhase::Idle;
            out.push_back(e);
            return;
        case TouchPanPhase::Pan:
            if (e.kind == PrAppEventKind_PointerMove) {
                at_ = e.pointer.position;
                times_[samples_ % times_.size()] = e.time;
                ys_[samples_ % ys_.size()] = y;
                ++samples_;
                if (y != y_) out.push_back(scroll(PrAppScrollPhase_Change, y_ - y, e.time));
                y_ = y;
                return;
            }
            // Lifted or cancelled: the drag ends, and a lift at speed coasts on.
            out.push_back(scroll(PrAppScrollPhase_End, 0, e.time));
            v0_ = e.kind == PrAppEventKind_PointerUp ? -speedAt(e.time) : 0;
            if (std::fabs(v0_) >= tuning.fling_min_speed) {
                phase_ = TouchPanPhase::Coast;
                start_ = e.time;
                gone_ = 0;
            } else {
                phase_ = TouchPanPhase::Idle;
            }
            return;
        case TouchPanPhase::Idle:
        case TouchPanPhase::Coast:
            out.push_back(e);
            return;
    }
}

void TouchPan::frame(double now, std::vector<PrAppEvent>& out) {
    if (phase_ != TouchPanPhase::Coast) return;
    const double t = std::max(0.0, now - start_);
    const double v = std::fabs(v0_) * std::exp(kDecay * t);
    if (v < tuning.fling_min_speed) {
        // At rest: the rest of the way to where it stops, then End.
        const double end = std::log(tuning.fling_min_speed / std::fabs(v0_)) / kDecay;
        const double delta = coasted(v0_, std::max(0.0, end)) - gone_;
        if (delta != 0) out.push_back(scroll(PrAppScrollPhase_Momentum, delta, now));
        out.push_back(scroll(PrAppScrollPhase_End, 0, now));
        phase_ = TouchPanPhase::Idle;
        return;
    }
    const double gone = coasted(v0_, t);
    if (gone != gone_) out.push_back(scroll(PrAppScrollPhase_Momentum, gone - gone_, now));
    gone_ = gone;
}

} // namespace nexus
