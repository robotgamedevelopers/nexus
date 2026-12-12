// A finger's drag as a pan (src/touch_pan.h), with no device: the events a window takes in place of a finger's, as
// Prax's UIKit backend makes them on iOS. Run through qemu's user mode like every Android test. Time is the test's own
// numbers; no clock, no files, no network.
//
// Each case is a run of TouchPan.tla's transitions (models/TouchPan.tla): tapPasses is Track's lift; dragPans Track's
// move past the slop (cancel, begin, change) and Pan's moves and still lift; flickCoasts Pan's lift into Coast and its
// frames to End; pressCatchesCoast the catch and the caught finger's events; whatDoesNotPan the passes (pans false, a
// mouse, a second finger, a key); cancelEnds Pan's cancel. The numbers (the decay's distance) are this test's alone.
//
// Usage: android_touch_pan_unit [CASE]   (no CASE: every case)

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "finger_scroll.h"
#include "touch_pan.h"

namespace {

using nexus::TouchPan;
using nexus::TouchPanPhase;

int failures = 0;

void expect(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

PrAppEvent finger(PrAppEventKind kind, float y, double t, uint32_t id = 2, PrAppPointerType type = PrAppPointerType_Touch) {
    PrAppEvent e{};
    e.kind = kind;
    e.time = t;
    e.pointer.id = id;
    e.pointer.type = type;
    e.pointer.position = PrVec2{400, y};
    return e;
}

std::string shown(const std::vector<PrAppEvent>& events) {
    std::string s;
    for (const PrAppEvent& e : events) {
        if (!s.empty()) s += ", ";
        char b[64];
        switch (e.kind) {
            case PrAppEventKind_PointerDown: s += "Down"; break;
            case PrAppEventKind_PointerMove: s += "Move"; break;
            case PrAppEventKind_PointerUp: s += "Up"; break;
            case PrAppEventKind_PointerCancel: s += "Cancel"; break;
            case PrAppEventKind_Scroll:
                std::snprintf(b, sizeof b, "Scroll(%d,%.1f)", int(e.scroll.phase), double(e.scroll.delta.y));
                s += b;
                break;
            default: s += "?"; break;
        }
    }
    return "[" + s + "]";
}

// Drives `pan` with one event, returning what the window takes.
std::vector<PrAppEvent> feed(TouchPan& pan, const PrAppEvent& e, bool pans = true) {
    std::vector<PrAppEvent> out;
    pan.event(e, pans, out);
    return out;
}

bool isScroll(const PrAppEvent& e, PrAppScrollPhase phase) {
    return e.kind == PrAppEventKind_Scroll && e.scroll.phase == phase && e.scroll.unit == PrAppScrollUnit_Pixel;
}

// A tap is a tap: a press that moves less than the slop passes as it came, down, moves and up.
void tunedPan() {
    auto flick = [](double speed, double window) {
        TouchPan pan;
        pan.tuning.touch_slop = 20;
        pan.tuning.fling_min_speed = speed;
        pan.tuning.velocity_window_seconds = window;
        feed(pan, finger(PrAppEventKind_PointerDown, 400, 0));
        feed(pan, finger(PrAppEventKind_PointerMove, 385, 0.01));
        expect(pan.phase() == TouchPanPhase::Track, "inside tuned slop");
        feed(pan, finger(PrAppEventKind_PointerMove, 380, 0.02));
        expect(pan.phase() == TouchPanPhase::Pan, "at tuned slop");
        feed(pan, finger(PrAppEventKind_PointerMove, 360, 0.04));
        feed(pan, finger(PrAppEventKind_PointerUp, 360, 0.04));
        return pan.coasting();
    };
    expect(flick(900, 0.1), "fast enough");
    expect(!flick(1100, 0.1), "too slow");
    expect(!flick(900, 0.01), "old sample outside window");
}

void tapPasses() {
    TouchPan pan;
    auto out = feed(pan, finger(PrAppEventKind_PointerDown, 500, 0));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerDown, "the press passes", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 504, 0.01));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerMove, "a move within the slop passes", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerUp, 504, 0.05));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerUp, "the lift passes", shown(out));
    expect(pan.phase() == TouchPanPhase::Idle, "idle after the tap", nexus::touchPanPhaseName(pan.phase()));
}

