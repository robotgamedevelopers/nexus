#include "card.h"

#include "app/window/scanner_glow.h"

#include "pr/color_space.h"
#include "pr/kit_box.h"
#include "pr/kit_input.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace nexus::app::window_prax {

namespace {

namespace w = nexus::app::window;

constexpr std::pair<std::string_view, w::Motion> kMotions[] = {{"ease", w::Motion::Ease}, {"linear", w::Motion::Linear}};

// v1.0.80 src/view.cpp kModalOutlineLevel: above all a card holds.
constexpr std::int32_t kOutlineLevel = 1000;

struct Outline {
    float width = 0.0f;
    PrColor ink{};
    bool still = false;
    double battery_idle_seconds = 0;    // Frame::idle_animation
    w::MotionCurve curve;
    w::Motion motion = w::Motion::Ease;
    double seconds = 1.5, floor = 0.0, dim = 0.0, peak = 1.0;

    bool read(Reader& r, const JsonValue& node, const std::string& at) {
        std::optional<float> wide;
        std::optional<PrColor> color;
        std::optional<bool> held;
        std::optional<w::Motion> moves;
        std::optional<double> cycle, low, dark, bright, battery;
        if (!r.length(node, "width", wide, at) || !r.color(node, "ink", color, at) || !r.flag(node, "still", held, at) ||
            !r.choice(node, "motion", kMotions, moves, at) || !r.number(node, "seconds", 0.001, 3600, cycle, at) ||
            !r.number(node, "floor", 0, 1, low, at) || !r.number(node, "dim", 0, 1, dark, at) ||
            !r.number(node, "peak", 1, 100, bright, at) ||
            !r.number(node, "battery_idle_seconds", 0, 3600, battery, at)) {
            return false;
        }
        if (!wide || !color || !cycle || !low || !dark || !bright) {
            return r.fail(at + " needs width, ink, seconds, floor, dim and peak");
        }
        const auto* list = Reader::field(node, "curve");
        const auto* points = list != nullptr ? list->as_array() : nullptr;
        if (points != nullptr && points->size() <= 64) {
            for (const auto& point : *points) {
                const auto* pair = point.as_array();
                const auto number = [](const JsonValue& v) -> double {
                    if (const auto* d = std::get_if<double>(&v.data)) return *d;
                    if (const auto* i = std::get_if<std::int64_t>(&v.data)) return static_cast<double>(*i);
                    return -1.0;
                };
                const double time = pair != nullptr && pair->size() == 2 ? number((*pair)[0]) : -1.0;
                const double place = time >= 0 ? number((*pair)[1]) : -1.0;
                if (!(time >= 0 && time <= 1 && place >= 0 && place <= 1) || (!curve.empty() && time <= curve.back().first)) {
                    curve.clear();
                    break;
                }
                curve.emplace_back(time, place);
            }
        }
        if (curve.size() < 2) return r.fail(at + ".curve needs two points or more, [time, place], each 0 to 1, in time's order");
        width = *wide;
        ink = *color;
        still = held.value_or(false);
        battery_idle_seconds = battery.value_or(0);
        motion = moves.value_or(w::Motion::Ease);
        seconds = *cycle;
        floor = *low;
        dim = *dark;
        peak = *bright;
        return true;
    }

