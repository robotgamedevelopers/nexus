// The scanner's afterglow (scanner_glow.h; v1.0.80 tests/window/scanner_glow_test.cpp): ui_style scanner_decay_seconds drives how long a lamp the head lit
// keeps its light, and a sweep drawn frame after frame never flickers. Pure logic: time is an argument, no clock, no
// files, no network.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "scanner_glow.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The shipped sweep (window_app.h TranscriptStyle: scannerCurve, scannerSeconds; config.json ui_style scanner_spread).
const nexus::app::window::MotionCurve kCurve{{0, 0}, {0.5, 1}, {1, 0}};

nexus::app::window::ScannerSweep sweep(unsigned lamps, double decay) {
    return nexus::app::window::ScannerSweep{&kCurve, 1.5, 0.55, decay, lamps};
}

int level(double light) { return int(std::lround(light * 255)); }

// A frame as the window draws it: each lamp's 8-bit level (view.cpp ScannerLight).
std::vector<int> levels(const std::vector<double>& lights) {
    std::vector<int> out;
    for (double light : lights) out.push_back(level(light));
    return out;
}

// The decay setting is what the glow does: a lamp the head left a while ago is lit by the glow, more with a slower
// decay, not at all with none; the head's own light is the same whatever the decay.
void decaySettingDrivesTheGlow() {
    const double running = 0.5 * 1.5;    // the head at the last lamp; the first was left at the start of the cycle
    const auto none = sweep(4, 0).lights(running);
    const auto quick = sweep(4, 0.2).lights(running);
    const auto slow = sweep(4, 0.7).lights(running);
    const auto slower = sweep(4, 1.5).lights(running);
    std::printf("lamp 0, 0.73 s after the head: decay 0 %.3f, 0.2 %.3f, 0.7 %.3f, 1.5 %.3f\n", none[0], quick[0], slow[0],
        slower[0]);
    CHECK(level(none[0]) == 0);
    CHECK(quick[0] > none[0] && slow[0] > quick[0] + 0.3 && slower[0] > slow[0]);
    // e^(-age/decay), age from when the head left the lamp: the start of the cycle, a little later for its width.
    CHECK(slow[0] > std::exp(-(0.5 - 0.0) * 1.5 / 0.7) && slow[0] < std::exp(-(0.5 - 0.07) * 1.5 / 0.7));
    CHECK(level(none[3]) == 255 && level(slow[3]) == 255);
    // The lamps between fall off toward the oldest: a trail, brightest next to the head.
    CHECK(slow[2] > slow[1] && slow[1] > slow[0]);
}

// Before the head has moved there is nothing behind it: the sweep's start shows the head alone.
void noGlowBeforeTheSweep() {
    const auto start = sweep(6, 0.7).lights(0);
    const auto head = sweep(6, 0).lights(0);
    for (unsigned i = 0; i < 6; ++i) CHECK(level(start[i]) == level(head[i]));
}

// A frame is a function of its time alone.
void sameTimeSameFrame() {
    const auto s = sweep(8, 0.7);
    CHECK(s.lights(2.345) == s.lights(2.345));
}

// Still frames: drawn at 60 Hz for three cycles, each lamp brightens only while the head comes to it and otherwise only
// fades, by no more than the decay allows in a frame: at most two brightenings a cycle (the head passes on the way out
// and on the way back), never a level that jumps up and back down. Plants: a glow sampled too coarsely (gaps between
// samples flash as the head moves fast), a glow computed with real time.
void sweepNeverFlickers() {
    for (const unsigned lamps : {3u, 4u, 8u, 16u, 40u}) {
        for (const double decay : {0.2, 0.7, 3.0}) {
            const auto s = sweep(lamps, decay);
            std::vector<int> last;
            std::vector<int> rises(lamps, 0), rising(lamps, 0);
            int jumps = 0;
            const int frames = 3 * 90;
            for (int f = 0; f <= frames; ++f) {
                const auto now = s.lights(f / 60.0);
                std::vector<int> levels;
                for (const double light : now) levels.push_back(level(light));
                if (!last.empty()) {
                    // The most one frame of glow can take away, plus one level of rounding.
                    const int fall = int(std::ceil(255 * (1 - std::exp(-1 / 60.0 / decay)))) + 1;
                    for (unsigned i = 0; i < lamps; ++i) {
                        const int up = levels[i] > last[i];
                        if (up && !rising[i]) ++rises[i];
                        rising[i] = up ? 1 : (levels[i] < last[i] ? 0 : rising[i]);
                        if (last[i] - levels[i] > fall) ++jumps;
                    }
                }
                last = levels;
            }
            int most = 0;
            for (const int r : rises) most = std::max(most, r);
            if (most > 2 * 3 + 1 || jumps)
                std::fprintf(stderr, "%u lamps, decay %.1f: %d brightenings in 3 cycles, %d drops faster than the decay\n",
                    lamps, decay, most, jumps);
            CHECK(most <= 2 * 3 + 1 && jumps == 0);
        }
    }
}

