// The scanner's lamps (the Knight Rider strip under an AI's transcript while it works, view.cpp): how lit each lamp is
// at a moment of the sweep, the head's own light and the afterglow it leaves behind. Pure: time is an argument, so a
// frame is a function of when it is drawn and nothing else (no state carried from frame to frame, nothing to flicker).
//
// The head is a Gaussian of `spread` lamp spacings centred at `head(t)` lamps. Every lamp the head lit keeps that light
// and lets it die away exponentially, `decay` seconds to fall to 1/e (ui_style scanner_decay_seconds): a lamp's light
// is the largest of the head's light on it now and, for each moment of the past, the head's light on it then times
// e^(-age/decay). The past is walked in 1/120 s steps; within a step the head moves along a straight segment, and a lamp
// takes the light of the segment's nearest point (so a fast head leaves no gaps between samples), at that point's age.
// The walk stops where the glow falls below what a lamp's 8-bit level can show, or at the sweep's start.

#pragma once

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace nexus {

using MotionCurve = std::vector<std::pair<double, double>>;

// Smoothly interpolate normalized keyframes. Repeated values hold a level.
inline double sampleMotion(const MotionCurve& curve, double time) {
    const auto end = std::lower_bound(curve.begin(), curve.end(), time,
        [](const auto& point, double t) { return point.first < t; });
    if (end == curve.begin()) return end->second;
    if (end == curve.end()) return curve.back().second;
    const auto start = end - 1;
    const double t = (time - start->first) / (end->first - start->first);
    return std::lerp(start->second, end->second, (1 - std::cos(3.141592653589793 * t)) / 2);
}

struct ScannerSweep {
    const MotionCurve* curve = nullptr; // the head's position over one cycle, 0 (first lamp) to 1 (last)
    double seconds = 1.5;               // one cycle
    double spread = 0.55;               // the head's Gaussian width, in lamp spacings
    double decay = 0.7;                 // the afterglow's time to fall to 1/e, in seconds; 0 leaves none
    unsigned lamps = 1;

    // The head's position in lamps, `running` seconds after the sweep started.
    double head(double running) const {
        const double cycle = running / seconds;
        return (lamps - 1) * sampleMotion(*curve, cycle - std::floor(cycle));
    }

    // Each lamp's light, 0 to 1, `running` seconds after the sweep started.
    std::vector<double> lights(double running) const {
        std::vector<double> out(lamps, 0.0);
        if (lamps == 0) return out;
        const auto gauss = [&](double distance) {
            const double d = distance / spread;
            return std::exp(-0.5 * d * d);
        };
        double now = head(running);
        for (unsigned i = 0; i < lamps; ++i) out[i] = gauss(i - now);
        if (decay <= 0 || lamps < 2) return out;
        constexpr double kStep = 1.0 / 120;
        // Below half of one 8-bit level the glow cannot change a lamp's drawn level.
        const double horizon = std::min(std::max(0.0, running), decay * std::log(2.0 * 255));
        double age = 0;
        while (age < horizon) {
            const double older = std::min(horizon, age + kStep);
            const double then = head(running - older);
            for (unsigned i = 0; i < lamps; ++i) {
                // The nearest point to lamp i on the segment the head moved along between `older` and `age`.
                const double lo = std::min(now, then), hi = std::max(now, then);
                const double at = std::clamp(double(i), lo, hi);
                const double along = hi > lo ? (now < then ? at - lo : hi - at) / (hi - lo) : 0;
                const double when = age + along * (older - age);
                out[i] = std::max(out[i], gauss(i - at) * std::exp(-when / decay));
            }
            now = then;
            age = older;
        }
        return out;
    }
};

} // namespace nexus