    // v1's scannerLamp at full activity: the ink's own light, times a gain that goes from `dim` to `peak` as its square.
    PrColor at(double now, bool moving, float headroom) const {
        const w::PipPulse pulse{&curve, seconds, floor, motion};
        const auto level = static_cast<double>(std::lround((moving ? pulse.opposite(now) : 1.0) * 255)) / 255.0;
        const double bright = std::clamp(static_cast<double>(headroom), 1.0, peak);
        const double gain = std::lerp(dim, std::round(bright * 64.0) / 64.0, level * level);
        const auto lit = [&](float c) {
            return static_cast<float>(prColorTransferEncodeDouble(
                PrColorTransfer_Srgb, prColorTransferDecodeDouble(PrColorTransfer_Srgb, c) * gain));
        };
        return PrColor{lit(ink.r), lit(ink.g), lit(ink.b), 1.0f};
    }
};

struct Dim {
    PrColor color{};
    float top = 0.0f;
};

class Card final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        std::optional<bool> modal, pressable;
        if (!r.flag(node, "modal", modal, where) || !r.flag(node, "pressable", pressable, where) ||
            !r.length(node, "width", next_.width, where) || !r.length(node, "margin", next_.margin, where) ||
            !r.length(node, "padding_x", next_.padding_x, where) || !r.length(node, "padding_y", next_.padding_y, where) ||
            !r.length(node, "gap", next_.gap, where) || !r.color(node, "fill", next_.fill, where) ||
            !r.length(node, "radius", next_.radius, where) || !r.number(node, "extend_x", 0, 100, next_.extend_x, where) ||
            !r.number(node, "extend_y", 0, 100, next_.extend_y, where) ||
            !r.length(node, "max_height", next_.max_height, where) || !r.length(node, "clear_top", next_.clear_top, where)) {
            return false;
        }
        next_.modal = modal.value_or(true);
        next_.pressable = pressable.value_or(false);
        if (const auto* dim = Reader::field(node, "dim")) {
            std::optional<PrColor> color;
            std::optional<float> top;
            if (!r.color(*dim, "color", color, where + ".dim") || !r.length(*dim, "top", top, where + ".dim")) return false;
            if (!color) return r.fail(where + ".dim has no color");
            next_.dim = Dim{*color, top.value_or(0.0f)};
        }
        if (const auto* outline = Reader::field(node, "outline")) {
            next_.outline.emplace();
            if (!next_.outline->read(r, *outline, where + ".outline")) return false;
        }
        return r.children(node, next_.children, where);
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        (void)parent;   // whatever holds it, it stands in the window's own middle
        const PrLayoutNode over = prUiOverlay(f.ui);
        if (spec_.dim) {
            // Black over the page, from the strip's bottom down: it takes no pointer itself (event() decides that).
            const PrLayoutNode shade = fixed(f, over, "dim", 0.0f, spec_.dim->top, f.width, f.height - spec_.dim->top, false);
            f.restyle_decoration(shade, [&](PrLayoutDecorationStyle& d) { d.background = prColor16FromColor(spec_.dim->color); });
        }
        const PrLayoutNode layer = fixed(f, over, "layer", 0.0f, 0.0f, f.width, f.height, true);

        PrKitBoxStyle style{};
        style.direction = PrKitDirection_Column;
        style.align = PrKitAlign_Stretch;
        if (spec_.gap) style.gap = *spec_.gap;
        const float x = spec_.padding_x.value_or(0.0f), y = spec_.padding_y.value_or(0.0f);
        style.padding.left = style.padding.right = x;
        style.padding.top = style.padding.bottom = y;
        card_ = prKitBox(f.kit, layer, PrKitBox{.key = ui_key(), .disabled = false}, style);
        const float most = std::max(0.0f, f.width - 2 * spec_.margin.value_or(0.0f));
        f.restyle(card_, [&](PrLayoutStyle& record) {
            auto box = prLayoutBoxStyleRecord(f.tree, record.groups[PrLayoutGroup_Box]);
            box.boxSizing = PrLayoutBoxSizing_BorderBox;
            box.position = PrLayoutPosition_Relative;   // the outline's containing block
            box.zIndexed = 1;
            if (spec_.width) box.width = prLayoutLengthPx(std::min(*spec_.width, most));
            box.maxWidth = prLayoutLengthPx(most);
            if (spec_.max_height) box.maxHeight = prLayoutLengthPx(*spec_.max_height);
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
            auto flex = prLayoutFlexStyleRecord(f.tree, record.groups[PrLayoutGroup_Flex]);
            flex.shrink = 0;
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
            auto d = prLayoutDecorationStyleRecord(f.tree, record.groups[PrLayoutGroup_Decoration]);
            if (spec_.fill) d.background = prColor16FromColor(*spec_.fill);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(spec_.radius.value_or(0.0f));
            record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &d);
            // The layer takes no pointer, and its card does.
            auto colors = prLayoutColorStyleRecord(f.tree, record.groups[PrLayoutGroup_Color]);
            colors.pointerEvents = PrLayoutPointerEvents_Auto;
            record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &colors);
        });
        f.remember(given_key(), card_);
        const PrLayoutNode face = spec_.extend_x || spec_.extend_y ? reach(f) : card_;
        for (Element* child : spec_.children) f.declare(*child, card_);
        moving_ = spec_.outline && spec_.outline->width > 0 && !spec_.outline->still &&
                  f.idle_animation(spec_.outline->battery_idle_seconds);
        if (spec_.outline && spec_.outline->width > 0) ring(f, face);
    }

    bool event(Frame& f, const PrAppEvent& e) override {
        switch (e.kind) {
            case PrAppEventKind_PointerDown: {
                const bool on = f.over(card_, e.pointer.position);
                if (on && !spec_.pressable) return false;   // what it holds takes it
                if (!on && !spec_.modal) return shaded(e.pointer.position.y);
                if (!on && e.pointer.position.y < spec_.clear_top.value_or(0.0f)) return false;
                if (e.pointer.button == 0) {
                    f.emit(std::string("{\"kind\":\"") + (on ? "card_pressed" : "card_outside") + "\",\"card\":" +
                           jl::json_escape(given_key()) + "}");
                }
                return true;
            }
            case PrAppEventKind_Scroll:
                return (spec_.modal || shaded(e.scroll.position.y)) && !f.over(card_, e.scroll.position);
            default:
                return false;
        }
    }

    engine::KeyHolder key_part() const override { return engine::KeyHolder::Card; }
    bool keys_open(const Frame&) const override { return spec_.modal; }

    bool wants_frame(double) const override { return moving_; }

