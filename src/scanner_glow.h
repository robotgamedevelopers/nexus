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
// A pip comes and goes whole (Glenn, 2026-11-30: "Please just add/remove pips as a whole, don't do anything else."): a
// lamp's light depends on its own place and the head's path, never on how many lamps there are, and the head crosses a
// span of lamps that changes only at a cycle's start, where the shipped curve rests on the first lamp (`spans`). A lamp
// added or removed mid-cycle leaves the head, its timing and every other lamp's light exactly as they were; the cycle
// under way finishes over the lamps it started with (past a removed last lamp, the head goes on unseen and the lamp
// before it shows only the head's edge, as it always does), and the next cycle crosses the lamps there are.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus {

using MotionCurve = std::vector<std::pair<double, double>>;

// How a curve moves between its keyframes: a look setting (window.star transcript_style.scanner_motion and
// prompt_style.caret_motion), never chosen in code, so a change of it is one live policy edit (Glenn, 2026-11-30: "The
// point of nexus is that you can change the UI dynamically."). Ease: a half cosine, slowing to a stop at every keyframe;
// the shipped motion of both (Glenn, 2026-11-30, of the scanner at constant speed: "the constant time looks terrible.
// Please go back to ease-in"). Linear: straight lines at constant speed, reversing at an end at once. Repeated values
// hold a level either way.
enum class Motion { Ease, Linear };

// The policy's name for each, and back; false for a name that is neither.
inline const char* motionName(Motion motion) { return motion == Motion::Linear ? "linear" : "ease"; }
inline bool motionNamed(std::string_view name, Motion& motion) {
    if (name == "ease") motion = Motion::Ease;
    else if (name == "linear") motion = Motion::Linear;
    else return false;
    return true;
}

// The fraction `t` (0 to 1) of the way between two keyframes, as `motion` moves.
inline double motionStep(Motion motion, double t) {
    return motion == Motion::Linear ? t : (1 - std::cos(3.141592653589793 * t)) / 2;
}

// The curve's value at `time` (0 to 1), moving between its keyframes as `motion` says.
inline double sampleCurve(const MotionCurve& curve, double time, Motion motion) {
    const auto end = std::lower_bound(curve.begin(), curve.end(), time,
        [](const auto& point, double t) { return point.first < t; });
    if (end == curve.begin()) return end->second;
    if (end == curve.end()) return curve.back().second;
    const auto start = end - 1;
    return std::lerp(start->second, end->second, motionStep(motion, (time - start->first) / (end->first - start->first)));
}

// The lamps the head sweeps across from a cycle on: (first cycle, lamps), oldest first.
using ScannerSpans = std::vector<std::pair<std::int64_t, unsigned>>;

// Enter `lamps` as the span from the cycle after `cycle` (the one under way finishes over the lamps it started with),
// keeping what the afterglow can still reach: `keep` cycles back.
inline void spanFromNextCycle(ScannerSpans& spans, std::int64_t cycle, unsigned lamps, std::int64_t keep) {
    if (spans.empty()) {
        spans.push_back({INT64_MIN, lamps});
        return;
    }
    if (spans.back().second == lamps) return;
    if (spans.back().first > cycle) spans.back().second = lamps;
    else spans.push_back({cycle + 1, lamps});
    if (spans.size() > 1 && spans[spans.size() - 2].second == lamps) spans.pop_back();
    while (spans.size() > 1 && spans[1].first <= cycle - keep) spans.erase(spans.begin());
}

struct ScannerSweep {
    const MotionCurve* curve = nullptr; // the head's position over one cycle, 0 (first lamp) to 1 (last)
    double seconds = 1.5;               // one cycle
    double spread = 0.55;               // the head's Gaussian width, in lamp spacings
    double decay = 0.7;                 // the afterglow's time to fall to 1/e, in seconds; 0 leaves none
    unsigned lamps = 1;                 // the lamps drawn
    const ScannerSpans* spans = nullptr; // the lamps the head crosses, by cycle; none: `lamps` throughout
    Motion motion = Motion::Ease;       // how the head moves between the curve's keyframes (scanner_motion)

    // The lamps the head crosses in the cycle under way `running` seconds after the sweep started.
    unsigned span(double running) const {
        if (!spans || spans->empty()) return lamps;
        const auto cycle = std::int64_t(std::floor(running / seconds));
        unsigned out = spans->front().second;
        for (const auto& [from, count] : *spans) {
            if (from > cycle) break;
            out = count;
        }
        return out;
    }