// A lamp added or removed mid-cycle (spanFromNextCycle) leaves the cycle under way as it was: every lamp already there
// has the light it had, and the head crosses the new count from the next cycle on. The spans are kept only as far back
// as the afterglow reaches. Plant: the span entered from the cycle under way.
void aPipComesAndGoesWhole() {
    for (const double at : {0.2, 0.55, 0.9}) {
        const double running = 1.5 * (2 + at);   // in cycle 2
        for (const auto [before, after] : {std::pair{3u, 4u}, std::pair{4u, 3u}, std::pair{1u, 2u}, std::pair{2u, 1u}}) {
            nexus::app::window::ScannerSpans spans;
            nexus::app::window::spanFromNextCycle(spans, 0, before, 3);
            nexus::app::window::spanFromNextCycle(spans, 2, after, 3);
            auto changed = sweep(after, 0.35);
            changed.spans = &spans;
            const auto was = sweep(before, 0.35).lights(running), is = changed.lights(running);
            CHECK(changed.span(running) == before && changed.span(running + 1.5) == after);
            for (unsigned i = 0; i < std::min(before, after); ++i) CHECK(was[i] == is[i]);
            // The next cycle, at its far end, the head is on the last lamp there is.
            const auto next = changed.lights(1.5 * 3.5);
            CHECK(level(next[after - 1]) == 255);
        }
    }
    nexus::app::window::ScannerSpans spans;
    nexus::app::window::spanFromNextCycle(spans, 0, 3, 3);
    nexus::app::window::spanFromNextCycle(spans, 4, 5, 3);
    nexus::app::window::spanFromNextCycle(spans, 4, 3, 3);   // back before the next cycle: nothing changes
    CHECK(spans.size() == 1 && spans[0].second == 3);
    for (std::int64_t c = 5; c < 40; ++c) nexus::app::window::spanFromNextCycle(spans, c, unsigned(3 + c % 2), 3);
    CHECK(spans.size() <= 5);
}

// The prompt's caret is a one-pip scanner half a cycle out of phase (the owner, 2026-11-30): its light at t is the one pip's at
// t + half a cycle, at every moment of several cycles; the pip runs from its floor to 1 on the sweep's curve; when one
// is at its brightest the other is at its dimmest; and the same time gives the same light (pure, nothing to flicker).
// Plants: the caret in phase with the pip; a caret on a clock or curve of its own.
void caretIsTheOppositePip() {
    const nexus::app::window::PipPulse pip{&kCurve, 1.5, 0.12};
    for (int f = -90; f < 600; ++f) {
        const double t = f / 60.0;
        CHECK(pip.opposite(t) == pip.light(t + 0.75));
        const double cycle = t / 1.5;
        CHECK(pip.light(t) == nexus::app::window::lerp(0.12, 1.0, nexus::app::window::sampleCurve(kCurve, cycle - std::floor(cycle), nexus::app::window::Motion::Ease)));
        CHECK(pip.opposite(t) == pip.opposite(t));
        CHECK(pip.light(t) >= 0.12 && pip.light(t) <= 1.0);
    }
    // The shipped curve: dimmest at the cycle's start, brightest at its middle; the caret the other way round.
    CHECK(pip.light(0) == 0.12 && pip.opposite(0) == 1.0);
    CHECK(pip.light(0.75) == 1.0 && pip.opposite(0.75) == 0.12);
    CHECK(pip.light(1.5 * 7) == pip.opposite(1.5 * 7 + 0.75));
    // On any curve and cycle: the opposite of half a cycle on is the pip itself.
    const nexus::app::window::MotionCurve other{{0, 0.3}, {0.2, 1}, {1, 0.3}};
    const nexus::app::window::PipPulse odd{&other, 2.0, 0.25};
    for (int f = 0; f < 240; ++f) CHECK(std::abs(odd.opposite(f / 60.0 + 1.0) - odd.light(f / 60.0)) < 1e-9);
}

