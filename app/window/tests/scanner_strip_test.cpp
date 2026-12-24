// The knight rider bar's state (scanner_strip.h), drawn at held times: v1.0.80's strip (src/view.cpp :5920-6225) for 0, 1,
// 9 and 40 agents, its start and its end, the nudge, and one strip a session. Pure: no clock, no device, no file.
#include "scanner_strip.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace {

using namespace nexus::app::window;
using Look = nexus::app::sync::CursorLook;

int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

constexpr std::uint64_t kA = 1, kB = 2;
const ScannerStyle kStyle;
// The transcript of a 1000 px window; the badge as wide as its characters.
const ScannerRoom kRoom{950, 17, 4, [](unsigned over) { return 9.0f * float(1 + std::to_string(over).size()) + 30; }};

int level(double light) { return int(std::lround(light * 255)); }

struct Rig {
    ScannerStrips strips;
    ScannerFrame at(double t, Look look, unsigned agents, bool still = false, std::uint64_t key = kA) {
        return strips.show(key, look, agents, t, still, kStyle, kRoom);
    }
};

// Stopped: one grey cell, no light of a lamp, nothing moving, at any time.
void stoppedIsOneGreyCell() {
    Rig r;
    for (double t : {10.0, 10.5, 99.0}) {
        const auto f = r.at(t, Look::Grey, 0);
        CHECK(f.look == Look::Grey && f.lamps.size() == 1 && f.lamps[0].lit == 0 && f.overflow == 0);
        CHECK(!f.animating || t == 10.0);
    }
    for (Look look : {Look::Red, Look::Outline, Look::None}) {
        const auto f = r.at(100, look, 5);
        CHECK(f.look == look && f.lamps.empty() && !f.animating);
    }
}

// One agent: the pulse in place, from its floor to full and back on the sweep's curve.
void oneAgentPulses() {
    Rig r;
    for (int i = 0; i <= 90; ++i) {
        const double t = i / 60.0;
        const auto f = r.at(5 + t, Look::Pulse, 1);
        const double curve = (1 - std::cos(2 * 3.141592653589793 * t / 1.5)) / 2;
        CHECK(f.lamps.size() == 1 && f.lamps[0].lit == 255 && f.animating);
        CHECK(std::abs(f.lamps[0].level - level(0.12 + 0.88 * curve)) <= 1);
    }
}

// Nine: every lamp there, and the frame is the sweep's own at that time.
void nineSweep() {
    Rig r;
    for (int i = 0; i <= 200; ++i) {
        const double t = i / 60.0;
        const auto f = r.at(20 + t, Look::Pulse, 9);
        const auto want = ScannerSweep{&kStyle.curve, 1.5, 0.55, 0.35, 9}.lights(20 + t - 20);
        CHECK(f.lamps.size() == 9 && f.overflow == 0 && !f.above && f.spread == 1);
        for (std::size_t l = 0; l < f.lamps.size(); ++l) CHECK(std::abs(f.lamps[l].level - level(want[l])) <= 1);
    }
}

// Forty do not fit two thirds of the row: the lamps that do, and the rest counted in the badge, inside the same share.
void fortyClip() {
    Rig r;
    const auto f = r.at(1, Look::Pulse, 40);
    CHECK(f.lamps.size() + f.overflow == 40 && f.overflow > 0 && f.above);
    const float drawn = float(f.lamps.size()) * 21 - 4 + 4 + kRoom.badge(f.overflow);
    CHECK(drawn <= 950 * 0.66666667f + 0.01f && drawn + 21 > 950 * 0.66666667f);
    // A strip that fits, but not in the half beside the person's bubbles, stands under them.
    CHECK(r.at(1, Look::Pulse, 25, false, kB).above && r.at(1, Look::Pulse, 25, false, kB).overflow == 0);
}