private:
    struct Spec {
        bool modal = true, pressable = false;
        std::optional<float> width, margin, padding_x, padding_y, gap, radius, extend_x, extend_y, max_height, clear_top;
        std::optional<PrColor> fill;
        std::optional<Dim> dim;
        std::optional<Outline> outline;
        std::vector<Element*> children;
    };

    PrUiKey part(std::string_view name) const { return prHashString(view_of(name), ui_key()); }
    bool shaded(float y) const { return spec_.dim && y >= spec_.dim->top; }

    // v1's centreOverWholeWindow and fixedLayer: a box at a place in the window, its child in its middle.
    PrLayoutNode fixed(Frame& f, PrLayoutNode parent, std::string_view name, float x, float y, float width, float height,
                       bool centre) const {
        auto box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Flex;
        box.position = PrLayoutPosition_Fixed;
        box.inset[PrRectSide_Left] = prLayoutLengthPx(x);
        box.inset[PrRectSide_Top] = prLayoutLengthPx(y);
        box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
        box.width = prLayoutLengthPx(std::max(0.0f, width));
        box.height = prLayoutLengthPx(std::max(0.0f, height));
        auto flex = prLayoutFlexStyleDefault();
        flex.direction = PrLayoutFlexDirection_Column;
        if (centre) {
            flex.alignItems = PrLayoutAlignment_Center;
            flex.justifyContent = PrLayoutAlignment_Center;
        }
        auto colors = prLayoutColorStyleDefault();
        colors.pointerEvents = PrLayoutPointerEvents_None;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &colors);
        return prUiElement(f.ui, parent, part(name), prLayoutStyleIntern(f.tree, &record), 0);
    }

    // v1's SelectorBackground: the card's face, under what it holds and past its box.
    PrLayoutNode reach(Frame& f) const {
        auto box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Absolute;
        box.zIndexed = 1;
        box.inset[PrRectSide_Top] = box.inset[PrRectSide_Bottom] = prLayoutLengthPercent(-spec_.extend_y.value_or(0.0f));
        box.inset[PrRectSide_Left] = box.inset[PrRectSide_Right] = prLayoutLengthPercent(-spec_.extend_x.value_or(0.0f));
        auto d = prLayoutDecorationStyleDefault();
        if (spec_.fill) d.background = prColor16FromColor(*spec_.fill);
        for (auto& corner : d.radii) corner = prLayoutLengthPx(spec_.radius.value_or(0.0f));
        auto effect = prLayoutEffectStyleDefault();
        effect.zIndex = -1;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &d);
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
        const PrLayoutNode node = prUiElement(f.ui, card_, part("face"), prLayoutStyleIntern(f.tree, &record), 0);
        f.remember(given_key() + "/face", node);
        return node;
    }

    // v1's modalOutline: a box of its own over the whole card, so that nothing the card holds covers it.
    void ring(Frame& f, PrLayoutNode face) const {
        const Outline& o = *spec_.outline;
        auto box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Absolute;
        for (auto& side : box.inset) side = prLayoutLengthPx(0.0f);
        box.zIndexed = 1;
        auto d = prLayoutDecorationStyleDefault();
        for (auto& corner : d.radii) corner = prLayoutLengthPx(spec_.radius.value_or(0.0f));
        d.outlineStyle = PrDrawBorderStyle_Solid;
        d.outlineColor = prColor16FromColor(o.at(f.time_s, moving_, prUiDisplay(f.ui).headroom));
        d.outlineWidth = prLayoutUnitFromPx(o.width);
        d.outlineOffset = -d.outlineWidth;
        auto colors = prLayoutColorStyleDefault();
        colors.pointerEvents = PrLayoutPointerEvents_None;
        auto effect = prLayoutEffectStyleDefault();
        effect.zIndex = kOutlineLevel;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &d);
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &colors);
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
        const PrLayoutNode node = prUiElement(f.ui, face, part("outline"), prLayoutStyleIntern(f.tree, &record), 0);
        f.remember(given_key() + "/outline", node);
    }

    Spec spec_, next_;
    PrLayoutNode card_ = kPrLayoutNodeNone;
    bool moving_ = false;
};

