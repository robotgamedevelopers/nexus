#include "scroll_glide.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::window {

double coastRate(const ScrollTuning& tuning) {
    return -std::log(tuning.coast_decay_per_ms) * 1000;
}

double coastPosition(double y0, double target, double t, const ScrollTuning& tuning) {
    return target + (y0 - target) * std::exp(-coastRate(tuning) * std::max(t, 0.0));
}

double coastSpeed(double y0, double target, double t, const ScrollTuning& tuning) {
    return coastRate(tuning) * (target - coastPosition(y0, target, t, tuning));
}

double holdGoal(double base, double speed, double t, const ScrollTuning& tuning) {
    return base + speed * std::max(t - tuning.hold_tap_seconds, 0.0);
}

namespace {

// The page follows a target that starts at `base` and runs at `speed` from t = 0: y' = k (base + speed t - y).
double running(double y0, double base, double speed, double t, const ScrollTuning& tuning) {
    const double k = coastRate(tuning);
    return base + speed * t - speed / k + (y0 - base + speed / k) * std::exp(-k * t);
}

} // namespace

// Through the tap window the page coasts to the line; then it follows the target as it runs.
double holdPosition(double y0, double base, double speed, double t, const ScrollTuning& tuning) {
    t = std::max(t, 0.0);
    if (t <= tuning.hold_tap_seconds)
        return coastPosition(y0, base, t, tuning);
    return running(coastPosition(y0, base, tuning.hold_tap_seconds, tuning), base, speed, t - tuning.hold_tap_seconds, tuning);
}

double holdSpeed(double y0, double base, double speed, double t, const ScrollTuning& tuning) {
    return coastRate(tuning) * (holdGoal(base, speed, t, tuning) - holdPosition(y0, base, speed, t, tuning));
}

double springOffset(double e0, double v0, double t, const ScrollTuning& tuning) {
    t = std::max(t, 0.0);
    return (e0 + (v0 + tuning.spring_omega * e0) * t) * std::exp(-tuning.spring_omega * t);
}

double springSpeed(double e0, double v0, double t, const ScrollTuning& tuning) {
    t = std::max(t, 0.0);
    const double w = tuning.spring_omega;
    return (v0 - w * (v0 + w * e0) * t) * std::exp(-w * t);
}

double rubberBand(double x, double d, const ScrollTuning& tuning) {
    if (d <= 0 || x == 0)
        return 0;
    const double a = std::fabs(x);
    const double banded = (1 - 1 / (a * tuning.rubber_band_coefficient / d + 1)) * d;
    return x < 0 ? -banded : banded;
}

namespace {

double elapsed(const Glide& g, double now) {
    return g.pending ? 0 : now - g.start;
}

int sign(double x) {
    return x > 0 ? 1 : x < 0 ? -1 : 0;
}

} // namespace

double glidePosition(const Glide& g, double now, const ScrollTuning& tuning) {
    const double t = elapsed(g, now);
    switch (g.kind) {
        case GlideKind::Coast: return coastPosition(g.y0, g.target, t, tuning);
        case GlideKind::Hold: return holdPosition(g.y0, g.target, g.speed, t, tuning);
        case GlideKind::Spring: return g.target + springOffset(g.y0 - g.target, g.speed, t, tuning);
        case GlideKind::Idle: break;
    }
    return g.y0;
}

double glideSpeed(const Glide& g, double now, const ScrollTuning& tuning) {
    const double t = elapsed(g, now);
    switch (g.kind) {
        case GlideKind::Coast: return coastSpeed(g.y0, g.target, t, tuning);
        case GlideKind::Hold: return holdSpeed(g.y0, g.target, g.speed, t, tuning);
        case GlideKind::Spring: return springSpeed(g.y0 - g.target, g.speed, t, tuning);
        case GlideKind::Idle: break;
    }
    return 0;
}

bool GlideScroller::stale(GlidePage& page) const {
    return (busy() || pan_ != Pan::None) && std::fabs(page.top() - applied_) > 1;
}

void GlideScroller::drop() {
    glide_ = Glide{};
    held_ = false;
    over_ = 0;
    pan_ = Pan::None;
}

