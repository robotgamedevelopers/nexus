// Unit tests of nexus::ToggleMotion (src/toggle_motion.h): the system hotkey's zoom and fade (Glenn, 2026-12-04: "get it
// back, and lock that in. we don't lose that."). Time is an argument; the window is a stand-in that does what the
// motion answers, as main.cpp's carryOut, trace and beginFrame do. No window, no clock, no OS.

#include "toggle_frame.h"
#include "toggle_motion.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using nexus::ToggleCarry;
using nexus::ToggleLook;
using nexus::ToggleMotion;
using nexus::TogglePhase;
using nexus::ToggleShow;
using nexus::ToggleTiming;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

constexpr double kFrame = 1.0 / 120;    // a ProMotion display's frame
const ToggleTiming kShipped{};          // policy/rules/config.json ui_style: 0.12, 0.12, 0.98

// The window, as main.cpp carries the motion out: on screen or not, and the look it was last given.
struct Window {
    ToggleMotion motion;
    bool onScreen = false;
    ToggleLook look{0, 1};
    std::vector<ToggleLook> seen;     // each look given while on screen, in order

    void give(ToggleLook l) {
        look = l;
        if (onScreen) seen.push_back(l);
    }
    // carryOut Show, then (for a veiled window) trace's reveal once nexus's frame is drawn, `drawn` seconds later.
    void show(bool hotkey, double now, double drawn = kFrame) {
        switch (motion.show(hotkey, onScreen, now, kShipped)) {
        case ToggleShow::Veil:
            onScreen = true;
            give(motion.look());
            give(motion.revealed(now + drawn));
            break;
        case ToggleShow::Reverse:
            give(motion.look());
            break;
        case ToggleShow::Shown:
            break;
        }
    }
    void hide(bool hotkey, double now) {
        if (!motion.hide(hotkey, onScreen, now, kShipped)) onScreen = false;
    }
    // beginFrame's steps, one a frame, from `now` until the motion stands still; returns the time after.
    double run(double now) {
        for (int i = 0; i < 1000 && motion.moving(); ++i) {
            now += kFrame;
            const auto f = motion.frame(now);
            give(f.look);
            if (f.orderOut) onScreen = false;
        }
        return now;
    }
};

bool between(double x) { return x > 0 && x < 1; }

// The show is animated: between hidden and fully shown there are frames, alpha and scale rise together, never fall,
// and end exactly at 1 with the look a show without the animation gives (the non-animated final frame). This is the
// test that fails when the animation is absent (fd33e8d2's state, or toggleShowLook answering {1, 1} at once).
void theHotkeysShowZoomsAndFadesIn() {
    Window w;
    w.show(true, 10.0);
    CHECK(w.motion.phase() == TogglePhase::In);
    w.run(10.0 + kFrame);
    CHECK(w.motion.phase() == TogglePhase::Still);
    int partial = 0;
    for (std::size_t i = 1; i < w.seen.size(); ++i) {
        CHECK(w.seen[i].alpha >= w.seen[i - 1].alpha);
        CHECK(w.seen[i].scale >= w.seen[i - 1].scale);
        if (between(w.seen[i].alpha)) {
            ++partial;
            CHECK(w.seen[i].scale > kShipped.scaleFrom - 1e-12 && w.seen[i].scale < 1);
        }
    }
    CHECK(partial >= 8);     // 0.12 s at 120 Hz: about 14 frames on the way in
    Window plain;
    plain.show(false, 10.0);
    CHECK(w.seen.back() == (ToggleLook{1, 1}));
    CHECK(w.seen.back() == plain.look);
    CHECK(w.seen.back().alpha == 1.0 && w.seen.back().scale == 1.0);
}

// The first look on screen is the veil (alpha 0: nothing of a stale frame shows), then nexus's own frame at the
// reveal, already part of the way in: the clock runs from the press, by at most one frame at 60 Hz.
void theFirstFrameIsNexussOwnAndStartsAtThePress() {
    Window w;
    w.show(true, 5.0, 0.004);
    CHECK(w.seen.size() == 2);
    CHECK(w.seen[0].alpha == 0);
    CHECK(between(w.seen[1].alpha));
    CHECK(std::fabs(w.seen[1].alpha - nexus::toggleEase(0.004 / kShipped.showSeconds)) < 1e-12);
    // A reveal that waits long (a sprint page being prepared) still has the whole zoom: the lead is capped.
    Window slow;
    slow.show(true, 5.0, 0.5);
    CHECK(std::fabs(slow.seen[1].alpha - nexus::toggleEase(ToggleMotion::kLead / kShipped.showSeconds)) < 1e-12);
    CHECK(slow.motion.phase() == TogglePhase::In);
}

