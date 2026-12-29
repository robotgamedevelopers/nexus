#include "goal.h"

#include "bubble.h"

#include "pr/color_space.h"
#include "pr/layout_query.h"
#include "pr/layout_value.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

constexpr std::pair<std::string_view, window::Motion> kMotions[] = {{"ease", window::Motion::Ease},
                                                                    {"linear", window::Motion::Linear}};
// Over the conversation's bubbles (1), and under every layer of the window's overlay: a menu, a card, the help sheet.
constexpr int kGoalLevel = 2;

bool read_curve(Reader& r, const JsonValue& node, window::MotionCurve& out, const std::string& where) {
    const auto* list = Reader::field(node, "curve");
    const auto* points = list != nullptr ? list->as_array() : nullptr;
    const auto number = [](const JsonValue& v) {
        if (const auto* d = std::get_if<double>(&v.data)) return *d;
        if (const auto* i = std::get_if<std::int64_t>(&v.data)) return static_cast<double>(*i);
        return -1.0;
    };
    if (points != nullptr && points->size() <= 64) {
        for (const auto& point : *points) {
            const auto* pair = point.as_array();
            const double time = pair != nullptr && pair->size() == 2 ? number((*pair)[0]) : -1.0;
            const double place = time >= 0 ? number((*pair)[1]) : -1.0;
            if (!(time >= 0 && time <= 1 && place >= 0 && place <= 1) || (!out.empty() && time <= out.back().first)) {
                out.clear();
                break;
            }
            out.emplace_back(time, place);
        }
    }
    if (out.size() < 2) return r.fail(where + ".curve needs two points or more, [time, place], each 0 to 1, in time's order");
    return true;
}

}  // namespace

bool GoalBox::read(Reader& r, const JsonValue* node, const std::string& where) {
    next_.reset();
    if (node == nullptr) return true;
    if (node->as_object() == nullptr) return r.fail(where + " is not an object");
    Spec s;
    std::optional<float> radius, padding, outline, top, rest, glow;
    std::optional<double> weight, wide, high, seconds, floor, dim, peak, strength, battery;
    std::optional<PrColor> ink;
    std::optional<bool> still;
    std::optional<window::Motion> motion;
    const auto* lamp = Reader::field(*node, "lamp");
    if (lamp == nullptr || lamp->as_object() == nullptr) return r.fail(where + ".lamp is not an object");
    const std::string at = where + ".lamp";
    if (!r.text(*node, "text", s.text, where) || !r.number(*node, "weight", 1, 1000, weight, where) ||
        !r.color(*node, "ink", s.ink, where) || !r.color(*node, "fill", s.fill, where) ||
        !r.length(*node, "radius", radius, where) || !r.length(*node, "padding", padding, where) ||
        !r.length(*node, "outline_width", outline, where) || !r.length(*node, "top", top, where) ||
        !r.length(*node, "rest", rest, where) || !r.number(*node, "max_width_fraction", 0.05, 1, wide, where) ||
        !r.number(*node, "max_height_fraction", 0.05, 1, high, where) || !r.color(*lamp, "ink", ink, at) ||
        !r.flag(*lamp, "still", still, at) || !r.number(*lamp, "battery_idle_seconds", 0, 3600, battery, at) || !r.choice(*lamp, "motion", kMotions, motion, at) ||
        !r.number(*lamp, "seconds", 0.001, 3600, seconds, at) || !r.number(*lamp, "floor", 0, 1, floor, at) ||
        !r.number(*lamp, "dim", 0, 1, dim, at) || !r.number(*lamp, "peak", 1, 100, peak, at) ||
        !r.length(*lamp, "glow_radius", glow, at) || !r.number(*lamp, "glow_strength", 0, 1, strength, at) ||
        !read_curve(r, *lamp, s.lamp.curve, at)) {
        return false;
    }
    if (!ink || !seconds) return r.fail(at + " needs ink and seconds");
    s.weight = static_cast<float>(weight.value_or(700.0));
    s.radius = radius.value_or(0.0f);
    s.padding = padding.value_or(0.0f);
    s.outline_width = outline.value_or(0.0f);
    s.top = top.value_or(0.0f);
    s.rest = rest.value_or(0.0f);
    s.max_width = wide.value_or(1.0);
    s.max_height = high.value_or(1.0);
    s.lamp.ink = *ink;
    s.lamp.still = still.value_or(false);
    s.lamp.battery_idle_seconds = battery.value_or(0);
    s.lamp.motion = motion.value_or(window::Motion::Ease);
    s.lamp.seconds = *seconds;
    s.lamp.floor = floor.value_or(0.0);
    s.lamp.dim = dim.value_or(0.0);
    s.lamp.peak = peak.value_or(1.0);
    s.lamp.glow_radius = glow.value_or(0.0f);
    s.lamp.glow_strength = strength.value_or(0.0);
    if (!s.text.empty()) next_ = std::move(s);
    return true;
}

