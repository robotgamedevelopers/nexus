// The fill of what is selected: a tab, a row of a picker.
//
//   color, opacity, energy, pulse, flash, period, flash_seconds, battery_idle_seconds, hdr_floor, hdr_pulse, hdr_flash
#pragma once

#include "element.h"

#include "pr/color_space.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace nexus::app::window_prax {

// A fill that breathes and flashes as v1's selected tab does (src/view.cpp highlight). On a display that shows nothing
// brighter than white its alpha is
// opacity * (1 + energy * (pulse * sin(2 pi t / period) + flash * exp(-age / flash_seconds))), at most 1, where age is
// the time since the tab was selected. On a brighter one its alpha is `opacity` and its light is raised, by
// energy * (hdr_floor + hdr_pulse * cos(2 pi t / period) + hdr_flash * exp(-age / flash_seconds)).
struct PulseSpec {
    PrColor color{};
    double opacity = 1, energy = 0, pulse = 0, flash = 0, period = 1, flash_seconds = 1;
    double battery_idle_seconds = 0;    // Frame::idle_animation
    double hdr_floor = 0, hdr_pulse = 0, hdr_flash = 0;

    bool read(Reader& r, const JsonValue& node, const std::string& at) {
        std::optional<PrColor> ink;
        std::optional<double> o, e, p, f, t, s, battery, hdr_o, hdr_p, hdr_f;
        if (!r.color(node, "color", ink, at) || !r.number(node, "opacity", 0, 1, o, at) ||
            !r.number(node, "energy", 0, 100, e, at) || !r.number(node, "pulse", -10, 10, p, at) ||
            !r.number(node, "flash", -10, 10, f, at) || !r.number(node, "period", 0.001, 3600, t, at) ||
            !r.number(node, "flash_seconds", 0.001, 3600, s, at) ||
            !r.number(node, "battery_idle_seconds", 0, 3600, battery, at) ||
            !r.number(node, "hdr_floor", -10, 10, hdr_o, at) || !r.number(node, "hdr_pulse", -10, 10, hdr_p, at) ||
            !r.number(node, "hdr_flash", -10, 10, hdr_f, at)) {
            return false;
        }
        if (!ink || !o || !e || !p || !f || !t || !s) {
            return r.fail(at + " needs color, opacity, energy, pulse, flash, period and flash_seconds");
        }
        *this = PulseSpec{*ink, *o, *e, *p, *f, *t, *s, battery.value_or(0),
                          hdr_o.value_or(0.0), hdr_p.value_or(0.0), hdr_f.value_or(0.0)};
        return true;
    }

    // The fill with nothing moving.
    PrColor still() const {
        PrColor fill = color;
        fill.a = static_cast<float>(opacity);
        return fill;
    }

    PrColor at(double now, double since, double headroom) const {
        PrColor fill = still();
        const double age = std::max(0.0, now - since);
        const double phase = now * 6.283185307179586 / period;
        if (headroom > 1.0) {
            const double lift = energy * (hdr_floor + hdr_pulse * std::cos(phase) + hdr_flash * std::exp(-age / flash_seconds));
            // In steps, so that the paint records made for it are few.
            const double gain = std::round(128 * (1 + lift * std::min(1.0, (headroom - 1) * 4))) / 128;
            const auto lit = [gain](float channel) {
                return static_cast<float>(prColorTransferEncodeDouble(
                    PrColorTransfer_Srgb, gain * prColorTransferDecodeDouble(PrColorTransfer_Srgb, channel)));
            };
            return {lit(fill.r), lit(fill.g), lit(fill.b), fill.a};
        }
        fill.a = static_cast<float>(std::clamp(
            opacity * (1.0 + energy * (pulse * std::sin(phase) + flash * std::exp(-age / flash_seconds))), 0.0, 1.0));
        return fill;
    }
};

}  // namespace nexus::app::window_prax