// The hotkey's hide zooms and fades out, falling together, and the frame that ends it takes the window off the screen
// at alpha 0, exactly at hideSeconds: no afterimage, and nothing after (no second flash).
void theHotkeysHideZoomsAndFadesOutAndEnds() {
    Window w;
    w.show(true, 1.0);
    double now = w.run(1.0);
    w.seen.clear();
    const double hid = now;
    w.hide(true, hid);
    CHECK(w.onScreen);
    CHECK(w.motion.hiding());
    CHECK(w.motion.phase() == TogglePhase::Out);
    double end = hid;
    int partial = 0;
    for (int i = 0; i < 1000 && w.motion.moving(); ++i) {
        end += kFrame;
        const auto f = w.motion.frame(end);
        w.give(f.look);
        if (between(f.look.alpha)) ++partial;
        if (f.orderOut) {
            CHECK(f.look.alpha == 0);
            CHECK(f.look.scale == kShipped.scaleFrom);
            CHECK(end - hid >= kShipped.hideSeconds);
            CHECK(end - hid < kShipped.hideSeconds + kFrame + 1e-9);
            w.onScreen = false;
        }
    }
    CHECK(!w.onScreen);
    CHECK(partial >= 8);
    for (std::size_t i = 1; i < w.seen.size(); ++i) {
        CHECK(w.seen[i].alpha <= w.seen[i - 1].alpha);
        CHECK(w.seen[i].scale <= w.seen[i - 1].scale);
    }
    // After the end nothing moves and nothing is given: frames at any later time leave it off and still.
    const auto before = w.seen.size();
    for (int i = 0; i < 60; ++i) {
        end += kFrame;
        CHECK(!w.motion.moving());
        w.give(w.motion.frame(end).look);
    }
    CHECK(w.seen.size() == before);
}

// Only the hotkey animates: any other show is whole at its first frame, any other hide is at once.
void nothingButTheHotkeyAnimates() {
    Window w;
    w.show(false, 1.0);
    CHECK(w.motion.phase() == TogglePhase::Still);
    CHECK(w.look == (ToggleLook{1, 1}));
    CHECK(w.seen.size() == 2 && w.seen[0].alpha == 0);   // the veil, then whole
    w.hide(false, 2.0);
    CHECK(!w.onScreen);
    CHECK(!w.motion.moving());
    // A hide nexus does for another reason in the middle of the hotkey's show or hide is at once too.
    Window mid;
    mid.show(true, 1.0);
    mid.hide(false, 1.05);
    CHECK(!mid.onScreen && !mid.motion.moving());
    mid.show(true, 2.0);
    mid.run(2.0);
    mid.hide(true, 3.0);
    mid.motion.frame(3.05);
    mid.hide(false, 3.06);
    CHECK(!mid.onScreen && !mid.motion.moving() && !mid.motion.hiding());
}

// Launch shows nothing: a motion nobody showed is still, off the screen, and frames give it nothing.
void launchShowsNothing() {
    ToggleMotion m;
    CHECK(m.phase() == TogglePhase::Still);
    CHECK(!m.moving() && !m.hiding());
    CHECK(m.look().alpha == 0);
    for (int i = 0; i < 100; ++i) {
        const auto f = m.frame(i * kFrame);
        CHECK(!f.orderOut);
        CHECK(f.look.alpha == 0);
    }
    // A hide at launch (the lock's, shutdown's) is at once and changes nothing.
    CHECK(!m.hide(true, false, 0.5, kShipped));
    CHECK(!m.moving());
}