PrTextFont* GoalBox::face(Frame& f) {
    const PrTextFont* body = f.kit->fonts[PrKitTextRole_Body];
    if (font_ && font_weight_ == spec_->weight && font_theme_ == f.theme) return font_.get();
    if (body == nullptr) return nullptr;
    PrFontStyle style = prTextFontStyle(body);
    style.weight = spec_->weight;
    PrTextFontDesc desc{};
    desc.set = f.kit->theme.fonts;
    desc.families = &f.kit->theme.ui;
    desc.familyCount = 1;
    desc.style = style;
    desc.locale = prTextFontLocale(body);
    font_.reset(prTextFontCreate(&desc));
    font_weight_ = spec_->weight;
    font_theme_ = f.theme;
    fitted_.reset();
    return font_.get();
}

// The goal whole when it wraps to at most `lines` lines, else the longest start of it that, ended with "…", does.
const GoalBox::Fitted& GoalBox::fit(Frame& f, PrTextFont* font, float width, int lines, float line_height) {
    const std::string& goal = spec_->text;
    if (fitted_ && fitted_->of == goal && fitted_->font == font && fitted_->width == width && fitted_->lines == lines &&
        fitted_->line_height == line_height && fitted_->theme == f.theme) {
        return *fitted_;
    }
    Fitted out{goal, goal, font, width, line_height, width, lines, f.theme};
    if (f.shaper == nullptr || font == nullptr) return fitted_.emplace(std::move(out));
    if (!layout_) layout_.reset(prTextLayoutCreate());
    const auto fits = [&](std::string_view text) {
        PrTextLayoutDesc desc{};
        desc.text = view_of(text);
        desc.font = font;
        desc.shaper = f.shaper;
        desc.width = width;
        desc.lineHeight = line_height;
        prTextLayoutSet(layout_.get(), &desc);
        ++shapings_;
        return prTextLayoutLineCount(layout_.get()) <= static_cast<std::uint32_t>(lines);
    };
    if (!fits(goal)) {
        const auto cut = [&](std::size_t at) {
            std::string start = goal.substr(0, at);
            while (!start.empty() && (start.back() == ' ' || start.back() == '\n' || start.back() == '\t')) start.pop_back();
            return start + "\xE2\x80\xA6";
        };
        std::vector<std::size_t> starts;   // where each character after the first begins
        for (std::size_t i = 1; i < goal.size(); ++i) {
            if ((static_cast<unsigned char>(goal[i]) & 0xC0) != 0x80) starts.push_back(i);
        }
        std::size_t lo = 0, hi = starts.size();
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (fits(cut(starts[mid]))) lo = mid + 1;
            else hi = mid;
        }
        out.shown = lo == 0 ? "\xE2\x80\xA6" : cut(starts[lo - 1]);
        (void)fits(out.shown);
    }
    out.widest = 0;
    for (std::uint32_t i = 0; i < prTextLayoutLineCount(layout_.get()); ++i) {
        out.widest = std::max(out.widest, prTextLayoutLine(layout_.get(), i).width);
    }
    return fitted_.emplace(std::move(out));
}

