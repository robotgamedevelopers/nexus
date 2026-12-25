#include "box.h"

#include "kit_names.h"
#include "place.h"

#include <array>
#include <utility>

namespace nexus::app::window_prax {

namespace {

struct Border {
    float width = 0.0f;
    PrColor color{};
};

struct Spec {
    PrKitBoxStyle box{};
    std::optional<PrKitBackground> background;
    std::optional<PrColor> fill;
    std::optional<float> radius;
    std::optional<int> level;
    std::array<std::optional<Border>, 4> borders;   // by PrRectSide
    std::vector<Element*> children;
};

constexpr std::pair<const char*, PrRectSide> kSides[] = {
    {"top", PrRectSide_Top}, {"right", PrRectSide_Right}, {"bottom", PrRectSide_Bottom}, {"left", PrRectSide_Left},
};

enum class Shape { Panel, Row, Column, Scroll, Layer };

class Box final : public Element {
public:
    explicit Box(Shape shape) : shape_(shape) {}

    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        std::optional<float> gap, padding, top, right, bottom, left;
        std::optional<PrKitAlign> align;
        std::optional<PrKitJustify> justify;
        std::optional<PrKitOverflow> overflow;
        std::optional<bool> wrap;
        std::optional<double> level;
        PlaceSpec place;
        if (!r.length(node, "gap", gap, where) || !r.length(node, "padding", padding, where) ||
            !r.length(node, "padding_top", top, where) || !r.length(node, "padding_right", right, where) ||
            !r.length(node, "padding_bottom", bottom, where) || !r.length(node, "padding_left", left, where) ||
            !r.choice(node, "align", kAligns, align, where) || !r.choice(node, "justify", kJustifies, justify, where) ||
            !r.choice(node, "overflow", kOverflows, overflow, where) || !r.flag(node, "wrap", wrap, where) ||
            !r.choice(node, "background", kBackgrounds, next_.background, where) ||
            !r.color(node, "fill", next_.fill, where) || !r.length(node, "radius", next_.radius, where) ||
            !r.number(node, "level", -100, 100, level, where) || !read_borders(r, node, where) || !place.read(r, node, where)) {
            return false;
        }
        next_.box.direction = shape_ == Shape::Row ? PrKitDirection_Row : PrKitDirection_Column;
        if (gap) next_.box.gap = *gap;
        if (padding) next_.box.padding = prKitEdgesAll(*padding);
        if (top) next_.box.padding.top = *top;
        if (right) next_.box.padding.right = *right;
        if (bottom) next_.box.padding.bottom = *bottom;
        if (left) next_.box.padding.left = *left;
        if (align) next_.box.align = *align;
        if (justify) next_.box.justify = *justify;
        next_.box.overflow = overflow.value_or(shape_ == Shape::Scroll ? PrKitOverflow_ScrollY : PrKitOverflow_Visible);
        next_.box.wrap = wrap.value_or(false);
        if (level) next_.level = static_cast<int>(*level);
        next_.box.place = place.kit;
        return r.children(node, next_.children, where);
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        const PrKitBox box{.key = ui_key(), .disabled = false};
        PrLayoutNode node = kPrLayoutNodeNone;
        if (shape_ == Shape::Layer) {
            node = prKitLayer(f.kit, prUiOverlay(f.ui), box, spec_.box);
        } else if (shape_ == Shape::Panel) {
            PrKitPanelStyle style{};
            style.box = spec_.box;
            if (spec_.background) style.background = *spec_.background;
            node = prKitPanel(f.kit, parent, box, style);
        } else {
            node = prKitBox(f.kit, parent, box, spec_.box);
        }
        look(f, node);
        f.remember(given_key(), node);
        for (Element* child : spec_.children) f.declare(*child, node);
    }

private:
    bool read_borders(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* border = Reader::field(node, "border");
        if (border == nullptr) return true;
        if (border->as_object() == nullptr) return r.fail(where + ".border is not an object");
        for (const auto& [name, side] : kSides) {
            const auto* one = Reader::field(*border, name);
            if (one == nullptr) continue;
            const std::string at = where + ".border." + name;
            std::optional<float> width;
            std::optional<PrColor> color;
            if (!r.length(*one, "width", width, at) || !r.color(*one, "color", color, at)) return false;
            if (!width || !color) return r.fail(at + " needs a width and a color");
            next_.borders[side] = Border{*width, *color};
        }
        return true;
    }

    // What the kit's own box has no word for, set on the node the kit made.
    void look(Frame& f, PrLayoutNode node) const {
        bool bordered = false;
        for (const auto& border : spec_.borders) bordered = bordered || border.has_value();
        if (bordered) {
            f.restyle_box(node, [&](PrLayoutBoxStyle& box) {
                box.boxSizing = PrLayoutBoxSizing_BorderBox;   // a height holds its borders
                for (const auto& [name, side] : kSides) {
                    (void)name;
                    if (spec_.borders[side]) box.border[side] = prLayoutUnitFromPx(spec_.borders[side]->width);
                }
            });
        }
        if (spec_.level) {
            f.restyle(node, [&](PrLayoutStyle& record) {
                auto box = prLayoutBoxStyleRecord(f.tree, record.groups[PrLayoutGroup_Box]);
                box.position = PrLayoutPosition_Relative;
                box.zIndexed = 1;
                record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
                auto effect = prLayoutEffectStyleRecord(f.tree, record.groups[PrLayoutGroup_Effect]);
                effect.zIndex = *spec_.level;
                record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
            });
        }
        if (!bordered && !spec_.fill && !spec_.radius) return;
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
            if (spec_.fill) decoration.background = prColor16FromColor(*spec_.fill);
            if (spec_.radius) {
                for (auto& corner : decoration.radii) corner = prLayoutLengthPx(*spec_.radius);
            }
            for (const auto& [name, side] : kSides) {
                (void)name;
                if (!spec_.borders[side]) continue;
                decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
                decoration.borderColor[side] = prColor16FromColor(spec_.borders[side]->color);
            }
        });
    }

    const Shape shape_;
    Spec spec_, next_;
};

}  // namespace

std::unique_ptr<Element> make_panel() { return std::make_unique<Box>(Shape::Panel); }
std::unique_ptr<Element> make_row() { return std::make_unique<Box>(Shape::Row); }
std::unique_ptr<Element> make_column() { return std::make_unique<Box>(Shape::Column); }
std::unique_ptr<Element> make_scroll() { return std::make_unique<Box>(Shape::Scroll); }
std::unique_ptr<Element> make_layer() { return std::make_unique<Box>(Shape::Layer); }

}  // namespace nexus::app::window_prax