// A hotkey press while it fades out zooms it back in from the look it has, on screen; a hide mid-show fades out from
// the look it has. No jump either way.
void aPressMidwayGoesOnFromTheLookItHas() {
    Window w;
    w.show(true, 1.0);
    double now = w.run(1.0);
    w.hide(true, now);
    now += 0.04;
    const ToggleLook mid = w.motion.frame(now).look;
    w.give(mid);
    CHECK(between(mid.alpha));
    w.show(true, now);
    CHECK(w.onScreen);
    CHECK(w.motion.phase() == TogglePhase::In);
    CHECK(std::fabs(w.motion.look().alpha - mid.alpha) < 1e-12);
    const ToggleLook next = w.motion.frame(now + kFrame).look;
    CHECK(next.alpha > mid.alpha);
    CHECK(std::fabs(w.motion.frame(now).look.alpha - mid.alpha) < 1e-9);    // the clock was set to the same look
    now = w.run(now);
    CHECK(w.look == (ToggleLook{1, 1}));
    // Mid-show, the hotkey's hide fades out from where the show had got to.
    Window s;
    s.show(true, 1.0);
    const ToggleLook part = s.motion.frame(1.0 + 0.03).look;
    CHECK(between(part.alpha));
    CHECK(s.motion.hide(true, true, 1.03, kShipped));
    CHECK(std::fabs(s.motion.frame(1.03).look.alpha - part.alpha) < 1e-9);
    CHECK(s.motion.frame(1.03 + kFrame).look.alpha < part.alpha);
    // A show not the hotkey's while it fades out is whole at once.
    Window o;
    o.show(true, 1.0);
    now = o.run(1.0);
    o.hide(true, now);
    o.motion.frame(now + 0.03);
    CHECK(o.motion.show(false, true, now + 0.03, kShipped) == ToggleShow::Reverse);
    CHECK(o.motion.look() == (ToggleLook{1, 1}));
    CHECK(!o.motion.moving());
}

// The hotkey's hide of a window still veiled (nexus's frame not yet on it) is at once, as before.
void aHideBeforeTheFirstFrameIsAtOnce() {
    ToggleMotion m;
    CHECK(m.show(true, false, 1.0, kShipped) == ToggleShow::Veil);
    CHECK(m.phase() == TogglePhase::Veiled);
    CHECK(!m.hide(true, true, 1.001, kShipped));
    CHECK(m.phase() == TogglePhase::Still);
}

// The timing is the profile's: 0 makes the hotkey's show and hide immediate; others change length and size.
void theTimingIsLive() {
    const ToggleTiming off{0, 0, 0.98};
    ToggleMotion m;
    CHECK(m.show(true, false, 1.0, off) == ToggleShow::Veil);
    CHECK(m.revealed(1.01) == (ToggleLook{1, 1}));
    CHECK(!m.moving());
    CHECK(!m.hide(true, true, 2.0, off));
    const ToggleTiming slow{0.5, 0.25, 0.9};
    CHECK(nexus::toggleShowLook(slow, 0) == (ToggleLook{0, 0.9}));
    CHECK(nexus::toggleShowLook(slow, 0.5) == (ToggleLook{1, 1}));
    CHECK(between(nexus::toggleShowLook(slow, 0.25).alpha));
    CHECK(nexus::toggleHideLook(slow, 0.25) == (ToggleLook{0, 0.9}));
    // A change of profile mid-animation waits for the next toggle: the one running keeps its timing.
    ToggleMotion k;
    k.show(true, false, 1.0, kShipped);
    k.revealed(1.0);
    CHECK(k.show(true, true, 1.01, slow) == ToggleShow::Shown);
    CHECK(k.frame(1.0 + kShipped.showSeconds).look == (ToggleLook{1, 1}));
}

// The ease and the looks: exact ends, continuity of scale with alpha, and a monotone ease.
void theLooks() {
    CHECK(nexus::toggleEase(0) == 0);
    CHECK(nexus::toggleEase(1) == 1);
    CHECK(nexus::toggleEase(-1) == 0 && nexus::toggleEase(2) == 1);
    double last = 0;
    for (int i = 1; i <= 1000; ++i) {
        const double e = nexus::toggleEase(i / 1000.0);
        CHECK(e >= last);
        last = e;
    }
    for (int i = 0; i <= 24; ++i) {
        const double t = i * 0.005;
        const auto in = nexus::toggleShowLook(kShipped, t), out = nexus::toggleHideLook(kShipped, t);
        CHECK(std::fabs(in.scale - (kShipped.scaleFrom + (1 - kShipped.scaleFrom) * in.alpha)) < 1e-12);
        CHECK(std::fabs(out.scale - (kShipped.scaleFrom + (1 - kShipped.scaleFrom) * out.alpha)) < 1e-12);
    }
    CHECK(nexus::toggleShowLook(kShipped, 0.12) == (ToggleLook{1, 1}));
    CHECK(nexus::toggleHideLook(kShipped, 0) == (ToggleLook{1, 1}));
    CHECK(nexus::toggleHideLook(kShipped, 0.12) == (ToggleLook{0, 0.98}));
}

} // namespace