// An agent that comes and goes within the hold draws nothing; one that stays adds its lamp whole, once.
void aLampComesWhole() {
    Rig r;
    (void)r.at(0, Look::Pulse, 3);
    CHECK(r.at(1.0, Look::Pulse, 4).lamps.size() == 3 && r.at(1.2, Look::Pulse, 4).lamps.size() == 3);
    CHECK(r.at(1.21, Look::Pulse, 3).lamps.size() == 3 && r.at(1.6, Look::Pulse, 3).lamps.size() == 3);
    (void)r.at(2.0, Look::Pulse, 4);
    CHECK(r.at(2.24, Look::Pulse, 4).lamps.size() == 3);
    const auto f = r.at(2.25, Look::Pulse, 4);
    CHECK(f.lamps.size() == 4 && f.spread == 1);
}

// Starting to work opens the strip from the cursor; stopping lets it close, dark within pause and fade, then grey.
void opensAndCloses() {
    Rig r;
    (void)r.at(0, Look::Grey, 1);
    const auto first = r.at(1, Look::Pulse, 5);
    CHECK(first.lamps.size() == 5 && first.spread < 0.01f && first.lamps[0].level == 255);
    float spread = first.spread;
    for (int i = 1; i <= 30; ++i) {
        const auto f = r.at(1 + i / 60.0, Look::Pulse, 5);
        CHECK(f.spread >= spread);
        spread = f.spread;
    }
    CHECK(spread == 1);
    auto f = r.at(4, Look::Grey, 1);
    CHECK(f.look == Look::Grey && f.lamps.size() == 5 && f.lamps[0].lit == 255 && f.animating);
    int lit = 255;
    for (int i = 1; i <= 60; ++i) {
        f = r.at(4 + i / 60.0, Look::Grey, 1);
        CHECK(int(f.lamps[0].lit) <= lit);
        lit = f.lamps[0].lit;
    }
    CHECK(f.lamps.size() == 1 && lit == 0 && f.spread == 0 && !f.animating);
    // No motion: straight to the end of each.
    Rig still;
    (void)still.at(0, Look::Grey, 1, true);
    const auto held = still.at(1, Look::Pulse, 5, true);
    CHECK(held.spread == 1 && !held.animating && held.lamps.size() == 5);
    const auto later = still.at(1.4, Look::Pulse, 5, true);
    for (std::size_t i = 0; i < 5; ++i) CHECK(held.lamps[i].level == later.lamps[i].level);
    CHECK(still.at(2, Look::Grey, 1, true).lamps.size() == 1);
}

// A link lost carries nothing of the pulse over: an empty outline, and the pulse after it starts from the left.
void lostStartsAfresh() {
    Rig r;
    (void)r.at(0, Look::Pulse, 4);
    (void)r.at(2.6, Look::Pulse, 4);
    CHECK(r.at(2.7, Look::Outline, 4).lamps.empty());
    const auto f = r.at(3, Look::Pulse, 4);
    CHECK(f.lamps[0].level == 255 && f.lamps[3].level < 5);
}

// The nudge: every lamp at the peak, dark by its fade's end, and the sweep from the left after the dark; on a stopped AI
// the grey cell lights for it and comes back.
void nudgeFlashes() {
    Rig r;
    (void)r.at(0, Look::Pulse, 6);
    (void)r.at(3.4, Look::Pulse, 6);
    r.strips.nudge(kA, 3.4);
    for (const auto& lamp : r.at(3.4, Look::Pulse, 6).lamps) CHECK(lamp.level == 255);
    for (const auto& lamp : r.at(3.55, Look::Pulse, 6).lamps) CHECK(std::abs(lamp.level - 64) <= 1);
    for (const auto& lamp : r.at(3.72, Look::Pulse, 6).lamps) CHECK(lamp.level == 0);
    const auto f = r.at(3.756, Look::Pulse, 6);
    CHECK(f.lamps[0].level == 255 && f.lamps[1].level < 60 && f.lamps[5].level == 0);
    Rig idle;
    (void)idle.at(0, Look::Grey, 1);
    idle.strips.nudge(kA, 1);
    const auto flash = idle.at(1, Look::Grey, 1);
    CHECK(flash.lamps.size() == 1 && flash.lamps[0].level == 255 && flash.lamps[0].lit == 255 && flash.animating);
    CHECK(idle.at(1.4, Look::Grey, 1).lamps[0].lit == 0);
    // The clock the caret and a goal's outline take: from the start of the work, and from the restart after a nudge.
    CHECK(r.strips.clock(kA, 5, false, kStyle) == 5 - (3.4 + kStyle.nudge_seconds + kStyle.nudge_dark_seconds));
    CHECK(r.strips.clock(kA, 5, true, kStyle) == 5 - 3.4 && r.strips.clock(kB, 5, false, kStyle) == 5);
    idle.strips.nudge(kB, 1);       // a session with no strip: nothing
    CHECK(idle.strips.size() == 1);
}

