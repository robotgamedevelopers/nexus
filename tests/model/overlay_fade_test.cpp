// Unit tests of nexus::OverlayFade and nexus::easeInEaseOut (src/overlay_fade.h): the overlay's fade on Windows, and of
// nexus::overlayFrame (src/overlay.h): where the overlay goes on a display. Time is an argument, in seconds; no window,
// no real time, no OS.

#include "overlay.h"
#include "overlay_fade.h"

#include <cmath>
#include <cstdio>

namespace {

using nexus::FadePhase;
using nexus::OverlayFade;
using nexus::ScreenRect;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

bool near(double a, double b, double within = 1e-4) {
    return std::fabs(a - b) <= within;
}

// The curve: fixed at its ends, symmetric about its middle, rising everywhere, and Core Animation's values inside.
void curveIsCoreAnimationsEaseInEaseOut() {
    CHECK(nexus::easeInEaseOut(0) == 0.0f);
    CHECK(nexus::easeInEaseOut(1) == 1.0f);
    CHECK(nexus::easeInEaseOut(-3) == 0.0f);
    CHECK(nexus::easeInEaseOut(7) == 1.0f);
    CHECK(nexus::easeInEaseOut(std::nan("")) == 0.0f);
    CHECK(near(nexus::easeInEaseOut(0.5), 0.5));
    for (int i = 1; i < 100; ++i) {
        const double t = i / 100.0;
        CHECK(near(nexus::easeInEaseOut(t) + nexus::easeInEaseOut(1 - t), 1.0));
        CHECK(nexus::easeInEaseOut(t) > nexus::easeInEaseOut(t - 0.01));
    }
    // Slow at the ends: the cubic Bezier (0.42, 0, 0.58, 1) at a quarter is about 0.129, at three quarters 0.871.
    CHECK(near(nexus::easeInEaseOut(0.25), 0.1291, 2e-3));
    CHECK(near(nexus::easeInEaseOut(0.75), 0.8709, 2e-3));
}

void startsHidden() {
    OverlayFade fade(0.2);
    CHECK(fade.phase() == FadePhase::Hidden);
    CHECK(!fade.fading());
    CHECK(fade.step(5) == 0.0f);
    CHECK(fade.phase() == FadePhase::Hidden);
}

// A fade in takes the whole duration, rising at each step, and ends shown at 1.
void fadeInTakesTheDuration() {
    OverlayFade fade(0.2);
    fade.fadeIn(10);
    CHECK(fade.phase() == FadePhase::In);
    CHECK(fade.step(10) == 0.0f);
    float last = 0;
    for (int i = 1; i < 20; ++i) {
        const float o = fade.step(10 + i * 0.01);
        CHECK(o > last);
        CHECK(fade.phase() == FadePhase::In);
        last = o;
    }
    CHECK(near(fade.progress(), 0.95));
    CHECK(fade.step(10.2) == 1.0f);
    CHECK(fade.phase() == FadePhase::Shown);
    CHECK(fade.step(11) == 1.0f);
}

// A fade out from shown takes the whole duration, falling, and ends hidden at 0.
void fadeOutTakesTheDuration() {
    OverlayFade fade(0.2);
    fade.fadeIn(0);
    fade.step(1);
    CHECK(fade.phase() == FadePhase::Shown);
    fade.fadeOut(2);
    CHECK(fade.phase() == FadePhase::Out);
    CHECK(fade.step(2) == 1.0f);
    CHECK(near(fade.step(2.1), 0.5));
    CHECK(fade.phase() == FadePhase::Out);
    CHECK(fade.step(2.2) == 0.0f);
    CHECK(fade.phase() == FadePhase::Hidden);
}

// A long frame does not overshoot: one step past the end lands on it.
void aLateFrameLandsOnTheEnd() {
    OverlayFade fade(0.2);
    fade.fadeIn(0);
    CHECK(fade.step(3) == 1.0f);
    CHECK(fade.phase() == FadePhase::Shown);
    fade.fadeOut(3);
    CHECK(fade.step(9) == 0.0f);
    CHECK(fade.phase() == FadePhase::Hidden);
}

// The hotkey during a fade out turns it round from where it is: no jump, and it takes as long to come back as it had
// gone.
void fadeOutTurnsRound() {
    OverlayFade fade(0.2);
    fade.fadeIn(0);
    fade.step(1);
    fade.fadeOut(1);
    const float at = fade.step(1.05);   // a quarter of the way out
    CHECK(near(fade.progress(), 0.75));
    fade.fadeIn(1.05);
    CHECK(fade.phase() == FadePhase::In);
    CHECK(fade.step(1.05) == at);
    CHECK(fade.step(1.09) > at);
    CHECK(fade.phase() == FadePhase::In);
    CHECK(fade.step(1.10) == 1.0f);
    CHECK(fade.phase() == FadePhase::Shown);
}

// A hide during a fade in turns it round the same way.
void fadeInTurnsRound() {
    OverlayFade fade(0.2);
    fade.fadeIn(0);
    fade.step(0.1);
    CHECK(near(fade.progress(), 0.5));
    fade.fadeOut(0.1);
    CHECK(fade.phase() == FadePhase::Out);
    CHECK(near(fade.step(0.15), nexus::easeInEaseOut(0.25)));
    CHECK(fade.step(0.2) == 0.0f);
    CHECK(fade.phase() == FadePhase::Hidden);
}

// A start in the direction already going changes nothing: a second hotkey's show does not restart a fade in.
void repeatedStartsChangeNothing() {
    OverlayFade fade(0.2);
    fade.fadeIn(0);
    fade.step(0.1);
    fade.fadeIn(0.1);
    CHECK(near(fade.progress(), 0.5));
    CHECK(fade.phase() == FadePhase::In);
    fade.step(1);
    fade.fadeIn(1);
    CHECK(fade.phase() == FadePhase::Shown);
    fade.fadeOut(1);
    fade.step(1.1);
    fade.fadeOut(1.1);
    CHECK(near(fade.progress(), 0.5));
    fade.step(2);
    fade.fadeOut(2);
    CHECK(fade.phase() == FadePhase::Hidden);
    CHECK(fade.step(3) == 0.0f);
}

// A clock that goes back is taken as standing still.
void timeNeverRunsBackwards() {
    OverlayFade fade(0.2);
    fade.fadeIn(5);
    fade.step(5.1);
    CHECK(near(fade.progress(), 0.5));
    fade.step(4);
    CHECK(near(fade.progress(), 0.5));
    fade.step(5.15);
    CHECK(near(fade.progress(), 0.75));
}

// hide() is the window hidden with no fade (before its first frame showed).
void hideIsAtOnce() {
    OverlayFade fade(0.2);
    fade.fadeIn(0);
    fade.step(0.05);
    fade.hide();
    CHECK(fade.phase() == FadePhase::Hidden);
    CHECK(fade.step(1) == 0.0f);
    fade.fadeIn(2);
    CHECK(fade.step(2) == 0.0f);
}

// No duration: each fade ends at its first step.
void zeroSecondsIsAtOnce() {
    OverlayFade fade(0);
    fade.fadeIn(1);
    CHECK(fade.step(1) == 1.0f);
    CHECK(fade.phase() == FadePhase::Shown);
    fade.fadeOut(1);
    CHECK(fade.step(1) == 0.0f);
    CHECK(fade.phase() == FadePhase::Hidden);
}

// The shipped duration.
void shippedDuration() {
    CHECK(nexus::kOverlayFadeSeconds == 0.2);
    OverlayFade fade;
    fade.fadeIn(0);
    fade.step(0.19);
    CHECK(fade.phase() == FadePhase::In);
    fade.step(0.2);
    CHECK(fade.phase() == FadePhase::Shown);
}

// The display's whole frame, the taskbar included, never its work area: a taskbar at the bottom, at the top, and a
// second display left of the first.
void overlayCoversTheWholeDisplay() {
    const ScreenRect monitor{0, 0, 1920, 1080};
    const ScreenRect bottomBar{0, 0, 1920, 1032};
    const ScreenRect topBar{0, 48, 1920, 1080};
    ScreenRect f = nexus::overlayFrame(monitor, bottomBar);
    CHECK(f.left == 0 && f.top == 0 && f.right == 1920 && f.bottom == 1080);
    f = nexus::overlayFrame(monitor, topBar);
    CHECK(f.left == 0 && f.top == 0 && f.right == 1920 && f.bottom == 1080);
    const ScreenRect left{-2560, -180, 0, 1260};
    const ScreenRect leftWork{-2560, -180, 0, 1212};
    f = nexus::overlayFrame(left, leftWork);
    CHECK(f.left == -2560 && f.top == -180 && f.right == 0 && f.bottom == 1260);
}

// A display that reports no frame: its work area; neither: empty, and the overlay is not moved.
void overlayFrameFallsBack() {
    const ScreenRect none{};
    const ScreenRect work{0, 0, 1920, 1032};
    ScreenRect f = nexus::overlayFrame(none, work);
    CHECK(f.left == 0 && f.top == 0 && f.right == 1920 && f.bottom == 1032);
    f = nexus::overlayFrame(ScreenRect{10, 10, 10, 500}, work);
    CHECK(f.bottom == 1032);
    CHECK(nexus::overlayFrame(none, none).empty());
}

} // namespace

int main() {
    curveIsCoreAnimationsEaseInEaseOut();
    startsHidden();
    fadeInTakesTheDuration();
    fadeOutTakesTheDuration();
    aLateFrameLandsOnTheEnd();
    fadeOutTurnsRound();
    fadeInTurnsRound();
    repeatedStartsChangeNothing();
    timeNeverRunsBackwards();
    hideIsAtOnce();
    zeroSecondsIsAtOnce();
    shippedDuration();
    overlayCoversTheWholeDisplay();
    overlayFrameFallsBack();
    if (failures != 0) {
        std::fprintf(stderr, "overlay_fade_test: %d failures\n", failures);
        return 1;
    }
    std::printf("overlay_fade_test: all passed\n");
    return 0;
}
