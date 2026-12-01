// The scanner's afterglow (src/scanner_glow.h): ui_style scanner_decay_seconds drives how long a lamp the head lit
// keeps its light, and a sweep drawn frame after frame never flickers. Pure logic: time is an argument, no clock, no
// files, no network.

#include <cmath>
#include <cstdio>
#include <functional>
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

// What the afterglow can ask for, as view.cpp keeps it: decay * ln 510 seconds and a frame.
constexpr double kKeep = 0.7 * 6.2344 + 1.0 / 60;

// A sweep drawn frame by frame at 60 Hz as view.cpp draws it: each frame the count of lamps is read and entered in the
// extent, then the head and the lights are taken. `lamps(f)` is the count at frame f.
// Frames, indexed by frame number.
template <class T> struct Frames : std::vector<T> {
    const T& operator[](int f) const { return std::vector<T>::operator[](std::size_t(f)); }
};
struct Drawn {
    Frames<double> head, extent;
    Frames<std::vector<double>> lights;
    Frames<unsigned> lamps;
};
Drawn draw(const std::function<unsigned(int)>& lamps, int frames, double decay = 0.7) {
    Drawn out;
    nexus::ScannerExtent extent;
    for (int f = 0; f < frames; ++f) {
        const double running = f / 60.0;
        const unsigned n = lamps(f);
        extent.set(running, n, kKeep);
        auto s = sweep(n, decay);
        s.extent = &extent;
        out.head.push_back(s.head(running));
        out.extent.push_back(extent.at(running));
        out.lights.push_back(s.lights(running));
        out.lamps.push_back(n);
    }
    return out;
}

// The bug (Glenn, 2026-11-30: "the knight rider then stops at the second last blip before returning left. No. It must
// expand as the blips expand!!! smoothly ideally."): a lamp added while the head sweeps right is reached in the same
// cycle, the head turning on it and not one short; a lamp removed, the head turns on the new last one. The change
// comes at several moments of the rightward half, each early enough for the glide (kScannerExtentSeconds) to end
// before the turn. Plant: the range held for the whole cycle (the old ScannerSpans), which turned at the old last lamp.
void anAddedLampIsReachedInTheCycleUnderWay() {
    const int cycle = 90;   // frames, 1.5 s at 60 Hz
    const int turn = cycle + cycle / 2;   // the far end of cycle 1
    for (const unsigned n : {1u, 3u, 6u}) {
        for (const double at : {0.05, 0.15, 0.25, 0.3}) {
            const int change = cycle + int(at * cycle);
            const auto added = draw([&](int f) { return f < change ? n : n + 1; }, 2 * cycle);
            const auto removed = draw([&](int f) { return f < change ? n + 1 : n; }, 2 * cycle);
            double furthest = 0;
            for (int f = change; f < 2 * cycle; ++f) furthest = std::max(furthest, added.head[f]);
            if (std::abs(added.head[turn] - n) > 1e-9 || std::abs(removed.head[turn] - (n - 1)) > 1e-9)
                std::fprintf(stderr, "%u -> %u lamps at %.2f of the cycle: turned at %.3f (removed: %.3f)\n", n, n + 1, at,
                    added.head[turn], removed.head[turn]);
            CHECK(std::abs(added.head[turn] - n) < 1e-9);
            CHECK(std::abs(furthest - n) < 1e-9);
            CHECK(std::abs(removed.head[turn] - (n - 1)) < 1e-9);
            // At the far end the new last lamp is the brightest.
            CHECK(level(added.lights[turn][n]) == 255);
        }
    }
    // A lamp added just before the turn: the far end glides on outward as the head turns, so it gets past the old last
    // lamp, toward the new one, in the cycle under way; the next cycle reaches it.
    const auto late = draw([&](int f) { return f < turn - 3 ? 3u : 4u; }, 3 * cycle);
    double furthest = 0;
    for (int f = turn - 3; f < 2 * cycle; ++f) furthest = std::max(furthest, late.head[f]);
    CHECK(furthest > 2.0 && furthest < 3.0);
    CHECK(std::abs(late.head[2 * cycle + cycle / 2] - 3) < 1e-9);
}

// Smooth: the extent never steps by more than its glide allows in a frame (pi/2 lamps per glide time, for a change of
// one lamp: 0.105 of a lamp at 60 Hz), and the head never by more than the sweep itself moves it plus that; at the
// frame a lamp comes or goes, the head and the extent are exactly where they were. Changes at every moment of a cycle,
// one and two lamps at once, coming and going. Plant: the extent set to the new count at once (the head jumped a lamp).
void theRangeGlidesAndTheHeadNeverJumps() {
    const int cycle = 90;
    const double glideStep = 0.11;   // pi/2 / (0.25 s * 60 Hz), and a little: the small epsilon a frame may move it
    // The most the sweep moves the head in a frame with the range steady at `lamps`.
    const auto sweepStep = [&](unsigned lamps) {
        const auto steady = draw([&](int) { return lamps; }, cycle + 1);
        double most = 0;
        for (int f = 1; f <= cycle; ++f) most = std::max(most, std::abs(steady.head[f] - steady.head[f - 1]));
        return most;
    };
    for (int change = cycle; change < 2 * cycle; change += 7) {
        for (const auto [before, after] : {std::pair{3u, 4u}, std::pair{4u, 3u}, std::pair{2u, 4u}, std::pair{4u, 2u},
                 std::pair{1u, 2u}, std::pair{2u, 1u}}) {
            const auto d = draw([&](int f) { return f < change ? before : after; }, 3 * cycle);
            const double delta = std::abs(double(after) - double(before));
            const double headStep = sweepStep(std::max(before, after)) + glideStep * delta + 1e-9;
            int bad = 0;
            for (int f = 1; f < 3 * cycle; ++f) {
                bad += std::abs(d.extent[f] - d.extent[f - 1]) > glideStep * delta + 1e-9;
                bad += std::abs(d.head[f] - d.head[f - 1]) > headStep;
            }
            if (bad) std::fprintf(stderr, "%u -> %u lamps at frame %d: %d frames stepped too far\n", before, after, change, bad);
            CHECK(bad == 0);
            // The frame of the change draws the head where the frame before left it, moved only by the sweep.
            const auto steady = draw([&](int) { return before; }, change + 1);
            CHECK(d.head[change] == steady.head[change] && d.extent[change] == double(before));
            // And the glide ends: the extent is the count from kScannerExtentSeconds on.
            CHECK(d.extent[change + int(nexus::kScannerExtentSeconds * 60) + 1] == double(after));
        }
    }
}