// The motion between keyframes is the setting's (scanner_motion), never the code's: linear crosses at constant speed and
// turns at once; ease slows into each keyframe. Both meet the keyframes exactly.
void motionIsTheSetting() {
    using nexus::app::window::Motion;
    for (const auto motion : {Motion::Ease, Motion::Linear}) {
        CHECK(nexus::app::window::sampleCurve(kCurve, 0, motion) == 0 && nexus::app::window::sampleCurve(kCurve, 0.5, motion) == 1 &&
            nexus::app::window::sampleCurve(kCurve, 1, motion) == 0);
    }
    CHECK(std::abs(nexus::app::window::sampleCurve(kCurve, 0.125, Motion::Linear) - 0.25) < 1e-9);
    CHECK(std::abs(nexus::app::window::sampleCurve(kCurve, 0.125, Motion::Ease) - (1 - std::cos(3.141592653589793 * 0.25)) / 2) < 1e-9);
    // Near an end, linear is still at full speed and ease has nearly stopped.
    const double linearStep = nexus::app::window::sampleCurve(kCurve, 0.5, Motion::Linear) - nexus::app::window::sampleCurve(kCurve, 0.49, Motion::Linear);
    const double easeStep = nexus::app::window::sampleCurve(kCurve, 0.5, Motion::Ease) - nexus::app::window::sampleCurve(kCurve, 0.49, Motion::Ease);
    CHECK(std::abs(linearStep - 0.02) < 1e-9 && easeStep < linearStep / 10);
    // The sweep's head follows the setting: a quarter of the way through a cycle on 5 lamps, linear is at lamp 2.
    auto sweepWith = [](Motion motion) {
        auto s = sweep(5, 0);
        s.motion = motion;
        return s;
    };
    CHECK(std::abs(sweepWith(Motion::Linear).head(0.25 * 1.5) - 2) < 1e-9);
    CHECK(std::abs(sweepWith(Motion::Ease).head(0.25 * 1.5) - 2) < 1e-9);    // the middle is the same either way
    CHECK(sweepWith(Motion::Ease).head(0.1 * 1.5) < sweepWith(Motion::Linear).head(0.1 * 1.5));
    // The shipped motion is ease (a ScannerSweep left as it is).
    CHECK(sweep(5, 0).motion == Motion::Ease);
    // The names the policy uses, and nothing else.
    Motion named = Motion::Ease;
    CHECK(nexus::app::window::motionNamed("linear", named) && named == Motion::Linear);
    CHECK(nexus::app::window::motionNamed("ease", named) && named == Motion::Ease);
    CHECK(!nexus::app::window::motionNamed("wobbly", named) && named == Motion::Ease);
    CHECK(std::string(nexus::app::window::motionName(Motion::Linear)) == "linear");
}

// The nudge (the owner, 2026-12-01), shipped settings: peak 1, a 1.2 s fade
// (the owner, 2026-12-01), then dark for the nudge sound's 0.22 s; both read from the defaults (kFade,
// kDark). Still frames: at the nudge every lamp is at the peak; half way through the fade every lamp is at a quarter of
// it (ease-out: (1 - 0.5)^2); from the fade's end to the restart every lamp is dark; from the restart on the frame is
// exactly the sweep's as if the AI had begun working then, its head on the left.
const double kFade = nexus::app::window::ScannerNudge{}.seconds;
const double kDark = nexus::app::window::ScannerNudge{}.dark;