    // The head's position in lamps, `running` seconds after the sweep started.
    double head(double running) const {
        const double cycle = running / seconds;
        return (std::max(1u, span(running)) - 1) * sampleCurve(*curve, cycle - std::floor(cycle), motion);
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

// The number of lamps the strip shows while an AI works (Glenn, 2026-12-01: "In Stella I am still seeing phantom flashes
// of cells in the knight rider bar for a few frames", "I really want this to be fixed. It looks terrible."): the count
// of agents working moves the strip only once it has held for `hold` seconds (transcript_style scanner_count_hold). A
// count that changes and comes back inside the hold changes nothing on screen, so no lamp ever shows for a moment; a
// change that holds adds or removes its lamps whole, at the strip's end, as ever (above). Pure: time is an argument.
struct ScannerCount {
    unsigned shown = 1;     // the count the strip draws
    unsigned heard = 1;     // the count last reported, waiting out the hold while it differs from `shown`
    double since = 0;       // when `heard` was first reported

    // Start afresh at `count`, shown at once: the strip starting to work, or a tab's first strip.
    void reset(unsigned count, double now) {
        shown = heard = count;
        since = now;
    }

    // The count reported at `now`; returns the count to draw.
    unsigned hear(unsigned count, double now, double hold) {
        if (count != heard) {
            heard = count;
            since = now;
        }
        if (heard != shown && !(now - since < hold)) shown = heard;
        return shown;
    }

    // A change is waiting out its hold: frames must go on until it is shown or forgotten.
    bool waiting() const { return heard != shown; }
};

// The nudge (Glenn, 2026-12-01: "can you make the whole knight rider display flash bright then quickly fade on the
// nudge too?" and "reset it to left of sweep."; 2026-12-02: "Can you please extend the nudge so it flashes, then goes
// dark, before restarting the knight rider sweep left to right (after the sound finishes basically)."): at the empty
// Enter with nothing queued that nudges a working AI (sounds.nudge), every lamp lights to `peak` at once, the flash
// fades over `seconds` to dark, easing out (fast at first, settling gently), the strip stays dark for `dark` more
// seconds (the nudge sound's length, transcript_style scanner_nudge_dark_seconds), and then the sweep starts again from
// the left, moving right, whatever it was doing before. No sweep lamp is lit from the nudge to the restart. Pure: a
// frame is a function of its time, when the AI began working and the last nudge, so nothing flickers or repeats, a
// second nudge during the sequence starts it afresh, and from the restart on the frame is exactly the sweep's as if the
// AI had begun working then.
struct ScannerNudge {
    double peak = 1;        // each lamp's light at the nudge, 0 to 1 (transcript_style scanner_nudge_peak)
    double seconds = 1.2;   // the flash's fade to dark (transcript_style scanner_nudge_seconds)
    double dark = 0.22;     // dark after the fade, before the sweep restarts (transcript_style scanner_nudge_dark_seconds)

    // What is left of the flash `since` seconds after the nudge: 1 at the nudge, easing out to 0 at `seconds`; 0 before
    // it and from the fade's end on.
    double left(double since) const {
        if (!(since >= 0) || !(since < seconds)) return 0;
        const double rest = 1 - since / seconds;
        return rest * rest;
    }

    // Whether the nudge holds the strip `since` seconds after it: from the nudge to the sweep's restart, the flash and
    // then dark, and no sweep.
    bool holds(double since) const { return since >= 0 && since < seconds + dark; }

    // Every lamp's light `since` seconds after the nudge while it holds the strip: the flash fading to dark.
    double light(double since) const { return peak * left(since); }

    // When the sweep's clock starts: when the AI began working, or the restart after the last nudge after it. A nudge
    // after `until` (the moment the sweep is drawn at; when it stopped, for a strip that stopped working) is not yet: it
    // moves nothing. While the nudge holds the strip the origin is after `until`, and the sweep is not drawn.
    double origin(double started, double nudged, double until) const {
        return nudged <= until ? std::max(started, nudged + seconds + dark) : started;
    }
};

// Each lamp's light at `time`: the nudge's flash and dark while it holds the strip, else the sweep from its origin
// (ScannerNudge::origin).
inline std::vector<double> nudgedLights(const ScannerSweep& sweep, const ScannerNudge& nudge, double time, double started,
                                        double nudged) {
    if (nudged <= time && nudge.holds(time - nudged))
        return std::vector<double>(sweep.lamps, nudge.light(time - nudged));
    return sweep.lights(time - nudge.origin(started, nudged, time));
}

// One lamp alone: the pulse in place a one-pip scanner shows (the head never leaves its lamp, so its light rises and
// falls with the sweep's curve, from `floor` to 1), `running` seconds after the sweep started. Pure: time is an
// argument. The scanner's single lamp and the prompt's caret both take their light from here (view.cpp).
struct PipPulse {
    const MotionCurve* curve = nullptr; // the sweep's curve, 0 to 1 over one cycle
    double seconds = 1.5;               // one cycle
    double floor = 0.12;                // the light at the curve's 0 (ui_style scanner_pulse_floor)
    Motion motion = Motion::Ease;       // how it moves between the curve's keyframes (scanner_motion)

    double light(double running) const {
        const double cycle = running / seconds;
        return std::lerp(floor, 1.0, sampleCurve(*curve, cycle - std::floor(cycle), motion));
    }

    // The prompt's caret: the same pip half a cycle out of phase with the scanner on the same clock, so when the
    // blue pip is bright the orange is dim and the other way round (Glenn, 2026-11-30: "make the prompt orange
    // equivalent to a one pip knight rider bar (but have it out of phase, thanks!)").
    double opposite(double running) const { return light(running + seconds / 2); }
};

// The strip across its row (Glenn, 2026-12-06: "can you please restrict the knight rider bar to no more than 1/2
// width", "bring back the number in the little grey popup to the right", "anytime you have to clip it", then
// "Please increase the knight rider bar to the 2/3rds matching AI text"): one lamp per agent working up to at most
// `sharePercent` of `room` (ui_style.scanner_share_percent, 66.666667 = two thirds, matching transcript_style.reply_width).
// Whenever `count` exceeds what fits inside that budget, lamps are clipped so the strip (including `badgeWidth`, the
// little grey +N pill and its gap when shown) stays within that share, and `clipped` is true so the pill renders on the
// right. While the drawn strip fits in the horizontal room left beside the person's right-aligned bubbles
// (`100 - personMaxPercent` of `room`; 50% on desktop), `above` is false and the strip shares their line; past that,
// `above` is true so the person's bubbles stand on the lines above it instead of overlapping the strip.
struct ScannerFit {
    unsigned lamps = 1;    // the lamps drawn, at least one
    bool clipped = false;  // true when count exceeds what fits in the share budget (+N pill shown)
    bool above = false;    // true when the drawn strip exceeds the room beside personMaxPercent
};
inline ScannerFit scannerFit(unsigned count, float room, float cell, float gap, float sharePercent,
                             float badgeWidth = 0.0f, float personMaxPercent = 50.0f) {
    const unsigned wanted = std::max(1u, count);
    const float clampedRoom = std::max(0.f, room);
    const float share = std::clamp(sharePercent, 1.0f, 100.0f) / 100.0f;
    const float budget = clampedRoom * share;
    const float pitch = cell + gap;
    const auto fitsIn = [&](float width) -> unsigned {
        const float fits = pitch > 0 ? std::floor((std::max(0.f, width) + gap + 0.01f) / pitch) : float(wanted);
        return std::max(1u, std::min(wanted, unsigned(std::min(fits, 1e6f))));
    };
    const float besideRoom = clampedRoom * std::clamp(100.0f - personMaxPercent, 0.0f, 100.0f) / 100.0f;
    const unsigned unclipped = fitsIn(budget);
    if (wanted <= unclipped) {
        const float drawn = wanted * cell + (wanted - 1) * gap;
        return {wanted, false, drawn > besideRoom + 0.01f};
    }
    const float badgeRoom = badgeWidth > 0 ? badgeWidth + gap : 0.0f;
    const unsigned lamps = fitsIn(std::max(0.f, budget - badgeRoom));
    const float drawn = lamps * cell + (lamps - 1) * gap + badgeRoom;
    return {lamps, true, drawn > besideRoom + 0.01f};
}

} // namespace nexus