// No flicker across a change: drawn at 60 Hz while lamps come and go, every lamp that stands in two frames in a row
// falls no faster than the decay lets it. Plant: the extent set to the new count at once.
void aChangeNeverFlickers() {
    for (const double decay : {0.2, 0.7}) {
        const auto d = draw([](int f) { return f < 100 ? 3u : f < 160 ? 5u : f < 200 ? 4u : 2u; }, 300, decay);
        const int fall = int(std::ceil(255 * (1 - std::exp(-1 / 60.0 / decay)))) + 1;
        int jumps = 0;
        for (int f = 1; f < int(d.lights.size()); ++f)
            for (unsigned i = 0; i < std::min(d.lamps[f], d.lamps[f - 1]); ++i)
                jumps += level(d.lights[f - 1][i]) - level(d.lights[f][i]) > fall;
        if (jumps) std::fprintf(stderr, "decay %.1f: %d drops faster than the decay\n", decay, jumps);
        CHECK(jumps == 0);
    }
}

// The extent is a function of the time it is asked about: the afterglow asks where the head was a moment ago and gets
// what was drawn then, and what is dropped as too old changes no answer within reach.
void theExtentIsAFunctionOfTime() {
    nexus::ScannerExtent kept, pruned;
    std::vector<double> asked;
    for (int f = 0; f < 3000; ++f) {
        const double running = f / 60.0;
        const unsigned n = 1 + unsigned((f / 23) % 5);
        kept.set(running, n, 1e9);
        pruned.set(running, n, kKeep);
        for (const double back : {0.0, 0.1, 1.0, kKeep - 1.0 / 60})
            CHECK(pruned.at(running - back) == kept.at(running - back));
        asked.push_back(kept.at(running));
    }
    for (int f = 0; f < 3000; ++f) CHECK(kept.at(f / 60.0) == asked[std::size_t(f)]);
    CHECK(pruned.changes.size() < 20);
    // Reset: settled at once.
    pruned.reset(4);
    CHECK(pruned.at(1000) == 4 && pruned.at(-5) == 4);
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
        CHECK(pip.light(t) == std::lerp(0.12, 1.0, nexus::sampleMotion(kCurve, cycle - std::floor(cycle))));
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

// Blips never show (Glenn, 2026-11-30: "every few second she creates extra pips briefly and deletes them again within
// 0.25 secs."): four agents, spiking to eight for 0.25 s every 3 s, seen frame by frame at 60 Hz for 12 s, always show
// four pips, and the head's range never moves from four. An agent that lasts shows kScannerPipSeconds after it
// started, and one that ends goes at once. Plant: the pips shown as the agents seen (they flickered to eight).
void blipsNeverShow() {
    nexus::ScannerPips pips;
    nexus::ScannerExtent extent;
    pips.reset(0, 4);
    int shownOther = 0, moved = 0;
    for (int f = 0; f < 12 * 60; ++f) {
        const double now = f / 60.0;
        const unsigned seen = f % 180 >= 100 && f % 180 < 115 ? 8u : 4u;
        const unsigned shown = pips.shown(now, seen);
        extent.set(now, shown, kKeep);
        shownOther += shown != 4;
        moved += extent.at(now) != 4.0;
    }
    if (shownOther || moved) std::fprintf(stderr, "blips: %d frames showed another count, %d moved the range\n", shownOther, moved);
    CHECK(shownOther == 0 && moved == 0);
    pips.reset(0, 4);
    for (int f = 0; f < 60; ++f) {
        const unsigned shown = pips.shown(f / 60.0, f < 6 ? 4u : 6u);
        CHECK(shown == (f < 36 ? 4u : 6u));
    }
    for (int f = 60; f < 70; ++f) CHECK(pips.shown(f / 60.0, 3) == 3);
    CHECK(pips.seen.size() <= 3);
}

} // namespace

int main() {
    decaySettingDrivesTheGlow();
    noGlowBeforeTheSweep();
    sameTimeSameFrame();
    sweepNeverFlickers();
    anAddedLampIsReachedInTheCycleUnderWay();
    theRangeGlidesAndTheHeadNeverJumps();
    aChangeNeverFlickers();
    theExtentIsAFunctionOfTime();
    caretIsTheOppositePip();
    blipsNeverShow();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("scanner glow: the decay setting drives the afterglow, a sweep never flickers, and its range glides to the lamps there are\n");
    return 0;
}