void nudgeFlashesGoesDarkThenSweepsFromTheLeft() {
    const auto glow = sweep(6, 0.35);
    const nexus::app::window::ScannerNudge nudge{1, kFade, kDark};
    const double started = 0, nudged = 2.2;     // mid-sweep, the head well right of the first lamp
    const double restart = nudged + kFade + kDark;
    CHECK(kDark > 0);
    CHECK(glow.head(nudged - started) > 1);
    const auto at = nexus::app::window::nudgedLights(glow, nudge, nudged, started, nudged);
    CHECK(at.size() == 6);
    for (double light : at) CHECK(light == 1);
    for (double light : nexus::app::window::nudgedLights(glow, nudge, nudged + kFade / 2, started, nudged))
        CHECK(std::abs(light - 0.25) < 1e-9);
    for (double since : {kFade, kFade + kDark / 2, kFade + kDark - 1e-6})
        for (double light : nexus::app::window::nudgedLights(glow, nudge, nudged + since, started, nudged)) CHECK(light == 0);
    for (double after : {0.0, 0.01, kFade, kFade * 3, kFade * 6}) {
        const auto end = nexus::app::window::nudgedLights(glow, nudge, restart + after, started, nudged);
        CHECK(levels(end) == levels(glow.lights(after)));    // identical, lamp for lamp, as drawn
    }
    // From the left, moving right: at the restart the first lamp is the lit one.
    const auto first = nexus::app::window::nudgedLights(glow, nudge, restart, started, nudged);
    CHECK(first[0] == *std::max_element(first.begin(), first.end()) && first[0] > 0.9 && first[5] < 0.1);
    CHECK(glow.head(0) == 0 && glow.head(0.05) > 0);
    // Frame after frame at 60 Hz, every lamp alike, the light only ever falls until the restart: no flicker, no sweep.
    double before = 2;
    for (int f = 0; f < int((kFade + kDark) * 60); ++f) {
        const auto frame = nexus::app::window::nudgedLights(glow, nudge, nudged + f / 60.0, started, nudged);
        for (double light : frame) CHECK(light == frame[0]);
        CHECK(frame[0] <= before);
        before = frame[0];
    }
    CHECK(before == 0);
}

// The restart happens whatever the sweep was doing: nudged at any moment of a cycle (the head anywhere, moving right or
// left, or holding at an end), the frame after the dark is the same, the sweep from the left at the restart.
void nudgeResetsTheSweepWhereverItWas() {
    const auto glow = sweep(5, 0.35);
    const nexus::app::window::ScannerNudge nudge{1, kFade, kDark};
    int right = 0, left = 0;
    for (int k = 0; k < 24; ++k) {
        const double nudged = 0.4 + k * 1.5 / 24;    // through a whole cycle and a little more
        const double was = glow.head(nudged), soon = glow.head(nudged + 0.01);
        (soon > was ? right : left) += 1;
        CHECK(levels(nexus::app::window::nudgedLights(glow, nudge, nudged + kFade + kDark + 0.2, 0, nudged)) == levels(glow.lights(0.2)));
        CHECK(nudge.origin(0, nudged, nudged) == nudged + kFade + kDark);
    }
    CHECK(right > 0 && left > 0);
}

// No nudge changes nothing: the frame is the sweep's. A nudge still to come moves nothing. With no fade and no dark
// (reduced motion, view.cpp scannerNudge) the sweep restarts at the nudge, as it always did, and nothing flashes.
void noNudgeNoFlash() {
    const auto glow = sweep(6, 0.35);
    const nexus::app::window::ScannerNudge nudge{1, kFade, kDark};
    for (double t : {0.0, 0.2, 1.1, 3.4}) {
        CHECK(nexus::app::window::nudgedLights(glow, nudge, t, 0, -100) == glow.lights(t));
        CHECK(nexus::app::window::nudgedLights(glow, nudge, t, 0, t + 0.1) == glow.lights(t));
    }
    CHECK(nudge.left(-0.01) == 0 && nudge.left(kFade) == 0 && nudge.left(0) == 1);
    CHECK(!nudge.holds(-0.01) && nudge.holds(0) && nudge.holds(kFade) && !nudge.holds(kFade + kDark));
    const nexus::app::window::ScannerNudge still{1, 0, 0};
    CHECK(!still.holds(0) && still.origin(0, 2.0, 2.5) == 2.0);
    CHECK(nexus::app::window::nudgedLights(glow, still, 2.5, 0, 2.0) == glow.lights(0.5));
}