class SecretField final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        if (!r.length(node, "height", next_.height, where) || !r.color(node, "fill", next_.fill, where) ||
            !r.length(node, "margin_top", next_.margin_top, where)) {
            return false;
        }
        if (const auto* border = Reader::field(node, "border")) {
            if (!r.length(*border, "width", next_.border_width, where + ".border") ||
                !r.color(*border, "color", next_.border_color, where + ".border")) {
                return false;
            }
        }
        return next_.height ? true : r.fail(where + " has no height");
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        PrKitTextField field{};
        field.key = ui_key();
        field.text = view_of(f.facts().secret_text());      // the dialog's own bytes, borrowed for the round
        field.inputKind = PrAppTextInputKind_Password;      // masked, and kept out of the clipboard, by Prax
        node_ = prKitTextField(f.kit, parent, field, PrKitFieldStyle{.size = PrKitControlSize_Lg, .mono = false, .bare = false});
        const float height = *spec_.height;
        PrKitPlace place{};
        place.width = prKitPercent(100);
        place.height = prKitPx(height);
        place.margin.top = spec_.margin_top.value_or(0.0f);
        place.align = PrKitAlign_Stretch;
        prKitPlace(f.kit, node_, place);
        f.restyle_decoration(node_, [&](PrLayoutDecorationStyle& d) {
            if (spec_.fill) d.background = prColor16FromColor(*spec_.fill);
            for (int side = 0; side < PrRectSide_Count; ++side) {
                if (spec_.border_color) d.borderColor[side] = prColor16FromColor(*spec_.border_color);
                d.borderStyle[side] = PrDrawBorderStyle_Solid;
            }
            d.outlineWidth = prLayoutUnitFromPx(0);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(height / 2);
        });
        f.restyle_box(node_, [&](PrLayoutBoxStyle& box) {
            for (auto& b : box.border) b = prLayoutUnitFromPx(spec_.border_width.value_or(0.0f));
            box.padding[PrRectSide_Left] = box.padding[PrRectSide_Right] = prLayoutLengthPx(height / 2);
        });
        // The masked dots in the pill's middle.
        if (const PrLayoutNode value = prLayoutNodeFirstChild(f.tree, node_); value != kPrLayoutNodeNone) {
            f.restyle(value, [&](PrLayoutStyle& record) {
                auto font = prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
                font.textAlign = font.textAlignLast = PrLayoutTextAlign_Center;
                record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &font);
            });
        }
        f.remember(given_key(), node_);
        if (prUiFocus(f.ui) != node_) prUiSetFocus(f.ui, node_);
        PrStringView changed{};
        if (prKitTextChanged(f.kit, node_, &changed)) {
            // Straight into the dialog, whose buffer is wiped; one it refuses (too long) leaves the field as it was.
            (void)f.edits().set_secret(std::string_view(changed.data, changed.size));
        }
    }

    // Prax's field drops line ends, tabs and every other control character from what it is given. A value with one in it
    // is refused whole, as the dialog refuses it (app/window/secret_dialog.h insert_text): never one that is not what was
    // pasted. A line end at its end is dropped.
    bool event(Frame& f, const PrAppEvent& e) override {
        if ((e.kind != PrAppEventKind_Text && e.kind != PrAppEventKind_Paste) || !f.has_keyboard(node_)) return false;
        std::string_view text(e.input.text.data, e.input.text.size);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
        return std::any_of(text.begin(), text.end(), [](char c) {
            const auto u = static_cast<unsigned char>(c);
            return u < 0x20 || u == 0x7F;
        });
    }

    engine::KeyHolder key_part() const override { return engine::KeyHolder::Secret; }
    bool keys_open(const Frame&) const override { return true; }

    // Every key and text is the field's while it shows; the game has had its own first (Return, Escape).
    bool keyboard(const Frame& f, const PrAppEvent&) const override { return f.has_keyboard(node_); }

