#include "scanner_strip.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::window {

using sync::CursorLook;

ScannerFit fit_scanner(unsigned count, bool busy, const ScannerStyle& style, const ScannerRoom& room) {
    ScannerFit fit = scannerFit(count, room.width, room.cell, room.gap, style.share_percent, 0.0f, style.person_max_percent);
    if (busy && fit.clipped && count > fit.lamps) {
        for (int pass = 0; pass < 2; ++pass) {
            const unsigned over = count > fit.lamps ? count - fit.lamps : 0;
            const ScannerFit next = scannerFit(count, room.width, room.cell, room.gap, style.share_percent,
                                               over != 0 && room.badge ? room.badge(over) : 0.0f, style.person_max_percent);
            const bool same = next.lamps == fit.lamps && next.above == fit.above;
            fit = next;
            if (same) break;
        }
    }
    return fit;
}

void ScannerStrips::nudge(std::uint64_t key, double now) {
    const auto found = strips_.find(key);
    if (found == strips_.end()) return;
    found->second.nudged = now;
    found->second.spans.clear();    // the sweep's cycles count again from the nudge
}

double ScannerStrips::clock(std::uint64_t key, double now) const {
    const auto found = strips_.find(key);
    if (found == strips_.end()) return now;
    const Strip& strip = found->second;
    return now - ScannerNudge{0, strip.rest, 0}.origin(strip.started, strip.nudged, now);
}

void ScannerStrips::adopt(std::uint64_t from, std::uint64_t to) {
    if (from == to || strips_.count(to) != 0) return;
    const auto page = strips_.find(from);
    if (page == strips_.end()) return;
    strips_.emplace(to, std::move(page->second));
    strips_.erase(from);
}

void ScannerStrips::keep(const std::set<std::uint64_t>& live) {
    for (auto it = strips_.begin(); it != strips_.end();) it = live.count(it->first) != 0 ? std::next(it) : strips_.erase(it);
}

bool ScannerStrips::follow(std::uint64_t key, CursorLook away, unsigned agents, double now, const ScannerStyle& style) {
    // As the showing strip, which these looks move: working, stopped, unknown. A look that draws no strip (none) is not
    // working either: a strip that pulsed settles, never left glowing. Red keeps the strip as it was.
    if (away == CursorLook::None) {
        const auto kept = strips_.find(key);
        if (kept == strips_.end() || !kept->second.busy) return false;
        away = CursorLook::Grey;
    }
    if (away != CursorLook::Pulse && away != CursorLook::Grey && away != CursorLook::Outline) return false;
    const bool working = away == CursorLook::Pulse;
    const auto [entry, fresh] = strips_.try_emplace(key);
    auto& other = entry->second;
    bool waiting = false;
    // Its count waits out the same hold as the showing strip's, so a strip shown again draws the count that held.
    const unsigned heard = working ? std::max(1u, agents) : 1u;
    if (working && (fresh || !other.busy)) other.held.reset(heard, now);
    if (working) {
        other.count = other.held.hear(heard, now, style.count_hold);
        waiting = other.held.waiting();
    }
    if (fresh || away == CursorLook::Outline || working != other.busy) {
        if (working && (fresh || !other.busy)) {
            other.started = now;
            other.spans.clear();
        }
        other.changed = working ? now : -100;
        other.busy = working;
        other.spread = working ? 1.0f : 0.0f;
        if (!working) other.count = 1;
    }
    other.time = now;
    return waiting;
}

double ScannerStrips::clock(std::uint64_t key, double now, bool still, const ScannerStyle& style) const {
    const auto found = strips_.find(key);
    if (found == strips_.end()) return now;
    const ScannerNudge nudge{style.nudge_peak, still ? 0 : style.nudge_seconds, still ? 0 : style.nudge_dark_seconds};
    return now - nudge.origin(found->second.started, found->second.nudged, now);
}

