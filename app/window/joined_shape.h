// Two shapes that meet are one shape, with every edge rounded: the outline of an anchor (a tab's highlight) and the panel
// that drops from it, drawn as one filled shape. The gap between them is bridged, every outer corner is rounded, and every
// inner corner, where an edge of one meets an edge of the other, is a concave fillet curving out into the wider one's edge.
// Carried from v1.0.80 src/joined_shape.h, its arithmetic kept. Pure geometry: app/window_prax/elements/drop_menu.cpp
// turns the outline into a path.
//
// Each side is decided on its own:
//   - the panel wider on a side: the anchor's edge runs down into a fillet that curves out along the panel's top, and
//     the panel's top corner on that side is rounded;
//   - the anchor wider on a side: the anchor's bottom corner on that side is rounded, and its bottom edge runs in to a
//     fillet that curves down into the panel's side;
//   - the two edges within `min_step` of each other: one straight edge, at the panel's.
// A fillet and the corner beside it share the step between the edges: when the step is smaller than both radii together
// they shrink in proportion. Every radius is held to what the edges beside it have room for.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "session_menu.h"

namespace nexus::app::window {

struct JoinStyle {
    float anchor_radius = 8;     // the anchor's outer corners (a tab's selected_radius)
    float panel_radius = 10;     // the panel's outer corners (account_menu radius)
    float join_radius = 10;      // the fillet where an edge of one meets an edge of the other (account_menu join_radius)
    float min_step = 1;          // edges closer than this are one straight edge
};

struct JoinPoint {
    float x = 0, y = 0;
};

// One piece of the outline, from the end of the piece before it (or `start`) to `to`: a straight line, or a quarter
// circle whose tangents meet at `corner` (a convex corner or a concave fillet alike).
struct JoinSegment {
    bool curve = false;
    JoinPoint corner;
    JoinPoint to;
};

struct JoinedOutline {
    JoinPoint start;
    std::vector<JoinSegment> segments;   // clockwise (y down), closed back to `start`
    // The radii each side ended with, after the room each had: for tests and for the rows inside the panel.
    float left_join = 0, right_join = 0;   // the fillets, 0 where the edges run straight
    float top_left = 0, top_right = 0;     // the panel's top corners (0 where the anchor runs straight into it)
};

namespace joined_detail {

// The radius of the corner beside a step and of its fillet, shared out of the step's width in proportion.
inline void share(float step, float& corner, float& fillet) {
    const float want = corner + fillet;
    if (want > step && want > 0) {
        const float s = step / want;
        corner *= s;
        fillet *= s;
    }
}

}  // namespace joined_detail

// The outline of `anchor` (above) and `panel` (below it, at or below the anchor's bottom) as one shape. The anchor's
// bottom is carried down to the panel's top, so the gap between them is filled.
inline JoinedOutline joined_outline(MenuBox anchor, const MenuBox& panel, const JoinStyle& style) {
    using joined_detail::share;
    JoinedOutline out;
    const float y0 = std::max(panel.top, anchor.top);   // where the two meet
    anchor.bottom = y0;
    const float step = std::max(style.min_step, 0.0f);
    if (std::abs(anchor.left - panel.left) < step) anchor.left = panel.left;
    if (std::abs(anchor.right - panel.right) < step) anchor.right = panel.right;
    const float aw = anchor.width(), ah = anchor.height(), ph = panel.height(), pw = panel.width();
    // The anchor's top corners: no more than half its width, and leaving it some edge.
    const float ra = std::clamp(style.anchor_radius, 0.0f, std::min(aw / 2, ah));
    const float rp = std::clamp(style.panel_radius, 0.0f, std::min(pw / 2, ph / 2));
    const float jr = std::max(style.join_radius, 0.0f);

    // Each side's step: positive where the panel stands out past the anchor.
    const float dl = anchor.left - panel.left;
    const float dr = panel.right - anchor.right;
    // The corner and fillet of each side. Panel wider: the panel's top corner and a fillet rising up the anchor's side
    // (room: the anchor's side under its top corner). Anchor wider: the anchor's bottom corner and a fillet falling down
    // the panel's side (room: the panel's side above its bottom corner).
    const auto side = [&](float d, float& corner, float& fillet) {
        if (d > 0) {
            corner = rp;
            fillet = std::min(jr, std::max(ah - ra, 0.0f));
            share(d, corner, fillet);
        } else if (d < 0) {
            corner = std::min(style.anchor_radius, std::max(ah - ra, 0.0f));
            fillet = std::min(jr, std::max(ph - rp, 0.0f));
            share(-d, corner, fillet);
        } else {
            corner = fillet = 0;
        }
    };
    float cl = 0, fl = 0, cr = 0, fr = 0;
    side(dl, cl, fl);
    side(dr, cr, fr);
    out.left_join = fl;
    out.right_join = fr;
    out.top_left = dl > 0 ? cl : 0;
    out.top_right = dr > 0 ? cr : 0;

    auto& s = out.segments;
    const auto line = [&](float x, float y) { s.push_back({false, {}, {x, y}}); };
    const auto arc = [&](float cx, float cy, float x, float y) { s.push_back({true, {cx, cy}, {x, y}}); };

    // The anchor's top, from its top left corner's end, clockwise.
    out.start = {anchor.left + ra, anchor.top};
    line(anchor.right - ra, anchor.top);
    arc(anchor.right, anchor.top, anchor.right, anchor.top + ra);
    // The right side, down to the panel's right edge.
    if (dr > 0) {
        line(anchor.right, y0 - fr);
        arc(anchor.right, y0, anchor.right + fr, y0);           // fillet, out along the panel's top
        line(panel.right - cr, y0);
        arc(panel.right, y0, panel.right, y0 + cr);             // the panel's top right corner
    } else if (dr < 0) {
        line(anchor.right, y0 - cr);
        arc(anchor.right, y0, anchor.right - cr, y0);           // the anchor's bottom right corner
        line(panel.right + fr, y0);
        arc(panel.right, y0, panel.right, y0 + fr);             // fillet, down the panel's side
    }
    // The panel's bottom.
    line(panel.right, panel.bottom - rp);
    arc(panel.right, panel.bottom, panel.right - rp, panel.bottom);
    line(panel.left + rp, panel.bottom);
    arc(panel.left, panel.bottom, panel.left, panel.bottom - rp);
    // The left side, up to the anchor's left edge.
    if (dl > 0) {
        line(panel.left, y0 + cl);
        arc(panel.left, y0, panel.left + cl, y0);               // the panel's top left corner
        line(anchor.left - fl, y0);
        arc(anchor.left, y0, anchor.left, y0 - fl);             // fillet, up the anchor's side
    } else if (dl < 0) {
        line(panel.left, y0 + fl);
        arc(panel.left, y0, panel.left - fl, y0);               // fillet, out along the anchor's bottom
        line(anchor.left + cl, y0);
        arc(anchor.left, y0, anchor.left, y0 - cl);             // the anchor's bottom left corner
    }
    line(anchor.left, anchor.top + ra);
    arc(anchor.left, anchor.top, anchor.left + ra, anchor.top);
    return out;
}

// The outline flattened to a polygon, each quarter circle cut into `steps` straight pieces (for tests and hit tests).
inline std::vector<JoinPoint> flatten(const JoinedOutline& o, int steps = 16) {
    std::vector<JoinPoint> out{o.start};
    JoinPoint at = o.start;
    for (const auto& seg : o.segments) {
        if (!seg.curve) {
            out.push_back(seg.to);
        } else {
            // A quarter circle from `at` to `to` whose tangents meet at `corner`: its centre is the corner's opposite.
            const JoinPoint c{at.x + seg.to.x - seg.corner.x, at.y + seg.to.y - seg.corner.y};
            for (int i = 1; i <= steps; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(steps) * 1.5707963f;
                // From the centre: (at - c) turning toward (to - c).
                out.push_back({c.x + (at.x - c.x) * std::cos(t) + (seg.to.x - c.x) * std::sin(t),
                               c.y + (at.y - c.y) * std::cos(t) + (seg.to.y - c.y) * std::sin(t)});
            }
        }
        at = seg.to;
    }
    return out;
}

// Whether `p` is inside the flattened outline (even-odd; the outline never crosses itself).
inline bool joined_contains(const std::vector<JoinPoint>& poly, JoinPoint p) {
    bool in = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const auto& a = poly[i];
        const auto& b = poly[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

}  // namespace nexus::app::window