void GoalBox::declare(Frame& f, PrLayoutNode parent, PrLayoutNode area, bool flush, double clock) {
    moving_ = false;
    if (!spec_) {
        fitted_.reset();
        return;
    }
    const Spec& s = *spec_;
    // Reading the extent runs the frame another round when it changes, so the goal follows the area within the frame.
    PrVec2 extent{};
    if (!prUiExtent(f.ui, area, PrUiAxisFlag_Both, &extent) || extent.x <= 0 || extent.y <= 0) return;
    const PrRect at = f.bounds(area);
    const float edge = s.outline_width, inside = 2 * (edge + s.padding);
    const float max_width = extent.x * static_cast<float>(s.max_width), max_height = extent.y * static_cast<float>(s.max_height);
    const float line_height = f.kit->theme.types[PrKitTextRole_Body].lineHeight;
    PrTextFont* font = face(f);
    if (font == nullptr) return;
    const int lines = std::max(1, static_cast<int>(std::floor((max_height - inside) / line_height)));
    const Fitted& fitted = fit(f, font, std::max(1.0f, max_width - inside), lines, line_height);

    const auto untouched = [&](PrLayoutNode node) {
        f.restyle_color(node, [](PrLayoutColorStyle& c) { c.pointerEvents = PrLayoutPointerEvents_None; });
    };
    BoxStyles layer;
    layer.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    layer.box.display = PrLayoutDisplay_Flex;
    layer.box.position = PrLayoutPosition_Fixed;
    layer.box.zIndexed = 1;
    layer.level = kGoalLevel;
    layer.box.inset[PrRectSide_Left] = prLayoutLengthPx(at.left);
    // One place whether the panel is at rest or meets the strip's line, so it never jumps as the conversation grows.
    layer.box.inset[PrRectSide_Top] = prLayoutLengthPx(at.top + (flush ? s.rest : 0.0f) + s.top);
    layer.box.inset[PrRectSide_Right] = layer.box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
    layer.box.width = prLayoutLengthPx(extent.x);
    layer.flex.direction = PrLayoutFlexDirection_Row;
    layer.flex.justifyContent = PrLayoutAlignment_Center;
    layer.flex.alignItems = PrLayoutAlignment_FlexStart;
    const PrLayoutNode over = layer.declare(f, parent, key_of("active-goal"));
    untouched(over);

    // Its light, the caret's: brightness goes with the square of it.
    moving_ = !s.lamp.still && f.idle_animation(s.lamp.battery_idle_seconds);
    const window::PipPulse pulse{&s.lamp.curve, s.lamp.seconds, s.lamp.floor, s.lamp.motion};
    const double light = static_cast<double>(std::lround((moving_ ? pulse.opposite(clock) : 1.0) * 255)) / 255.0;
    const double peak =
        static_cast<double>(std::lround(std::clamp(static_cast<double>(prUiDisplay(f.ui).headroom), 1.0, s.lamp.peak) * 64)) / 64.0;
    const double gain = std::lerp(s.lamp.dim, peak, light * light);
    const auto lit = [&](float c) {
        return static_cast<float>(prColorTransferEncodeDouble(
            PrColorTransfer_Srgb, prColorTransferDecodeDouble(PrColorTransfer_Srgb, c) * gain));
    };
    const PrColor body{lit(s.lamp.ink.r), lit(s.lamp.ink.g), lit(s.lamp.ink.b), 1.0f};

    BoxStyles box;
    box.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    box.box.display = PrLayoutDisplay_Block;
    box.box.minWidth = prLayoutLengthPx(0);
    // As wide as its widest line, so the outline hugs the text where it wraps too; a pixel to spare, so the line the
    // measure fitted fits the layout.
    box.box.width = prLayoutLengthPx(std::min(max_width, std::ceil(fitted.widest) + 1 + inside));
    box.box.maxWidth = prLayoutLengthPx(max_width);
    box.box.maxHeight = prLayoutLengthPx(max_height);
    box.box.overflowX = box.box.overflowY = PrLayoutOverflow_Hidden;
    box.padding(s.padding, s.padding, s.padding, s.padding);
    if (s.fill) box.fill(*s.fill);
    for (int side = 0; side < PrRectSide_Count; ++side) {
        box.box.border[side] = prLayoutUnitFromPx(edge);
        box.decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
        box.decoration.borderColor[side] = prColor16FromColor(body);
    }
    box.round(s.radius);
    PrLayoutShadow glow[2]{};
    const double alpha = std::round(std::clamp(s.lamp.glow_strength * light * light, 0.0, 1.0) * 64) / 64;
    if (alpha > 0 && s.lamp.glow_radius > 0) {
        const auto faded = [&](double part) {
            PrColor c = body;
            c.a = static_cast<float>(alpha * part);
            return prColor16FromColor(c);
        };
        glow[0].blur = s.lamp.glow_radius * 0.45f;
        glow[0].color = faded(0.7);
        glow[1].blur = s.lamp.glow_radius * 1.1f;
        glow[1].color = faded(0.55);
        box.decoration.shadows = prLayoutShadowIntern(f.tree, glow, 2);
    }
    box.flex.shrink = 1;
    const PrLayoutNode hugged = box.declare(f, over);
    untouched(hugged);

    PrKitTextStyle style{};
    style.role = PrKitTextRole_Body;
    style.wrap = PrKitWrap_Wrap;
    style.align = PrKitTextAlign_Center;
    style.preserve = true;
    const auto text = prKitLabel(f.kit, hugged, PrKitLabel{.key = 0, .text = view_of(fitted.shown)}, style);
    f.restyle(text, [&](PrLayoutStyle& record) {
        auto face = prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
        face.font = font;
        face.letterSpacing = 0;
        face.lineHeight = prLayoutLineHeightPx(line_height);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &face);
    });
    if (s.ink) f.set_ink(text, *s.ink);
    untouched(text);   // a kit label takes the pointer unless told not to, whatever holds it
    f.remember("active-goal", hugged, fitted.shown);
}

}  // namespace nexus::app::window_prax