// A second nudge during the sequence restarts it cleanly: in the first one's dark, the second lights every lamp to the
// peak again, its fade and dark run their whole length from there, and the sweep restarts after the second's dark.
void secondNudgeRestartsTheSequence() {
    const auto glow = sweep(6, 0.35);
    const nexus::app::window::ScannerNudge nudge{0.8, kFade, kDark};
    const double first = 2.0, second = first + kFade + kDark / 2;   // in the first one's dark
    for (double light : nexus::app::window::nudgedLights(glow, nudge, second - 1e-6, 0, first)) CHECK(light == 0);
    for (double light : nexus::app::window::nudgedLights(glow, nudge, second, 0, second)) CHECK(std::abs(light - 0.8) < 1e-9);
    // Where the first would have restarted the sweep, the second still holds the strip.
    for (double light : nexus::app::window::nudgedLights(glow, nudge, first + kFade + kDark + 0.01, 0, second)) CHECK(light > 0 && light < 0.8);
    CHECK(levels(nexus::app::window::nudgedLights(glow, nudge, second + kFade + kDark + 1e-9, 0, second)) == levels(glow.lights(1e-9)));
    CHECK(levels(nexus::app::window::nudgedLights(glow, nudge, second + kFade + kDark + 0.7, 0, second)) == levels(glow.lights(0.7)));
}

// The strip as view.cpp draws it, frame by frame at `hz` from the moment the AI starts working, with `agents(frame)`
// agents reported: each frame's lamps (ScannerCount over scanner_count_hold, then the spans and the sweep's lights).
std::vector<std::vector<double>> stripFrames(const std::function<unsigned(int)>& agents, int frames, double hz,
                                             double hold) {
    std::vector<std::vector<double>> out;
    nexus::app::window::ScannerCount held;
    nexus::app::window::ScannerSpans spans;
    const double start = 1000;
    held.reset(agents(0), start);
    for (int f = 0; f < frames; ++f) {
        const double now = start + f / hz, running = now - start;
        const unsigned lamps = held.hear(agents(f), now, hold);
        nexus::app::window::spanFromNextCycle(spans, std::int64_t(std::floor(running / 1.5)), lamps, 4);
        auto glow = sweep(lamps, 0.35);
        glow.spans = &spans;
        out.push_back(glow.lights(running));
    }
    return out;
}

// The owner, 2026-12-01, of cells at the right that flashed for a few frames: a count that rises for 1, 2 or 5 frames and falls back, at 60 Hz and 120 Hz, at
// several moments of the sweep, leaves every frame exactly as the run with no change: the same lamps, each with the
// same light. And so does one that falls for a moment. Plant: no hold (scanner_count_hold 0), the window before this.
void aCountThatComesAndGoesDrawsNothing() {
    for (const double hz : {60.0, 120.0}) {
        for (const unsigned n : {1u, 2u, 4u}) {
            for (const int length : {1, 2, 5}) {
                for (const double at : {0.3, 1.1, 2.6}) {
                    const int from = int(at * hz), frames = int(4 * hz);
                    const auto steady = stripFrames([n](int) { return n; }, frames, hz, 0.25);
                    const auto up = stripFrames([=](int f) { return f >= from && f < from + length ? n + 1 : n; },
                                                frames, hz, 0.25);
                    const auto down = stripFrames([=](int f) { return f >= from && f < from + length ? n - 1 : n; },
                                                  frames, hz, 0.25);
                    for (int f = 0; f < frames; ++f) {
                        CHECK(up[f] == steady[f]);
                        if (n > 1) CHECK(down[f] == steady[f]);
                    }
                    const auto unheld = stripFrames([=](int f) { return f >= from && f < from + length ? n + 1 : n; },
                                                    frames, hz, 0);
                    CHECK(unheld[from].size() == n + 1);   // the plant: the phantom lamp at the right end
                }
            }
        }
    }
}

