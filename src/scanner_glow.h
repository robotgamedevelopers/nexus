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
//
// A pip comes and goes whole (Glenn, 2026-11-30: "Please just add/remove pips as a whole, don't do anything else."):
// a lamp's light depends on its own place and the head's path, never on how many lamps there are, so a lamp added or
// removed leaves every other lamp, the head's place and its timing exactly as they were at that moment. The sweep
// expands as the pips do (Glenn, 2026-11-30: "It must expand as the blips expand!!! smoothly ideally."): the head
// crosses `extent` lamps, read every frame, and when the count changes the extent eases from where it stands to the
// new count over kScannerExtentSeconds (ScannerExtent), so the far end the head turns at glides out to a new last lamp
// (or in from a removed one) in the cycle under way, with no jump in the head's place or phase. Once the extent has
// caught up, the head turns only at the last lamp there is (models/ScannerExtent.tla, TurnsAtLastLamp; its reversed
// witness is the old range fixed for a whole cycle, which turned one lamp short).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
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

// How long an agent must last before its pip shows. Glenn, 2026-11-30: "every few second she creates extra pips briefly
// and deletes them again within 0.25 secs." An AI that pokes its idle sub-agents now and then has them running for a
// moment each time; 0.5 s is twice those blips, so they never show, and under a third of a 1.5 s sweep, so an agent
// that really starts shows within a third of a pass.
inline constexpr double kScannerPipSeconds = 0.5;

// The count of pips shown, from the count of agents seen each frame: the least seen over the last kScannerPipSeconds.
// So a pip appears only once its agent has lasted that long, an agent that comes and goes sooner never shows, and a
// pip goes as soon as its agent does (whole; the head's range then glides in, ScannerExtent). Pure in time: `shown`
// enters what is seen at `now` and answers from what was entered.
struct ScannerPips {
    std::vector<std::pair<double, unsigned>> seen;   // (time first seen, count), oldest first
    double seconds = kScannerPipSeconds;

    unsigned shown(double now, unsigned count) {
        if (seen.empty() || seen.back().second != count) seen.push_back({now, count});
        // An entry still counts while the one after it began less than `seconds` ago (a hair of slack for frame times
        // that are sums of sixtieths).
        std::size_t first = 0;
        while (first + 1 < seen.size() && seen[first + 1].first <= now - seconds + 1e-9) ++first;
        seen.erase(seen.begin(), seen.begin() + std::ptrdiff_t(first));
        unsigned least = seen.front().second;
        for (const auto& [at, n] : seen) least = std::min(least, n);
        return least;
    }

    // Start again with `count` shown at once (the AI starts working).
    void reset(double now, unsigned count) { seen.assign(1, {now, count}); }
};

// How long the end of the head's range takes to glide to a new count of lamps.
inline constexpr double kScannerExtentSeconds = 0.25;

// The lamps the head crosses, as a function of the sweep's time: the count of lamps, eased. Each change of the count is
// kept with the time it was seen and where the extent stood then (`from`); from that moment the extent eases to the
// new count along half a cosine over `seconds`, so it never jumps and moves at most pi/2 * |to - from| / seconds lamps a
// second. The first entry is where it started, settled. Pure: `at` reads only what was entered, so the afterglow can
// ask where the head was a moment ago and get what was drawn then.
struct ScannerExtent {
    struct Change {
        double at;      // the sweep's time the count changed
        double from;    // the extent then
        unsigned to;    // the count it eases to
    };
    std::vector<Change> changes;   // oldest first
    double seconds = kScannerExtentSeconds;

    // The extent `running` seconds after the sweep started.
    double at(double running) const {
        if (changes.empty()) return 1;
        auto c = changes.rbegin();
        while (c + 1 != changes.rend() && c->at > running) ++c;
        const double u = seconds > 0 ? std::clamp((running - c->at) / seconds, 0.0, 1.0) : 1.0;
        if (u >= 1) return c->to;
        return std::lerp(c->from, double(c->to), (1 - std::cos(3.141592653589793 * u)) / 2);
    }

    // The count of lamps, `lamps`, seen at `running`: a change eases from where the extent stands. What is older than
    // `keep` seconds before `running`, and so out of the afterglow's reach, is dropped.
    void set(double running, unsigned lamps, double keep) {
        if (changes.empty()) {
            changes.push_back({running, double(lamps), lamps});
            return;
        }
        if (changes.back().to != lamps) changes.push_back({running, at(running), lamps});
        // The last change at or before the oldest time still asked for answers every question from then on.
        std::size_t first = 0;
        while (first + 1 < changes.size() && changes[first + 1].at <= running - keep) ++first;
        changes.erase(changes.begin(), changes.begin() + std::ptrdiff_t(first));
    }

    // Start again at `lamps`, settled (the sweep starts, or reduced motion holds it).
    void reset(unsigned lamps) { changes.assign(1, {0, double(lamps), lamps}); }
};

struct ScannerSweep {
    const MotionCurve* curve = nullptr; // the head's position over one cycle, 0 (first lamp) to 1 (last)
    double seconds = 1.5;               // one cycle
    double spread = 0.55;               // the head's Gaussian width, in lamp spacings
    double decay = 0.7;                 // the afterglow's time to fall to 1/e, in seconds; 0 leaves none
    unsigned lamps = 1;                 // the lamps drawn
    const ScannerExtent* extent = nullptr; // the lamps the head crosses, over time; none: `lamps` throughout

    // The lamps the head crosses `running` seconds after the sweep started: the extent, at least one.
    double reach(double running) const { return std::max(1.0, extent ? extent->at(running) : double(lamps)); }

    // The head's position in lamps, `running` seconds after the sweep started.
    double head(double running) const {
        const double cycle = running / seconds;
        return (reach(running) - 1) * sampleMotion(*curve, cycle - std::floor(cycle));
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
        if (decay <= 0) return out;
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

// One lamp alone: the pulse in place a one-pip scanner shows (the head never leaves its lamp, so its light rises and
// falls with the sweep's curve, from `floor` to 1), `running` seconds after the sweep started. Pure: time is an
// argument. The scanner's single lamp and the prompt's caret both take their light from here (view.cpp).
struct PipPulse {
    const MotionCurve* curve = nullptr; // the sweep's curve, 0 to 1 over one cycle
    double seconds = 1.5;               // one cycle
    double floor = 0.12;                // the light at the curve's 0 (ui_style scanner_pulse_floor)

    double light(double running) const {
        const double cycle = running / seconds;
        return std::lerp(floor, 1.0, sampleMotion(*curve, cycle - std::floor(cycle)));
    }

    // The prompt's caret: the same pip half a cycle out of phase with the scanner on the same clock, so when the
    // blue pip is bright the orange is dim and the other way round (Glenn, 2026-11-30: "make the prompt orange
    // equivalent to a one pip knight rider bar (but have it out of phase, thanks!)").
    double opposite(double running) const { return light(running + seconds / 2); }
};

} // namespace nexus