// The working light's clock, which the prompt's caret goes by: from the start of the work, or from the restart after the
// last nudge; it runs on when the AI stops, and is the frame's time for a session with no strip.
void theClockIsTheSweeps() {
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };
    Rig r;
    CHECK(near(r.strips.clock(kA, 7), 7));
    (void)r.at(10, Look::Pulse, 1);
    CHECK(near(r.strips.clock(kA, 12.5), 2.5));
    r.strips.nudge(kA, 13);
    (void)r.at(13, Look::Pulse, 1);
    const double restart = 13 + kStyle.nudge_seconds + kStyle.nudge_dark_seconds;
    CHECK(near(r.strips.clock(kA, 15), 15 - restart));
    (void)r.at(16, Look::Grey, 1);
    CHECK(near(r.strips.clock(kA, 17), 17 - restart));
    // With no motion the light restarts at the nudge itself.
    r.strips.nudge(kA, 18);
    (void)r.at(18, Look::Pulse, 1, true);
    CHECK(near(r.strips.clock(kA, 18.5), 0.5));
}

// Each session has its own strip: one left and shown again is where it would be had it never been left, whatever showed
// meanwhile; one that stopped while away is settled; and a session gone keeps none.
void eachSessionItsOwn() {
    Rig left, stayed;
    (void)left.at(0, Look::Pulse, 5);
    (void)stayed.at(0, Look::Pulse, 5);
    for (int i = 1; i < 300; ++i) {
        const double t = i / 60.0;
        (void)stayed.at(t, Look::Pulse, 5);
        CHECK(!left.strips.follow(kA, Look::Pulse, 5, t, kStyle));
        (void)left.at(t, Look::Pulse, 2, false, kB);
    }
    const auto a = left.at(5, Look::Pulse, 5), b = stayed.at(5, Look::Pulse, 5);
    CHECK(a.lamps.size() == b.lamps.size());
    for (std::size_t i = 0; i < a.lamps.size(); ++i) CHECK(a.lamps[i].level == b.lamps[i].level);
    (void)left.strips.follow(kA, Look::None, 0, 6, kStyle);      // out of credits while away: it settles
    const auto back = left.at(6.01, Look::Grey, 1);
    CHECK(back.lamps.size() == 1 && back.lamps[0].lit == 0);
    CHECK(left.strips.size() == 2);
    left.strips.keep({kB});
    CHECK(left.strips.size() == 1);
    // The page of a new session: the session made takes its strip on, mid-sweep.
    left.strips.adopt(kB, ScannerStrips::session_key(77));
    const auto made = left.at(6.02, Look::Pulse, 2, false, ScannerStrips::session_key(77));
    const auto want = ScannerSweep{&kStyle.curve, 1.5, 0.55, 0.35, 2}.lights(6.02 - 1 / 60.0);
    CHECK(left.strips.size() == 1 && std::abs(made.lamps[0].level - level(want[0])) <= 1);
}

}  // namespace

int main() {
    stoppedIsOneGreyCell();
    oneAgentPulses();
    nineSweep();
    fortyClip();
    aLampComesWhole();
    opensAndCloses();
    lostStartsAfresh();
    nudgeFlashes();
    theClockIsTheSweeps();
    eachSessionItsOwn();
    if (failures) return 1;
    std::puts("scanner strip: all passed");
    return 0;
}