ScannerFrame ScannerStrips::show(std::uint64_t key, CursorLook look, unsigned agents, double now, bool still,
                                 const ScannerStyle& style, const ScannerRoom& room) {
    ScannerFrame frame;
    frame.look = look;
    const bool busy = look == CursorLook::Pulse, outline = look == CursorLook::Outline;
    frame.animating = busy && !still;
    const auto [entry, fresh] = strips_.try_emplace(key);
    auto& strip = entry->second;
    if (outline) {
        // Nothing of a pulse carries over: one steady cell, and whatever shows after it starts afresh.
        strip.count = 1;
        strip.spread = 0;
        strip.busy = false;
        strip.changed = -100;
        strip.time = now;
        strip.spans.clear();
    }
    if (!busy && look != CursorLook::Grey && !outline) return frame;    // red is a cell of its own, none is nothing

    // The agents working, as the strip draws them: starting to work shows the count at once, and a change of it only once
    // it has held.
    const unsigned heard = busy ? std::max(1u, agents) : 1u;
    if (busy && (fresh || !strip.busy)) strip.held.reset(heard, now);
    const unsigned count = busy ? strip.held.hear(heard, now, style.count_hold) : 1u;
    frame.animating |= busy && strip.held.waiting();
    if (fresh && !outline) {
        strip.count = count;
        strip.spread = 1;
        strip.busy = busy;
        strip.started = now;
        strip.changed = busy ? now : -100;
        strip.time = now;
    }
    if (busy != strip.busy || (busy && count != strip.count)) {
        // A lamp comes and goes whole: a count that changes while working moves no lamp. Only starting to work spreads
        // the strip out from the cursor.
        if (busy && !strip.busy) {
            strip.started = now;
            strip.spread = count > strip.count ? float(strip.count - 1) / float(count - 1) : 1;
            strip.spans.clear();
        }
        strip.changed = now;
        strip.busy = busy;
        if (busy) strip.count = count;
        strip.time = now;
    }
    const double elapsed = now - strip.changed;
    const float goal = busy || (!still && elapsed < style.pause) ? 1.f : 0.f;
    const float dt = float(std::max(0.0, now - strip.time));
    strip.time = now;
    strip.spread += float((goal - strip.spread) * (-std::expm1(-dt / float(style.ease))));
    if (still || std::abs(strip.spread - goal) < 0.008f) strip.spread = goal;
    if (!busy && strip.spread == 0) strip.count = 1;
    frame.animating |= !still && (strip.spread != goal || (!busy && elapsed < style.pause + style.fade));

    const ScannerFit fit = fit_scanner(strip.count, busy, style, room);
    const unsigned lamps = fit.lamps;
    frame.above = fit.above;
    frame.spread = strip.spread;
    if (outline) return frame;
    if (busy && count > lamps) frame.overflow = count - lamps;

    // The sweep's time: since this AI began working, or since the restart after the last nudge. From the nudge to the
    // restart the strip is the nudge's: its flash fading to dark, then dark. A still strip draws neither.
    const double until = busy ? now : strip.changed;
    const ScannerNudge nudge{style.nudge_peak, still ? 0 : style.nudge_seconds, still ? 0 : style.nudge_dark_seconds};
    strip.rest = nudge.seconds + nudge.dark;
    const double since_nudge = now - strip.nudged;
    const bool nudging = strip.nudged <= now && nudge.holds(since_nudge);
    const double running = std::max(0.0, until - nudge.origin(strip.started, strip.nudged, until));
    frame.animating |= nudging;
    const double cycle = still ? 0.25 : running / style.seconds;
    const double phase = cycle - std::floor(cycle);
    // A lamp added or removed mid-cycle changes what the head crosses from the next cycle on. The afterglow reaches back
    // at most decay * ln 510 seconds: the spans of those cycles are kept.
    const double reach = style.decay * std::log(2.0 * 255) / style.seconds;
    if (still) strip.spans.clear();
    spanFromNextCycle(strip.spans, std::int64_t(std::floor(cycle)), lamps, std::int64_t(std::ceil(reach)) + 1);
    const ScannerSweep sweep{&style.curve, style.seconds, style.spread, still ? 0.0 : style.decay, lamps, &strip.spans,
                             style.motion};
    const PipPulse pulse{&style.curve, style.seconds, style.pulse_floor, style.motion};
    // One lamp crossed is the pulse in place; on the strip's other lamps, the head's edge.
    const unsigned span = still ? lamps : sweep.span(running);
    const double head = still ? (lamps - 1) * sampleCurve(style.curve, phase, style.motion) : sweep.head(running);
    const double activity = busy ? 1.0 : (still ? 0.0 : std::clamp(1.0 - elapsed / style.fade, 0.0, 1.0));
    const auto lights = span == 1 || still ? std::vector<double>{} : sweep.lights(running);
    frame.lamps.reserve(lamps);
    for (unsigned i = 0; i < lamps; ++i) {
        const double distance = (i - head) / style.spread;
        const double edge = std::exp(-0.5 * distance * distance);
        const double light = span == 1 ? (still ? 1.0 : pulse.light(running)) * edge : lights.empty() ? edge : lights[i];
        // The nudge is the knight rider on every cell it lands on, the stopped one too: it lights the lamp for its flash
        // and dark, and the grey comes back when they end.
        frame.lamps.push_back({std::uint8_t(std::lround((nudging ? nudge.light(since_nudge) : light) * 255)),
                               std::uint8_t(std::lround((nudging ? 1.0 : activity) * 255))});
    }
    return frame;
}

}  // namespace nexus::app::window