void GlideScroller::show(GlidePage& page, double y) {
    const double end = std::clamp(y, 0.0, std::max(page.max(), 0.0));
    page.setTop(end);
    applied_ = page.top();
    over_ = rubberBand(y - end, page.height(), tuning);
}

void GlideScroller::coastTo(double now, double y, double target, int dir) {
    const bool pending = glide_.kind == GlideKind::Idle || glide_.pending;
    glide_ = Glide{GlideKind::Coast, y, target, 0, pending ? 0 : now, pending, dir};
}

bool GlideScroller::through(GlidePage& page, double now, int dir, const std::function<void()>& apply,
        double* landed) {
    const bool moving = glide_.kind != GlideKind::Idle;
    const double max = std::max(page.max(), 0.0);
    const double y = moving ? glidePosition(glide_, now, tuning) : page.top();
    const double shown = std::clamp(y, 0.0, max);
    // Onward from where the motion goes if the event goes the same way, so that keys and notches add up; from where
    // the page shows if it turns back.
    double aim = shown;
    if (moving && dir != 0 && glide_.dir == dir) {
        double goal = glide_.target;
        if (glide_.kind == GlideKind::Hold)
            goal = holdGoal(goal, glide_.speed, elapsed(glide_, now), tuning);
        if (glide_.kind != GlideKind::Spring)
            aim = std::clamp(goal, 0.0, max);
    }
    page.setTop(aim);
    const double before = page.top();
    apply();
    // Prax's view starts a smooth scroll of its own for a key or a notch: where it heads is where the event went, and
    // setting the top back stops it there, so the glide alone moves the page.
    const double after = page.heading();
    page.setTop(shown);
    applied_ = page.top();
    if (after != before) {
        coastTo(now, y, after, sign(after - y) != 0 ? sign(after - y) : dir);
        *landed = after;
        return true;
    }
    // At the end it goes toward, and not past it already: a bump past it, which springs back.
    if (dir != 0 && y == shown && std::fabs(before - (dir > 0 ? max : 0.0)) < 0.5)
        coastTo(now, y, (dir > 0 ? max : 0.0) + dir * tuning.bump_pixels, dir);
    return false;
}

void GlideScroller::release(double now) {
    if (!held_)
        return;
    held_ = false;
    if (glide_.kind != GlideKind::Hold)
        return;
    const double t = elapsed(glide_, now);
    const double y = glidePosition(glide_, now, tuning);
    double goal = holdGoal(glide_.target, glide_.speed, t, tuning);
    // A tap: exactly the line, unless the page already shows past it.
    if (t < tuning.hold_tap_seconds && glide_.dir * (glide_.target - y) >= 0)
        goal = glide_.target;
    glide_.kind = GlideKind::Coast;
    glide_.y0 = y;
    glide_.target = goal;
    glide_.speed = 0;
    if (!glide_.pending)
        glide_.start = now;
}

bool GlideScroller::keyDown(GlidePage& page, double now, int arrow, int dir, bool repeat,
        const std::function<void()>& apply) {
    if (arrow != 0 && repeat)
        return false;
    if (stale(page))
        drop();
    endPan();
    release(now);
    double landed = 0;
    if (through(page, now, dir, apply, &landed) && arrow != 0) {
        glide_.kind = GlideKind::Hold;
        glide_.target = landed;
        glide_.speed = arrow * tuning.hold_pixels_per_second;
        glide_.dir = arrow;
        held_ = true;
        heldDir_ = arrow;
    }
    return true;
}

void GlideScroller::keyUp(GlidePage& page, double now, int arrow) {
    if (stale(page))
        drop();
    if (held_ && arrow != 0 && arrow == heldDir_)
        release(now);
}

void GlideScroller::wheel(GlidePage& page, double now, int dir, const std::function<void()>& apply) {
    if (stale(page))
        drop();
    endPan();
    release(now);
    double landed = 0;
    through(page, now, dir, apply, &landed);
}

void GlideScroller::interrupt(GlidePage& page, double now) {
    if (stale(page)) {
        drop();
        return;
    }
    if (glide_.kind != GlideKind::Idle)
        show(page, std::clamp(glidePosition(glide_, now, tuning), 0.0, std::max(page.max(), 0.0)));
    glide_ = Glide{};
    held_ = false;
    over_ = 0;
    pan_ = Pan::None;
}

