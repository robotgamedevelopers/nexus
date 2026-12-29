// The active goal over a conversation: the goal's text alone, bold, inside an outline in the prompt caret's light that hugs
// it, centred across the conversation's area and fixed near its top. It takes no room and no pointer: the conversation
// scrolls under it. A part of the transcript's node, which knows its area.
//
// Carried from v1.0.80 src/view.cpp goalOverlay and goalFitted (:7086-7240), scannerLamp and lampGlow (:807-862).
//
//   "goal": {"text", "weight" (of the message's own text face, 1 to 1000), "ink", "fill", "radius", "padding", "outline_width",
//            "max_width_fraction", "max_height_fraction"   of the area; past the height its last line ends with "…"
//            "top"         px under where the panel's top is at rest
//            "rest"        what the panel at rest leaves above itself, when it fills its area to the strip's line
//            "lamp": {"ink", "still", "curve" [[time, place], ...], "motion" ("ease", "linear"), "seconds", "floor",
//                     "dim", "peak", "glow_radius", "glow_strength"}}
#pragma once

#include "element.h"

#include "app/window/scanner_glow.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace nexus::app::window_prax {

class GoalBox {
public:
    // The transcript node's "goal"; null for none.
    bool read(Reader& r, const JsonValue* node, const std::string& where);
    void commit() { spec_ = std::move(next_); }

    // Over `area`, the conversation's scroller, as last laid out: nothing before its first layout. `flush`: the panel
    // meets the strip's line in this round. `clock`: the time its light is at.
    void declare(Frame& f, PrLayoutNode parent, PrLayoutNode area, bool flush, double clock);

    bool wants_frame() const { return moving_; }
    std::uint64_t shapings() const { return shapings_; }

private:
    struct Lamp {
        PrColor ink{};
        bool still = false;
        double battery_idle_seconds = 0;    // Frame::idle_animation
        window::MotionCurve curve;
        window::Motion motion = window::Motion::Ease;
        double seconds = 1.5, floor = 0, dim = 0, peak = 1, glow_strength = 0;
        float glow_radius = 0;
    };
    struct Spec {
        std::string text;
        float weight = 700;
        std::optional<PrColor> ink, fill;
        float radius = 0, padding = 0, outline_width = 0, top = 0, rest = 0;
        double max_width = 1, max_height = 1;
        Lamp lamp;
    };
    // What the box shows of the goal, and its widest line: kept until the text, the face or the room changes.
    struct Fitted {
        std::string of, shown;
        PrTextFont* font = nullptr;
        float width = 0, line_height = 0, widest = 0;
        int lines = 0;
        std::uint64_t theme = 0;
    };
    const Fitted& fit(Frame& f, PrTextFont* font, float width, int lines, float line_height);

    // The message's text face at the goal's weight, made again when the theme or the weight changes.
    PrTextFont* face(Frame& f);

    struct FontFree { void operator()(PrTextFont* font) const { prTextFontRelease(font); } };
    struct LayoutFree { void operator()(PrTextLayout* layout) const { prTextLayoutDestroy(layout); } };
    std::optional<Spec> spec_, next_;
    std::unique_ptr<PrTextLayout, LayoutFree> layout_;
    std::unique_ptr<PrTextFont, FontFree> font_;
    float font_weight_ = 0;
    std::uint64_t font_theme_ = 0;
    std::optional<Fitted> fitted_;
    std::uint64_t shapings_ = 0;
    bool moving_ = false;
};

}  // namespace nexus::app::window_prax