// Windows and Linux (toggle_frame.h): the hotkey's show is drawn in nexus's frame. Veiled, the window is transparent and
// the frame drawn first is the look the show starts from, nothing seen; from the reveal the window is whole and the
// frame carries the look, rising to exactly whole.
void inTheFrameTheHotkeysShowRisesFromNothing() {
    ToggleMotion m;
    CHECK(m.show(true, false, 10, kShipped) == ToggleShow::Veil);
    CHECK(m.animates());
    const ToggleCarry veiled = nexus::toggleCarry(m.phase(), m.look(), m.animates());
    CHECK(veiled.windowOpacity == 0);
    CHECK(veiled.frame == (ToggleLook{0, 1}));      // nothing seen, laid out whole
    const ToggleLook first = m.revealed(10 + kFrame);
    CHECK(!m.animates());
    ToggleCarry c = nexus::toggleCarry(m.phase(), first, m.animates());
    CHECK(c.windowOpacity == 1);
    CHECK(c.frame == first);
    CHECK(first.alpha > 0 && first.alpha < 1);
    double alpha = first.alpha;
    for (double t = 10 + 2 * kFrame; m.moving(); t += kFrame) {
        const auto f = m.frame(t);
        c = nexus::toggleCarry(m.phase(), f.look, m.animates());
        CHECK(c.windowOpacity == 1);
        CHECK(c.frame == f.look);
        CHECK(f.look.alpha >= alpha);
        alpha = f.look.alpha;
    }
    CHECK(c.frame == (ToggleLook{1, 1}));
}

// Windows and Linux: any other show is whole at once: its first frame is whole, unseen until the window shows it.
void inTheFrameOtherShowsAreWholeAtOnce() {
    for (const auto& timing : {kShipped, ToggleTiming{0, 0, 0.98}}) {
        for (const bool hotkey : {false, true}) {
            if (hotkey && timing.showSeconds > 0) continue;     // the hotkey's show that moves, above
            ToggleMotion m;
            CHECK(m.show(hotkey, false, 10, timing) == ToggleShow::Veil);
            CHECK(!m.animates());
            const ToggleCarry veiled = nexus::toggleCarry(m.phase(), m.look(), m.animates());
            CHECK(veiled.windowOpacity == 0);
            CHECK(veiled.frame == (ToggleLook{1, 1}));
            const ToggleLook look = m.revealed(10 + kFrame);
            CHECK(nexus::toggleCarry(m.phase(), look, m.animates()) == (ToggleCarry{1, {1, 1}}));
        }
    }
}

// Windows and Linux: the hotkey's hide falls in the frame with the window whole, and its last frame, as the window goes
// off the screen, is drawn empty with the window transparent: nothing of it to show again.
void inTheFrameTheHotkeysHideEndsEmpty() {
    ToggleMotion m;
    m.show(true, false, 10, kShipped);
    m.revealed(10);
    for (double t = 10; m.moving(); t += kFrame) m.frame(t);
    CHECK(m.hide(true, true, 20, kShipped));
    bool ended = false;
    double alpha = 1;
    for (double t = 20 + kFrame; m.moving(); t += kFrame) {
        const auto f = m.frame(t);
        const ToggleCarry c = nexus::toggleCarry(m.phase(), f.look, m.animates());
        if (!f.orderOut) CHECK(c.frame == f.look);
        CHECK(f.look.alpha <= alpha);
        alpha = f.look.alpha;
        if (f.orderOut) {
            ended = true;
            CHECK(c.windowOpacity == 0);
            CHECK(c.frame == (ToggleLook{0, 1}));   // nothing seen, laid out whole for the next show
        } else {
            CHECK(c.windowOpacity == 1);
            CHECK(c.frame.alpha > 0);
        }
    }
    CHECK(ended);
}

int main() {
    theHotkeysShowZoomsAndFadesIn();
    theFirstFrameIsNexussOwnAndStartsAtThePress();
    theHotkeysHideZoomsAndFadesOutAndEnds();
    nothingButTheHotkeyAnimates();
    launchShowsNothing();
    aPressMidwayGoesOnFromTheLookItHas();
    aHideBeforeTheFirstFrameIsAtOnce();
    theTimingIsLive();
    theLooks();
    inTheFrameTheHotkeysShowRisesFromNothing();
    inTheFrameOtherShowsAreWholeAtOnce();
    inTheFrameTheHotkeysHideEndsEmpty();
    if (failures) {
        std::fprintf(stderr, "toggle_motion_unit: %d failures\n", failures);
        return 1;
    }
    std::puts("toggle_motion_unit: 12 cases passed");
    return 0;
}