void GlideScroller::hide(GlidePage& page, double now) {
    if (stale(page)) {
        drop();
        return;
    }
    if (glide_.kind != GlideKind::Idle) {
        double goal = glide_.target;
        if (glide_.kind == GlideKind::Hold)
            goal = holdGoal(goal, glide_.speed, elapsed(glide_, now), tuning);
        show(page, std::clamp(goal, 0.0, std::max(page.max(), 0.0)));
    }
    glide_ = Glide{};
    held_ = false;
    over_ = 0;
    pan_ = Pan::None;
}

void GlideScroller::endPan() {
    if (pan_ == Pan::Drag)
        over_ = 0;
    pan_ = Pan::None;
}

void GlideScroller::pan(GlidePage& page, double now, PanPhase phase, double dy) {
    if (stale(page)) {
        drop();
        if (phase != PanPhase::Begin)
            return;
    }
    const double max = std::max(page.max(), 0.0);
    switch (phase) {
        case PanPhase::Begin:
            // Caught where it shows: a motion's place (past an end for a spring), a drag's own, or the page's.
            if (glide_.kind != GlideKind::Idle)
                raw_ = glidePosition(glide_, now, tuning);
            else if (pan_ != Pan::Drag)
                raw_ = page.top();
            glide_ = Glide{};
            held_ = false;
            pan_ = Pan::Drag;
            panAt_ = now;
            show(page, raw_);
            return;
        case PanPhase::Drag:
            if (pan_ != Pan::Drag)
                return;
            raw_ += dy;
            panAt_ = now;
            show(page, raw_);
            return;
        case PanPhase::End:
            if (pan_ == Pan::Coast) {
                pan_ = Pan::None;
            } else if (pan_ == Pan::Drag) {
                if (raw_ < 0 || raw_ > max) {
                    // Let go past an end: the spring takes it back, and the coast after is let go.
                    glide_ = Glide{GlideKind::Spring, raw_, raw_ > max ? max : 0.0, 0, 0, true, 0};
                    pan_ = Pan::None;
                } else {
                    pan_ = Pan::Coast;
                }
            }
            return;
        case PanPhase::Coast: {
            if (pan_ != Pan::Coast)
                return;
            const double to = raw_ + dy;
            if (to >= 0 && to <= max) {
                raw_ = to;
                panAt_ = now;
                show(page, raw_);
                return;
            }
            // The coast reaches an end: the spring carries it out at the coast's speed and back.
            const double end = to > max ? max : 0.0;
            const double speed = dy / std::max(now - panAt_, 1.0 / 120);
            glide_ = Glide{GlideKind::Spring, end, end, speed, 0, true, 0};
            pan_ = Pan::None;
            show(page, end);
            return;
        }
    }
}

bool GlideScroller::frame(GlidePage& page, double now) {
    if (!busy() && pan_ == Pan::None)
        return false;
    if (stale(page)) {
        drop();
        return false;
    }
    if (glide_.kind == GlideKind::Idle)
        return false;           // a hold parked at an end
    if (glide_.pending) {
        glide_.pending = false;
        glide_.start = now;
    }
    const double max = std::max(page.max(), 0.0);
    const double t = now - glide_.start;
    double y = glidePosition(glide_, now, tuning);
    const double v = glideSpeed(glide_, now, tuning);
    if (glide_.kind == GlideKind::Spring) {
        if ((std::fabs(y - glide_.target) < tuning.settle_pixels && std::fabs(v) < tuning.settle_speed) || t >= tuning.spring_max_seconds) {
            y = glide_.target;
            glide_ = Glide{};
        }
    } else if ((y > max && v > 0) || (y < 0 && v < 0)) {
        // Carried past an end: the spring takes it back.
        glide_ = Glide{GlideKind::Spring, y, y > max ? max : 0.0, v, now, false, 0};
    } else if (glide_.kind == GlideKind::Coast &&
            ((std::fabs(glide_.target - y) < tuning.settle_pixels && std::fabs(v) < tuning.settle_speed) || t >= tuning.coast_max_seconds)) {
        y = std::clamp(glide_.target, 0.0, max);
        glide_ = Glide{};
    }
    show(page, y);
    return true;
}

}  // namespace nexus::app::window
