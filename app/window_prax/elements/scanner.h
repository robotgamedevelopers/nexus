// The knight rider bar: the state cursor of a session, on its own line under the last text (v1.0.80 src/view.cpp
// :806-875, :1327-1385, :5905-6240). At work it is a strip of lamps, one an agent, that the head sweeps and that cool
// behind it; stopped, one steady grey cell; broken, a red one; and hollow while the window does not know.
//
// The strips' state is app/window/scanner_strip.h: one a session, kept by the window (Frame::scanner_strips) whichever
// shows, and while no bar is in the tree. Nothing moves under the system's reduced motion. The game gives it
// (scripts/views/window_scanner.star):
//
//   session, look ("none", "grey", "pulse", "red", "outline"), agents, nudges (one more at each nudge), still
//   others: [{"session", "look", "agents"}], the sessions not showing: their strips keep their own time
//   battery_idle_seconds: while the machine saves power, how long after the last key or press it still moves; 0 always
//   room, the row's width; share_percent and person_max_percent of it
//   cell_width, cell_height, radius, gap, outline_width                       px
//   off, on (#rrggbb): a dark cell and a lit lamp; broken {"l", "c", "h"}, OKLCH
//   core (how near white the head burns, 0 to 1), dim (an unlit lamp's part of `on`), peak (its light on a display with
//   headroom), glow_radius, glow_strength; rest_glow_radius, rest_glow_strength, those of a cell at rest
//   curve [[time, place], ...], motion ("ease", "linear"), seconds, spread, decay, count_hold, pause, ease, fade,
//   pulse_floor, nudge_peak, nudge_seconds, nudge_dark_seconds                (scanner_strip.h ScannerStyle)
//   badge {"prefix", "fill", "radius", "padding_x", "padding_y", and a label's role, tone and ink}: "+12", the agents
//   beyond the lamps that fit
//   and where the row sits (place.h)
#pragma once

#include "element.h"

#include "app/window/scanner_strip.h"

namespace nexus::app::window_prax {

// The bar as the transcript stands it on the line of its last text.
class ScannerBar : public Element {
public:
    struct Shown {
        sync::CursorLook look = sync::CursorLook::None;
        bool above = false;   // too wide for the person's bubbles beside it: they go on the lines above
    };
    // What declare() draws in this round, asked before it: where the bar stands depends on it.
    virtual Shown take(Frame& f) = 0;
    // The row the last declare() made; kPrLayoutNodeNone when it drew nothing.
    virtual PrLayoutNode row() const = 0;
    // The bar's own clock: the seconds since its AI began working, or since the restart after a nudge. What pulses with
    // the bar (the prompt's caret, a goal's outline) takes its time from here (v1: src/view.cpp scannerClock).
    virtual double clock(const Frame& f) const = 0;
};

std::unique_ptr<Element> make_scanner();

}  // namespace nexus::app::window_prax
