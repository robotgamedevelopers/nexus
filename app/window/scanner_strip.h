// The knight rider bar's state (roadmap rows 4.6, 4.11): one strip a session, kept whichever session or tab shows, so a
// session shown again has its light where it would be had it never been left. Carried from v1.0.80: src/view.h Scanner,
// scannerKey and nudgeScanner; src/view.cpp :5920-6225, all of the strip but its drawing. Pure: time is an argument, and
// a frame is lights and places, no colour and no node (app/window_prax/elements/scanner.cpp draws it).
//
// Every number is the game's (scripts/views/window_scanner.star scanner_style); the defaults here are v1.0.80's shipped
// ones, for a style that leaves one out.
#pragma once

#include "scanner_glow.h"
#include "session_cursor.h"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::window {

struct ScannerStyle {
    MotionCurve curve{{0, 0}, {0.5, 1}, {1, 0}};
    Motion motion = Motion::Ease;
    double seconds = 1.5;           // one sweep
    double spread = 0.55;           // the head's width, in lamp spacings
    double decay = 0.35;            // the afterglow's time to fall to 1/e
    double count_hold = 0.25;       // a change of the agents working shows once it has held this long
    double pause = 0.1;             // a strip that stops keeps its lamps this long before it closes up
    double ease = 1.0 / 30;         // the time constant of its opening and closing
    double fade = 0.17;             // a strip that stops goes dark in this long
    double pulse_floor = 0.12;      // one lamp's light at the curve's 0
    double nudge_peak = 1;
    double nudge_seconds = 0.3;
    double nudge_dark_seconds = 0.055;
    float share_percent = 66.666667f;       // of the row's width, the badge within it
    float person_max_percent = 50;          // of the row's width, the person's bubbles beside it
};

// Where the strip stands, in px.
struct ScannerRoom {
    float width = 0;                // the row
    float cell = 0, gap = 0;        // a lamp and the space after it
    std::function<float(unsigned overflow)> badge;  // the width of the "+N" badge; none: 0
};

struct ScannerLampLight {
    std::uint8_t level = 0;         // its light, 0 to 255
    std::uint8_t lit = 0;           // how much a lamp it is, 0 (the stopped cell's grey) to 255
};

struct ScannerFrame {
    sync::CursorLook look = sync::CursorLook::None;
    std::vector<ScannerLampLight> lamps;    // Pulse and Grey: the strip's; none for Red, Outline (one cell) and None
    float spread = 0;               // the lamps' spacing, from 0 (all on the first) to 1
    unsigned overflow = 0;          // the agents beyond the lamps drawn, for the badge; 0: no badge
    bool above = false;             // the strip is too wide for the person's bubbles to stand beside it
    bool animating = false;         // frames must go on
};

class ScannerStrips {
public:
    // A session's strip: its id with this bit set. A tab with no session is its own id (v1's scannerKey).
    static constexpr std::uint64_t kSession = std::uint64_t(1) << 63;
    static std::uint64_t session_key(std::uint64_t session_id) { return session_id | kSession; }

    // The strip that shows, at `now`, and its frame. `still`: no motion (reduced motion, or the idle animation is off).
    ScannerFrame show(std::uint64_t key, sync::CursorLook look, unsigned agents, double now, bool still,
                      const ScannerStyle& style, const ScannerRoom& room);
    // A strip that does not show: only when its AI starts and stops working is kept, and its count. Whether frames must
    // go on for it.
    bool follow(std::uint64_t key, sync::CursorLook look, unsigned agents, double now, const ScannerStyle& style);
    // The nudge: the strip flashes, goes dark, and sweeps from the left again.
    void nudge(std::uint64_t key, double now);
    // Seconds since this AI began working, or since the restart after the last nudge, running on when it stops: the clock
    // of the working light, which the prompt's caret goes by half a cycle off (v1.0.80: src/view.cpp scannerClock). `now`
    // while it has no strip.
    double clock(std::uint64_t key, double now) const;
    // The page of a new session becomes the session's: its strip goes on with nothing restarted.
    void adopt(std::uint64_t from, std::uint64_t to);
    // The time a strip's sweep is at: the seconds since its AI began working, or since the restart after the last nudge,
    // running on when it stops (v1: src/view.cpp scannerClock). For no strip, `now`.
    double clock(std::uint64_t key, double now, bool still, const ScannerStyle& style) const;
    // Strips of keys not in `live` are dropped.
    void keep(const std::set<std::uint64_t>& live);

    std::size_t size() const noexcept { return strips_.size(); }

private:
    struct Strip {
        unsigned count = 1;
        bool busy = false;
        double changed = -100, started = 0, time = 0;
        double nudged = -100;
        double rest = 0;                // from a nudge to the sweep's restart, as last drawn
        float spread = 0;
        ScannerSpans spans;
        ScannerCount held;
    };
    std::map<std::uint64_t, Strip> strips_;
};

// The strip's width budget and what of it the count fits (v1's two passes: the badge's width depends on its number).
ScannerFit fit_scanner(unsigned count, bool busy, const ScannerStyle& style, const ScannerRoom& room);

}  // namespace nexus::app::window
