// The held bubble's dashed outline (v1.0.80 src/pending_dash.h, carried).
#pragma once

#include <algorithm>
#include <cmath>

namespace nexus::app::window {

// Per-bubble dashed rounded-rect geometry for the queued/held message outline. Snaps an integer number of
// dash+gap cycles to the stroked centerline perimeter P = 2(w + h) - (8 - 2*pi)*r so the contour start/close point at
// (left + r, top) never spawns a partial stub dash or pinch gap as the pattern marches through 64 steps.
struct DashPattern {
    bool draw = false;
    bool dashed = false;
    float width = 0;
    float inset = 0;
    float radius = 0;
    float perimeter = 0;
    float count = 0;
    float period = 0;
    float dash = 0;
    float gap = 0;
    float dash_offset = 0;
};

inline DashPattern pending_dash_pattern(float sizeX, float sizeY, float strokeWidth, float outerRadius,
    float dashUnits, float gapUnits, unsigned step) {
    DashPattern out{};
    if (!(strokeWidth > 0) || !(sizeX > strokeWidth) || !(sizeY > strokeWidth) || !(dashUnits > 0)) return out;
    const float inset = strokeWidth * 0.5f;
    const float w = sizeX - strokeWidth;
    const float h = sizeY - strokeWidth;
    const float r = std::clamp(outerRadius - inset, 0.f, 0.5f * std::min(w, h));
    constexpr float kPi = 3.14159265358979323846f;
    const float perimeter = 2.f * (w + h) - (8.f - 2.f * kPi) * r;
    if (!(perimeter > 0)) return out;

    out.draw = true;
    out.width = strokeWidth;
    out.inset = inset;
    out.radius = r;
    out.perimeter = perimeter;

    if (!(gapUnits > 0)) return out;
    const float dash0 = dashUnits * strokeWidth;
    const float gap0 = gapUnits * strokeWidth;
    const float nominalPeriod = dash0 + gap0;
    if (!(nominalPeriod > 0)) return out;

    const float count = std::max(1.f, std::round(perimeter / nominalPeriod));
    const float period = perimeter / count;
    const float dash = period * (dash0 / nominalPeriod);
    const float gap = period - dash;
    if (!(dash > 0) || !(gap > 0)) return out;

    out.dashed = true;
    out.count = count;
    out.period = period;
    out.dash = dash;
    out.gap = gap;
    out.dash_offset = -period * float(step % 64u) / 64.f;
    return out;
}

}  // namespace nexus::app::window