// Past the slop the pointer is cancelled before any scroll, and the drag scrolls 1:1, the content following the
// finger: down the screen is a negative delta, as UIKit's offset; the finger's moves are no pointer's.
void dragPans() {
    TouchPan pan;
    feed(pan, finger(PrAppEventKind_PointerDown, 500, 0));
    auto out = feed(pan, finger(PrAppEventKind_PointerMove, 520, 0.02));
    expect(out.size() == 3 && out[0].kind == PrAppEventKind_PointerCancel && isScroll(out[1], PrAppScrollPhase_Begin) &&
        isScroll(out[2], PrAppScrollPhase_Change) && out[2].scroll.delta.y == -20, "cancel, Begin, Change by -20",
        shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 560, 0.04));
    expect(out.size() == 1 && isScroll(out[0], PrAppScrollPhase_Change) && out[0].scroll.delta.y == -40,
        "1:1 under the finger", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 530, 0.06));
    expect(out.size() == 1 && out[0].scroll.delta.y == 30, "back up the screen, positive", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 530, 0.5));
    expect(out.empty(), "no move, no scroll", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerUp, 530, 0.6));
    expect(out.size() == 1 && isScroll(out[0], PrAppScrollPhase_End), "a still lift ends the pan, no coast", shown(out));
    expect(pan.phase() == TouchPanPhase::Idle, "idle", nexus::touchPanPhaseName(pan.phase()));
}

// Lifted at speed it coasts on: Momentum each frame, in the drag's direction, slowing by UIScrollView's rate, then End
// once slower than the rest speed; the distance is the decay's own.
void flickCoasts() {
    TouchPan pan;
    feed(pan, finger(PrAppEventKind_PointerDown, 800, 0));
    double t = 0;
    float y = 800;
    for (int i = 0; i < 6; ++i) {
        t += 0.01;
        y -= 20;   // 2000 px/s up the screen
        feed(pan, finger(PrAppEventKind_PointerMove, y, t));
    }
    auto out = feed(pan, finger(PrAppEventKind_PointerUp, y, t));
    expect(out.size() == 1 && isScroll(out[0], PrAppScrollPhase_End), "the drag's End", shown(out));
    expect(pan.coasting(), "coasting", nexus::touchPanPhaseName(pan.phase()));
    double gone = 0, last = 1e9;
    bool slowing = true, forward = true, ended = false;
    int frames = 0;
    for (double now = t + 1.0 / 60; frames < 2000 && !ended; now += 1.0 / 60, ++frames) {
        out.clear();
        pan.frame(now, out);
        for (const PrAppEvent& e : out) {
            if (isScroll(e, PrAppScrollPhase_Momentum)) {
                forward = forward && e.scroll.delta.y > 0;
                slowing = slowing && e.scroll.delta.y <= last + 1e-3;
                last = e.scroll.delta.y;
                gone += e.scroll.delta.y;
            } else if (isScroll(e, PrAppScrollPhase_End)) {
                ended = true;
            } else {
                expect(false, "only Momentum and End in a coast", shown(out));
            }
        }
    }
    expect(ended && pan.phase() == TouchPanPhase::Idle, "the coast ends");
    expect(forward && slowing, "on in the drag's direction, slowing");
    // v0 2000 px/s: it rests at kFlingMinSpeed after ln(50/2000)/k s, having gone (50 - 2000)/k px.
    const double k = 1000 * std::log(nexus::kFlingDecayPerMs);
    const double want = (nexus::kFlingMinSpeed - 2000) / k;
    expect(std::fabs(gone - want) < 1, "the decay's distance", std::to_string(gone) + ", wanted " + std::to_string(want));
}