// A change that holds shows once it has held, whole, at the strip's end, never sooner and never in steps: at 60 and
// 120 Hz the lamps drawn go from n to n + 1 (and back) exactly once, on the first frame the change has lasted the hold,
// and through the rest of that cycle every lamp already there keeps the light it had in the run with no change (the
// head crosses the new count from the next cycle: scanner_glow.h, a pip comes and goes whole).
void aChangeThatHoldsShowsOnceWhole() {
    for (const double hz : {60.0, 120.0}) {
        const unsigned n = 3;
        const int from = int(0.7 * hz), back = int(2.2 * hz), frames = int(4 * hz);
        const auto steady = stripFrames([](int) { return n; }, frames, hz, 0.25);
        const auto changed = stripFrames([=](int f) { return f >= from && f < back ? n + 1 : n; }, frames, hz, 0.25);
        int moves = 0, shown = -1;
        for (int f = 1; f < frames; ++f) {
            if (changed[f].size() != changed[f - 1].size()) ++moves;
            const double held = (f - from) / hz, gone = (f - back) / hz;
            const unsigned want = f >= from && held >= 0.25 - 1e-9 && (f < back || gone < 0.25 - 1e-9) ? n + 1 : n;
            CHECK(changed[f].size() == want);
            if (shown < 0 && changed[f].size() == n + 1) shown = f;
            const bool sameCycle = shown >= 0 && std::floor(f / hz / 1.5) == std::floor(shown / hz / 1.5);
            for (unsigned i = 0; sameCycle && i < n; ++i) CHECK(changed[f][i] == steady[f][i]);
        }
        CHECK(moves == 2 && shown == from + int(std::ceil(0.25 * hz - 1e-9)));
    }
    // The count shown and the change waiting: forgotten when the count comes back, shown once it has held.
    nexus::app::window::ScannerCount held;
    held.reset(2, 0);
    CHECK(held.hear(3, 0.1, 0.25) == 2 && held.waiting());
    CHECK(held.hear(2, 0.2, 0.25) == 2 && !held.waiting());
    CHECK(held.hear(3, 0.3, 0.25) == 2 && held.hear(3, 0.54, 0.25) == 2 && held.hear(3, 0.55, 0.25) == 3);
    CHECK(!held.waiting());
    // A count that changes again inside the hold waits for its own.
    CHECK(held.hear(4, 1.0, 0.25) == 3 && held.hear(5, 1.2, 0.25) == 3 && held.hear(5, 1.3, 0.25) == 3 &&
          held.hear(5, 1.45, 0.25) == 5);
}

} // namespace

