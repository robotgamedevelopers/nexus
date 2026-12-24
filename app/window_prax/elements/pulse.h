// The fill of what is selected: a tab, a row of a picker.
//
//   color, opacity, energy, pulse, flash, period, flash_seconds
#pragma once

#include "element.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace nexus::app::window_prax {

// A fill that breathes and flashes as v1's selected tab does (src/view.cpp highlight, the SDR branch): its alpha is
// opacity * (1 + energy * (pulse * sin(2 pi t / period) + flash * exp(-age / flash_seconds))), at most 1, where age is
// the time since the tab was selected.
struct PulseSpec {
    PrColor color{};
    double opacity = 1, energy = 0, pulse = 0, flash = 0, period = 1, flash_seconds = 1;

    bool read(Reader& r, const JsonValue& node, const std::string& at) {
        std::optional<PrColor> ink;
        std::optional<double> o, e, p, f, t, s;
        if (!r.color(node, "color", ink, at) || !r.number(node, "opacity", 0, 1, o, at) ||
            !r.number(node, "energy", 0, 100, e, at) || !r.number(node, "pulse", -10, 10, p, at) ||
            !r.number(node, "flash", -10, 10, f, at) || !r.number(node, "period", 0.001, 3600, t, at) ||
            !r.number(node, "flash_seconds", 0.001, 3600, s, at)) {
            return false;
        }
        if (!ink || !o || !e || !p || !f || !t || !s) {
            return r.fail(at + " needs color, opacity, energy, pulse, flash, period and flash_seconds");
        }
        *this = PulseSpec{*ink, *o, *e, *p, *f, *t, *s};
        return true;
    }

    PrColor at(double now, double since) const {
        PrColor fill = color;
        const double age = std::max(0.0, now - since);
        const double phase = now * 6.283185307179586 / period;
        fill.a = static_cast<float>(std::clamp(
            opacity * (1.0 + energy * (pulse * std::sin(phase) + flash * std::exp(-age / flash_seconds))), 0.0, 1.0));
        return fill;
    }
};

}  // namespace nexus::app::window_prax