// A finger on a coast stops it there (End) and is no press: its events are taken until it lifts.
void pressCatchesCoast() {
    TouchPan pan;
    feed(pan, finger(PrAppEventKind_PointerDown, 800, 0));
    feed(pan, finger(PrAppEventKind_PointerMove, 760, 0.01));
    feed(pan, finger(PrAppEventKind_PointerMove, 720, 0.02));
    feed(pan, finger(PrAppEventKind_PointerUp, 720, 0.02));
    std::vector<PrAppEvent> out;
    pan.frame(0.04, out);
    expect(pan.coasting(), "coasting");
    out = feed(pan, finger(PrAppEventKind_PointerDown, 300, 0.05, 3));
    expect(out.size() == 1 && isScroll(out[0], PrAppScrollPhase_End), "the press ends the coast, and is no press",
        shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 302, 0.06, 3));
    expect(out.empty(), "its move is taken", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerUp, 302, 0.07, 3));
    expect(out.empty(), "its lift is taken: no tap", shown(out));
    out.clear();
    pan.frame(0.1, out);
    expect(out.empty() && pan.phase() == TouchPanPhase::Idle, "nothing coasts on", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerDown, 300, 0.2, 4));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerDown, "the next press is a press", shown(out));
}

// Nothing pans where the window says a finger does not (the phone's list), nor a mouse or a pen, nor a second finger.
void whatDoesNotPan() {
    TouchPan pan;
    feed(pan, finger(PrAppEventKind_PointerDown, 500, 0), false);
    auto out = feed(pan, finger(PrAppEventKind_PointerMove, 600, 0.02), false);
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerMove, "pans false: the drag is the pointer's",
        shown(out));
    feed(pan, finger(PrAppEventKind_PointerUp, 600, 0.03), false);
    feed(pan, finger(PrAppEventKind_PointerDown, 500, 1, 0, PrAppPointerType_Mouse));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 600, 1.02, 0, PrAppPointerType_Mouse));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerMove, "a mouse's drag selects, as before",
        shown(out));
    feed(pan, finger(PrAppEventKind_PointerUp, 600, 1.03, 0, PrAppPointerType_Mouse));
    feed(pan, finger(PrAppEventKind_PointerDown, 500, 2, 2));
    out = feed(pan, finger(PrAppEventKind_PointerDown, 200, 2.01, 3));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerDown, "a second finger passes", shown(out));
    out = feed(pan, finger(PrAppEventKind_PointerMove, 300, 2.02, 3));
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_PointerMove, "and its moves", shown(out));
    PrAppEvent key{};
    key.kind = PrAppEventKind_KeyDown;
    out = feed(pan, key);
    expect(out.size() == 1 && out[0].kind == PrAppEventKind_KeyDown, "a key passes", shown(out));
}

// A drag cancelled by the system ends its pan, and coasts no further.
void cancelEnds() {
    TouchPan pan;
    feed(pan, finger(PrAppEventKind_PointerDown, 500, 0));
    feed(pan, finger(PrAppEventKind_PointerMove, 400, 0.01));
    auto out = feed(pan, finger(PrAppEventKind_PointerCancel, 380, 0.02));
    expect(out.size() == 1 && isScroll(out[0], PrAppScrollPhase_End), "End", shown(out));
    expect(pan.phase() == TouchPanPhase::Idle, "no coast after a cancel", nexus::touchPanPhaseName(pan.phase()));
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<const char*, std::function<void()>>> cases{
        {"tunedPan", tunedPan},
        {"tapPasses", tapPasses},
        {"dragPans", dragPans},
        {"flickCoasts", flickCoasts},
        {"pressCatchesCoast", pressCatchesCoast},
        {"whatDoesNotPan", whatDoesNotPan},
        {"cancelEnds", cancelEnds},
    };
    int ran = 0;
    for (const auto& [name, run] : cases) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        run();
        ++ran;
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    }
    if (ran == 0) {
        std::fprintf(stderr, "android_touch_pan_unit: no case named %s\n", argc > 1 ? argv[1] : "");
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