// The strip grows up to scanner_share_percent (66.666667% = 2/3 width, matching AI text; the owner, 2026-12-06),
// reserving badgeWidth room whenever clipped so the lamps plus the grey +N pill on the right stay inside that
// two-thirds budget, and setting `above` whenever the drawn strip exceeds the space beside person_bubble_max_percent
// (50% on desktop) so right-aligned person bubbles step onto the lines above rather than overlapping the strip.
void lampsStayWithinTwoThirdsAndClipWithBadge() {
    const float cell = 9, gap = 3;   // the pitch is 12 px
    const float twoThirds = 100.0f / 1.5f;
    const auto wide = nexus::app::window::scannerFit(40, 2000, cell, gap, twoThirds);
    CHECK(wide.lamps == 40);
    CHECK(!wide.clipped && !wide.above);  // 40 lamps = 477 px <= 1000 px (50% of 2000) <= 1333.33 px (2/3 of 2000)
    // At half width (141 px == 50% of 282), shares the row with 50% person bubbles (`!above`) and is unclipped.
    const auto atHalf = nexus::app::window::scannerFit(12, 282, cell, gap, twoThirds, 0.0f, 50.0f);
    CHECK(atHalf.lamps == 12 && !atHalf.clipped && !atHalf.above);
    // Past half width up to 2/3rds (room=280: 50%=140 px, 2/3=186.67 px): 12..15 lamps stay unclipped (`!clipped`),
    // while `above` is true so 50% right-aligned person bubbles step above the scanner row.
    const auto pastHalf = nexus::app::window::scannerFit(12, 280, cell, gap, twoThirds, 0.0f, 50.0f);
    CHECK(pastHalf.lamps == 12 && !pastHalf.clipped && pastHalf.above);
    const auto atTwoThirds = nexus::app::window::scannerFit(15, 280, cell, gap, twoThirds, 0.0f, 50.0f);
    CHECK(atTwoThirds.lamps == 15 && !atTwoThirds.clipped && atTwoThirds.above);  // 177 px <= 186.67 px
    // Past 2/3rds (16 lamps = 189 px > 186.67 px): clips and reserves badgeWidth + gap inside the 2/3rds budget.
    const auto overTwoThirds = nexus::app::window::scannerFit(40, 300, cell, gap, twoThirds, 30.0f, 50.0f);
    CHECK(overTwoThirds.clipped && overTwoThirds.above);
    CHECK(overTwoThirds.lamps == 14);     // budget=200, badgeRoom=33 -> 167 px -> 14 lamps (165 px) + 33 px = 198 px <= 200
    CHECK(overTwoThirds.lamps * cell + (overTwoThirds.lamps - 1) * gap + gap + 30.0f <= 200.01f);
    // Custom 50% share and 100% share remain respected.
    const auto halfExact = nexus::app::window::scannerFit(12, 282, cell, gap, 50);
    CHECK(halfExact.lamps == 12 && !halfExact.clipped && !halfExact.above);
    const auto halfOver = nexus::app::window::scannerFit(12, 280, cell, gap, 50);
    CHECK(halfOver.clipped && halfOver.lamps == 11);
    CHECK(!nexus::app::window::scannerFit(12, 280, cell, gap, 100, 0.0f, 0.0f).clipped);
    CHECK(!nexus::app::window::scannerFit(12, 280, cell, gap, 100, 0.0f, 0.0f).above);
    // Mobile full-width person bubbles (personMaxPercent = 100) always step above even a 1-lamp scanner.
    CHECK(nexus::app::window::scannerFit(1, 300, cell, gap, twoThirds, 0.0f, 100.0f).above);
    // Large fleet counts (100 and 1025 = 1024 sub-agents + 1 root turn) clamp gracefully without overflow.
    const auto hundred = nexus::app::window::scannerFit(100, 1200, cell, gap, twoThirds, 36.0f, 50.0f);
    CHECK(hundred.clipped && hundred.above && hundred.lamps == 63);
    CHECK(hundred.lamps * cell + (hundred.lamps - 1) * gap + gap + 36.0f <= 800.01f);
    const auto maxFleet = nexus::app::window::scannerFit(1025, 1200, cell, gap, twoThirds, 44.0f, 50.0f);
    CHECK(maxFleet.clipped && maxFleet.above && maxFleet.lamps == 63);
    CHECK(maxFleet.lamps * cell + (maxFleet.lamps - 1) * gap + gap + 44.0f <= 800.01f);
    // Never zero lamps: even with zero width, draws one lamp.
    CHECK(nexus::app::window::scannerFit(5, 0, cell, gap, twoThirds).lamps == 1);
    CHECK(nexus::app::window::scannerFit(5, 0, cell, gap, twoThirds).clipped);
    CHECK(nexus::app::window::scannerFit(0, 300, cell, gap, twoThirds).lamps == 1 && !nexus::app::window::scannerFit(0, 300, cell, gap, twoThirds).clipped);
}

int main() {
    nudgeFlashesGoesDarkThenSweepsFromTheLeft();
    nudgeResetsTheSweepWhereverItWas();
    noNudgeNoFlash();
    secondNudgeRestartsTheSequence();
    decaySettingDrivesTheGlow();
    noGlowBeforeTheSweep();
    sameTimeSameFrame();
    sweepNeverFlickers();
    aPipComesAndGoesWhole();
    caretIsTheOppositePip();
    motionIsTheSetting();
    aCountThatComesAndGoesDrawsNothing();
    aChangeThatHoldsShowsOnceWhole();
    lampsStayWithinTwoThirdsAndClipWithBadge();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("scanner glow: the decay setting drives the afterglow, and a sweep never flickers\n");
    return 0;
}