private:
    struct Spec {
        std::optional<float> height, margin_top, border_width;
        std::optional<PrColor> fill, border_color;
    };
    Spec spec_, next_;
    PrLayoutNode node_ = kPrLayoutNodeNone;
};

// A stored value: the same pill, eight dots in it, and the value itself only while the pill is pressed (v1.0.80
// src/view.cpp modalCard, "held"). The value is WindowFacts vault_text's; while it is pressed Prax has it as the label's text,
// as in v1, which is not wiped.
class SecretHeld final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        if (!r.length(node, "height", next_.height, where) || !r.color(node, "fill", next_.fill, where) ||
            !r.length(node, "margin_top", next_.margin_top, where)) {
            return false;
        }
        if (const auto* border = Reader::field(node, "border")) {
            if (!r.length(*border, "width", next_.border_width, where + ".border") ||
                !r.color(*border, "color", next_.border_color, where + ".border")) {
                return false;
            }
        }
        return next_.height ? true : r.fail(where + " has no height");
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        auto box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Flex;
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.overflowX = box.overflowY = PrLayoutOverflow_Hidden;
        auto flex = prLayoutFlexStyleDefault();
        flex.direction = PrLayoutFlexDirection_Column;
        flex.justifyContent = PrLayoutAlignment_Center;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
        node_ = prUiElement(f.ui, parent, ui_key(), prLayoutStyleIntern(f.tree, &record), PrUiFlag_Pressable);
        const float height = *spec_.height;
        PrKitPlace place{};
        place.width = prKitPercent(100);
        place.height = prKitPx(height);
        place.margin.top = spec_.margin_top.value_or(0.0f);
        place.align = PrKitAlign_Stretch;
        prKitPlace(f.kit, node_, place);
        f.restyle_decoration(node_, [&](PrLayoutDecorationStyle& d) {
            if (spec_.fill) d.background = prColor16FromColor(*spec_.fill);
            for (int side = 0; side < PrRectSide_Count; ++side) {
                if (spec_.border_color) d.borderColor[side] = prColor16FromColor(*spec_.border_color);
                d.borderStyle[side] = PrDrawBorderStyle_Solid;
            }
            d.outlineWidth = prLayoutUnitFromPx(0);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(height / 2);
        });
        f.restyle_box(node_, [&](PrLayoutBoxStyle& box) {
            for (auto& b : box.border) b = prLayoutUnitFromPx(spec_.border_width.value_or(0.0f));
            box.padding[PrRectSide_Left] = box.padding[PrRectSide_Right] = prLayoutLengthPx(height / 2);
        });
        pressed_ = prUiIsPressed(f.ui, node_, 0);
        PrKitTextStyle style{};
        style.role = PrKitTextRole_Body;
        style.tone = PrKitTone_Primary;
        style.align = PrKitTextAlign_Center;
        style.wrap = PrKitWrap_Clip;
        const std::string_view shown = pressed_ ? f.facts().vault_text() : std::string_view("\u2022\u2022\u2022\u2022\u2022\u2022\u2022\u2022");
        (void)prKitLabel(f.kit, node_, PrKitLabel{.key = prHashString(view_of("value"), ui_key()), .text = view_of(shown)}, style);
        f.remember(given_key(), node_);     // its box, never what it shows
    }

    bool wants_frame(double) const override { return pressed_; }

private:
    struct Spec {
        std::optional<float> height, margin_top, border_width;
        std::optional<PrColor> fill, border_color;
    };
    Spec spec_, next_;
    PrLayoutNode node_ = kPrLayoutNodeNone;
    bool pressed_ = false;
};

}  // namespace

std::unique_ptr<Element> make_card() { return std::make_unique<Card>(); }
std::unique_ptr<Element> make_secret_field() { return std::make_unique<SecretField>(); }
std::unique_ptr<Element> make_secret_held() { return std::make_unique<SecretHeld>(); }

}  // namespace nexus::app::window_prax
