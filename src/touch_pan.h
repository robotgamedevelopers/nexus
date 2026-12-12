// A finger's drag as a pan, for a touch screen whose system gives a finger only as pointer events (Android): the same
// Scroll events Prax's UIKit backend makes of a finger's drag on iOS (pr/app_window.h PrAppOutput::touchPans, on the
// fork's nexus-uikit-touch branches), so that one shared code takes a finger's pan on both, and a tablet and a phone
// scroll alike whatever their system (AGENTS.md, "Phones and tablets"): the transcript, the Dashboard's scroller
// (scroll_glide.h pan), the pickers and help scroll under the finger; a finger's drag never selects (ChatSelection).
//
// The owner, 2026-12-02 and 12-03: "on finger, hold and drag should mimic the ipad safari drag"; "the touch and drag in
// the output window is scroll", "not select."
//
// The pan, as UIScrollView's pan recognizer makes it on iOS:
//   Idle    no finger, or fingers that do not pan (`pans` false, a mouse, a pen, a second finger).
//   Track   a finger is down and has moved less than kSlopPixels (finger_scroll.h): its pointer events pass as they
//           came, so a tap is a tap and a double tap quotes.
//   Pan     past the slop: its pointer is cancelled (PointerCancel), then Scroll Begin, and Change by how far the
//           finger moved since, 1:1 (down the screen, a negative delta: the content follows the finger); the finger's
//           moves are no pointer's.
//   Coast   lifted at speed: End, then Momentum each frame as the content coasts on with UIScrollView's deceleration
//           (finger_scroll.h kFlingDecayPerMs), until slower than kFlingMinSpeed; then End. Lifted slower: End, Idle.
// A finger that comes down on a coast stops it there (End) and is no press: its events are taken until it lifts.
// Nothing here knows the content's ends: what scrolls (the transcript, the Dashboard) bands and springs at its own.
//
// Pure: time is an argument, the events' own and the frame's (seconds); nothing here reads a clock. Its unit test is
// tests/window/test_touch_pan.cpp; models/TouchPan.tla is the machine, bound by its walk's traces (touch_pan_walk).
// The model: models/TouchPan.tla (phases, the caught finger, what the window takes), with its code traces checked by
// TouchPanTrace.tla (tests/model/touch_pan_walk.cpp) and reversed witnesses (models/witnesses/WTouchPan*.tla).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "pr/app_event.h"
#include "ui_settings.h"

namespace nexus {

enum class TouchPanPhase { Idle, Track, Pan, Coast };

const char* touchPanPhaseName(TouchPanPhase phase);

class TouchPan {
public:
    UiScroll tuning;
    // The window's event `e`, while a finger's drag pans or not (`pans`, View::touchPans()): the events the window
    // takes in its place go to `out`, in order (the event itself when the pan leaves it alone).
    void event(const PrAppEvent& e, bool pans, std::vector<PrAppEvent>& out);
    // Each frame, at `now`: a coast's Momentum, and its End once it slows to rest.
    void frame(double now, std::vector<PrAppEvent>& out);

    TouchPanPhase phase() const { return phase_; }
    // A coast is under way: the window wants frames.
    bool coasting() const { return phase_ == TouchPanPhase::Coast; }
    // The pointer the pan follows, or that a coast caught (whose events it takes), while there is one.
    bool holding() const { return phase_ == TouchPanPhase::Track || phase_ == TouchPanPhase::Pan || caught_; }

private:
    PrAppEvent scroll(PrAppScrollPhase phase, double delta, double time) const;
    double speedAt(double t) const;

    TouchPanPhase phase_ = TouchPanPhase::Idle;
    uint32_t pointer_ = 0;          // Track and Pan: the finger's pointer; with caught_, the finger that stopped a coast
    bool caught_ = false;
    double y0_ = 0;                 // Track: where the finger came down
    double y_ = 0;                  // Pan: where the finger last was
    PrVec2 at_{};                   // where the finger last was, for the Scroll events' position
    // Pan: the finger's last moves, for its speed at the lift: a ring of (t, y).
    std::array<double, 8> times_{}, ys_{};
    std::size_t samples_ = 0;
    // Coast: its speed when it began (px/s, the content's direction: up the screen is positive), when, and how far it
    // has gone as last reported.
    double v0_ = 0, start_ = 0, gone_ = 0;
};

} // namespace nexus
