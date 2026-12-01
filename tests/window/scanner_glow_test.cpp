// The scanner's afterglow (src/scanner_glow.h): ui_style scanner_decay_seconds drives how long a lamp the head lit
// keeps its light, and a sweep drawn frame after frame never flickers. Pure logic: time is an argument, no clock, no
// files, no network.

#include <cmath>
#include <cstdio>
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
const nexus::MotionCurve kCurve{{0, 0}, {0.5, 1}, {1, 0}};

nexus::ScannerSweep sweep(unsigned lamps, double decay) {
    return nexus::ScannerSweep{&kCurve, 1.5, 0.55, decay, lamps};
}

int level(double light) { return int(std::lround(light * 255)); }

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
            nexus::ScannerSpans spans;
            nexus::spanFromNextCycle(spans, 0, before, 3);
            nexus::spanFromNextCycle(spans, 2, after, 3);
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
    nexus::ScannerSpans spans;
    nexus::spanFromNextCycle(spans, 0, 3, 3);
    nexus::spanFromNextCycle(spans, 4, 5, 3);
    nexus::spanFromNextCycle(spans, 4, 3, 3);   // back before the next cycle: nothing changes
    CHECK(spans.size() == 1 && spans[0].second == 3);
    for (std::int64_t c = 5; c < 40; ++c) nexus::spanFromNextCycle(spans, c, unsigned(3 + c % 2), 3);
    CHECK(spans.size() <= 5);
}

// The prompt's caret is a one-pip scanner half a cycle out of phase (Glenn, 2026-11-30: "make the prompt orange
// equivalent to a one pip knight rider bar (but have it out of phase, thanks!)"): its light at t is the one pip's at
// t + half a cycle, at every moment of several cycles; the pip runs from its floor to 1 on the sweep's curve; when one
// is at its brightest the other is at its dimmest; and the same time gives the same light (pure, nothing to flicker).
// Plants: the caret in phase with the pip; a caret on a clock or curve of its own.
void caretIsTheOppositePip() {
    const nexus::PipPulse pip{&kCurve, 1.5, 0.12};
    for (int f = -90; f < 600; ++f) {
        const double t = f / 60.0;
        CHECK(pip.opposite(t) == pip.light(t + 0.75));
        const double cycle = t / 1.5;
        CHECK(pip.light(t) == std::lerp(0.12, 1.0, nexus::sampleCurve(kCurve, cycle - std::floor(cycle), nexus::Motion::Ease)));
        CHECK(pip.opposite(t) == pip.opposite(t));
        CHECK(pip.light(t) >= 0.12 && pip.light(t) <= 1.0);
    }
    // The shipped curve: dimmest at the cycle's start, brightest at its middle; the caret the other way round.
    CHECK(pip.light(0) == 0.12 && pip.opposite(0) == 1.0);
    CHECK(pip.light(0.75) == 1.0 && pip.opposite(0.75) == 0.12);
    CHECK(pip.light(1.5 * 7) == pip.opposite(1.5 * 7 + 0.75));
    // On any curve and cycle: the opposite of half a cycle on is the pip itself.
    const nexus::MotionCurve other{{0, 0.3}, {0.2, 1}, {1, 0.3}};
    const nexus::PipPulse odd{&other, 2.0, 0.25};
    for (int f = 0; f < 240; ++f) CHECK(std::abs(odd.opposite(f / 60.0 + 1.0) - odd.light(f / 60.0)) < 1e-9);
}

// The motion between keyframes is the setting's (scanner_motion), never the code's: linear crosses at constant speed and
// turns at once; ease slows into each keyframe. Both meet the keyframes exactly.
void motionIsTheSetting() {
    using nexus::Motion;
    for (const auto motion : {Motion::Ease, Motion::Linear}) {
        CHECK(nexus::sampleCurve(kCurve, 0, motion) == 0 && nexus::sampleCurve(kCurve, 0.5, motion) == 1 &&
            nexus::sampleCurve(kCurve, 1, motion) == 0);
    }
    CHECK(std::abs(nexus::sampleCurve(kCurve, 0.125, Motion::Linear) - 0.25) < 1e-12);
    CHECK(std::abs(nexus::sampleCurve(kCurve, 0.125, Motion::Ease) - (1 - std::cos(3.141592653589793 * 0.25)) / 2) < 1e-12);
    // Near an end, linear is still at full speed and ease has nearly stopped.
    const double linearStep = nexus::sampleCurve(kCurve, 0.5, Motion::Linear) - nexus::sampleCurve(kCurve, 0.49, Motion::Linear);
    const double easeStep = nexus::sampleCurve(kCurve, 0.5, Motion::Ease) - nexus::sampleCurve(kCurve, 0.49, Motion::Ease);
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
    CHECK(nexus::motionNamed("linear", named) && named == Motion::Linear);
    CHECK(nexus::motionNamed("ease", named) && named == Motion::Ease);
    CHECK(!nexus::motionNamed("wobbly", named) && named == Motion::Ease);
    CHECK(std::string(nexus::motionName(Motion::Linear)) == "linear");
}

} // namespace

int main() {
    decaySettingDrivesTheGlow();
    noGlowBeforeTheSweep();
    sameTimeSameFrame();
    sweepNeverFlickers();
    aPipComesAndGoesWhole();
    caretIsTheOppositePip();
    motionIsTheSetting();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("scanner glow: the decay setting drives the afterglow, and a sweep never flickers\n");
    return 0;
}
