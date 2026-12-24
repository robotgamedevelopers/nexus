#include "drop_menu.h"

#include "label.h"

#include "app/window/drop_menu.h"
#include "app/window/joined_shape.h"

#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/path.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace nexus::app::window_prax {

namespace {

using window::DropMenu;
using window::DropMenuLayout;
using window::MenuBox;

// The stack: the menu's layer over the window, the joined shape under its rows, and the tab's label over the shape (v1:
// src/view.cpp StackLevel{2}, joinedPanel, kJoinedLabelLevel).
constexpr std::int32_t kLayerLevel = 2, kShapeLevel = -1, kAnchorLabelLevel = 3;

using Chords = std::vector<std::string>;

struct Row {
    std::string id, label;
    std::optional<PrColor> light;
    bool shown = false;
};

struct Spec {
    std::string tab, anchor, anchor_label;
    std::vector<Row> rows;
    double click_rows = 1;
    bool blocked = false, believed_open = false, wrap = false, repeats = true, join = false;
    float threshold = 12, bias = 1;
    Chords open_previous, open_next, previous, next, confirm, dismiss, carry, pass;
    window::DropMenuStyle style;
    float em = 0, light_em = 0, light_gap_em = 0, radius = 0, join_radius = 0, anchor_radius = 0, hover_opacity = 1;
    PrColor fill{}, hover_fill{};
    LabelSpec label;
    std::string mark;
    std::optional<PrColor> mark_ink;
};

bool has(const Chords& chords, const std::string& chord) {
    return std::find(chords.begin(), chords.end(), chord) != chords.end();
}

class Menu final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        std::optional<bool> blocked, believed, wrap, repeats, join;
        std::optional<float> threshold, bias, gap, row_height, padding, max_width, em, light, light_gap, radius, join_radius,
            anchor_radius, opacity;
        std::optional<double> click_rows;
        std::optional<PrColor> fill, hover;
        if (!r.text(node, "tab", next_.tab, where) || !r.text(node, "anchor", next_.anchor, where) ||
            !r.text(node, "anchor_label", next_.anchor_label, where) || !r.text(node, "mark", next_.mark, where) ||
            !r.number(node, "click_rows", 1, 1e9, click_rows, where) || !r.flag(node, "blocked", blocked, where) ||
            !r.flag(node, "believed_open", believed, where) || !r.flag(node, "wrap", wrap, where) ||
            !r.flag(node, "repeats", repeats, where) || !r.flag(node, "join", join, where) ||
            !r.length(node, "tab_move_threshold", threshold, where) ||
            !r.number(node, "tab_move_bias", 0, 1000, bias, where) || !r.length(node, "gap", gap, where) ||
            !r.length(node, "row_height", row_height, where) || !r.length(node, "padding_x", padding, where) ||
            !r.number(node, "max_width_em", 0, 1000, max_width, where) ||
            !r.number(node, "em", 0, kMaxTextSize, em, where) || !r.number(node, "light_em", 0, 10, light, where) ||
            !r.number(node, "light_gap_em", 0, 10, light_gap, where) || !r.length(node, "radius", radius, where) ||
            !r.length(node, "join_radius", join_radius, where) || !r.length(node, "anchor_radius", anchor_radius, where) ||
            !r.number(node, "hover_opacity", 0, 1, opacity, where) || !r.color(node, "fill", fill, where) ||
            !r.color(node, "hover_fill", hover, where) || !r.color(node, "mark_ink", next_.mark_ink, where) ||
            !read_rows(r, node, where) || !read_keys(r, node, where)) {
            return false;
        }
        if (!em || !fill || !hover) return r.fail(where + " needs em, fill and hover_fill");
        if (const auto* label = Reader::field(node, "label")) {
            if (!next_.label.read(r, *label, where + ".label")) return false;
        }
        next_.click_rows = click_rows.value_or(1);
        next_.blocked = blocked.value_or(false);
        next_.believed_open = believed.value_or(false);
        next_.wrap = wrap.value_or(false);
        next_.repeats = repeats.value_or(true);
        next_.join = join.value_or(false);
        next_.threshold = threshold.value_or(next_.threshold);
        next_.bias = bias.value_or(next_.bias);
        next_.style.gap = gap.value_or(next_.style.gap);
        next_.style.row_height = row_height.value_or(next_.style.row_height);
        next_.style.padding_x = padding.value_or(next_.style.padding_x);
        next_.style.max_width_em = max_width.value_or(next_.style.max_width_em);
        next_.em = *em;
        next_.light_em = light.value_or(0.0f);
        next_.light_gap_em = light_gap.value_or(0.0f);
        next_.radius = radius.value_or(0.0f);
        next_.join_radius = join_radius.value_or(0.0f);
        next_.anchor_radius = anchor_radius.value_or(0.0f);
        next_.hover_opacity = opacity.value_or(1.0f);
        next_.fill = *fill;
        next_.hover_fill = *hover;
        return true;
    }

    void commit() override {
        spec_ = std::move(next_);
        menu_.set_wrap(spec_.wrap);
        menu_.set_threshold(spec_.threshold, spec_.bias);
        window::DropMenuOffer offer;
        offer.tab = spec_.tab;
        offer.blocked = spec_.blocked;
        for (std::size_t i = 0; i < spec_.rows.size(); ++i) {
            if (spec_.rows[i].shown) offer.shown = i;
            offer.rows.push_back(spec_.rows[i].id);
        }
        const bool opened = menu_.offered(std::move(offer)).opened;
        // The window still has it open in a tree made since it closed: this menu is new (the window was locked), or the
        // game failed on the event that said so. It is told again, once a tree.
        if (spec_.believed_open && !menu_.open()) menu_.believed_open();
        if (opened) {
            rows_ = spec_.rows;
            place_ = true;   // a tab key brought it here: declare() finds the tab
        }
        if (!menu_.open()) place_ = false;
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        if (std::exchange(place_, false) && !anchor(f, anchor_box_, text_inset_)) (void)menu_.dismiss();
        tell(f, "gone", "tab");
        if (menu_.open()) draw(f, parent);
    }

    engine::KeyHolder key_part() const override { return engine::KeyHolder::SessionMenu; }
    bool keys_open(const Frame&) const override { return menu_.open(); }

    bool event(Frame& f, const PrAppEvent& e) override {
        const auto phase = menu_.gesture().phase();
        const bool standing = phase == window::SessionMenuGesture::Phase::Open;
        const PrVec2 p = e.pointer.position;
        switch (e.kind) {
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            // Modal for keys: nothing typed, pasted or composed goes under it.
            return menu_.open();
        case PrAppEventKind_KeyUp:
            if (!f.command_held) menu_.command_released();
            return standing && !f.chord.empty();
        case PrAppEventKind_KeyDown:
            if (!f.command_held) menu_.command_released();
            return !f.chord.empty() && key(f, e.keyboard.repeat, standing);
        case PrAppEventKind_PointerDown: {
            if (!menu_.open() && e.pointer.button != 0) return false;
            MenuBox box;
            float inset = -1;
            // One click: core counts no clicks yet, so the second press of a double-click still comes as one (piece P2).
            const bool on = !menu_.open() && e.pointer.clicks == 1 &&
                            static_cast<double>(spec_.rows.size()) >= spec_.click_rows && anchor(f, box, inset) &&
                            box.contains(p.x, p.y) && f.over(f.find(spec_.anchor), p);
            return did(f, menu_.press(p.x, p.y, on, layout_), "outside", "click", box, inset);
        }
        case PrAppEventKind_PointerMove: {
            const auto step = menu_.move(p.x, p.y, layout_);
            const bool taken = did(f, step, "move");
            if (!step.start_tab_move) return taken;
            // The press was the menu's and is the tab's drag now: the kit gets it where it began, then this movement, as
            // if it had seen them all along.
            PrAppEvent press = e;
            press.kind = PrAppEventKind_PointerDown;
            press.pointer.position = PrVec2{menu_.gesture().origin_x(), menu_.gesture().origin_y()};
            press.pointer.button = 0;
            press.pointer.clicks = 1;
            prUiPushEvent(f.ui, kPrUiViewportMain, &press);
            prUiPushEvent(f.ui, kPrUiViewportMain, &e);
            f.press_to_kit = true;
            return true;
        }
        case PrAppEventKind_PointerUp: return did(f, menu_.lift(p.x, p.y, layout_), "dismiss");
        case PrAppEventKind_PointerCancel: return did(f, menu_.cancel(), "dismiss");
        default: return false;
        }
    }

private:
    static bool chords(Reader& r, const JsonValue& keys, const char* name, Chords& out, const std::string& where) {
        const auto* list = Reader::field(keys, name);
        if (list == nullptr) return true;
        const auto* items = list->as_array();
        if (items == nullptr) return r.fail(where + "." + name + " is not a list of chords");
        for (const auto& item : *items) {
            const auto* chord = item.as_string();
            if (chord == nullptr) return r.fail(where + "." + name + " holds something that is no chord");
            if (!chord->empty()) out.push_back(*chord);
        }
        return true;
    }

    bool read_keys(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* keys = Reader::field(node, "keys");
        if (keys == nullptr) return true;
        const std::string at = where + ".keys";
        if (keys->as_object() == nullptr) return r.fail(at + " is not an object");
        return chords(r, *keys, "open_previous", next_.open_previous, at) &&
               chords(r, *keys, "open_next", next_.open_next, at) && chords(r, *keys, "previous", next_.previous, at) &&
               chords(r, *keys, "next", next_.next, at) && chords(r, *keys, "confirm", next_.confirm, at) &&
               chords(r, *keys, "dismiss", next_.dismiss, at) && chords(r, *keys, "carry", next_.carry, at) &&
               chords(r, *keys, "pass", next_.pass, at);
    }

    bool read_rows(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* list = Reader::field(node, "rows");
        if (list == nullptr) return true;
        const auto* items = list->as_array();
        if (items == nullptr) return r.fail(where + ".rows is not a list");
        for (std::size_t i = 0; i < items->size(); ++i) {
            const std::string at = where + ".rows[" + std::to_string(i) + "]";
            Row row;
            std::optional<bool> shown;
            if (!r.text((*items)[i], "id", row.id, at) || !r.text((*items)[i], "label", row.label, at) ||
                !r.color((*items)[i], "light", row.light, at) || !r.flag((*items)[i], "shown", shown, at)) {
                return false;
            }
            if (row.id.empty()) return r.fail(at + " has no id");
            row.shown = shown.value_or(false);
            next_.rows.push_back(std::move(row));
        }
        return true;
    }

    // The tab the menu drops from, as last laid out, and how far in its label's text starts (-1: not known).
    bool anchor(const Frame& f, MenuBox& box, float& inset) const {
        const PrLayoutNode node = f.find(spec_.anchor);
        if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(f.tree, node)) return false;
        const PrRect r = f.bounds(node);
        box = MenuBox{r.left, r.top, r.right, r.bottom};
        if (box.width() <= 0 || box.height() <= 0) return false;
        inset = -1;
        const PrLayoutNode label = f.find(spec_.anchor_label);
        if (label != kPrLayoutNodeNone && prLayoutNodeIsValid(f.tree, label)) {
            inset = std::max(0.0f, f.bounds(label).left - box.left);
        }
        return true;
    }

    void say(Frame& f, const char* kind, const std::string& fields = {}) const {
        f.emit(std::string("{\"kind\":\"") + kind + "\",\"menu\":" + jl::json_escape(given_key()) +
               (fields.empty() ? "" : ",") + fields + "}");
    }

    // Tells the game that the menu opened or closed since it was last told, and how; `more` with a close.
    void tell(Frame& f, const char* closed_by, const char* opened_by, const std::string& more = {}) {
        switch (menu_.untold()) {
        case DropMenu::Notice::Opened:
            say(f, "menu_opened", "\"tab\":" + jl::json_escape(menu_.tab()) + ",\"by\":\"" + opened_by + "\"");
            break;
        case DropMenu::Notice::Closed: say(f, "menu_closed", std::string("\"by\":\"") + closed_by + "\"" + more); break;
        case DropMenu::Notice::None: break;
        }
    }

    // Tells the game what an event did. Whether the event was the menu's.
    bool did(Frame& f, const window::DropMenuStep& step, const char* why, const char* opener = "", MenuBox box = {},
             float inset = -1) {
        if (step.opened) {
            rows_ = spec_.rows;
            anchor_box_ = box;
            text_inset_ = inset;
            layout_ = {};
        }
        if (step.lit && menu_.gesture().hovered()) say(f, "menu_moved");
        tell(f, step.picked ? "pick" : why, opener);
        if (step.picked) say(f, "menu_picked", "\"row\":" + jl::json_escape(*step.picked));
        return step.consumed;
    }

    // A key press with its chord, in v1's order (src/view.cpp routeSessionMenu).
    bool key(Frame& f, bool repeat, bool standing) {
        if (menu_.carries() && has(spec_.carry, f.chord)) {
            // The window selects its tab as it always does; the next tree brings that tab's menu (commit).
            menu_.tab_key();
            return false;
        }
        if (!standing) {
            const bool down = has(spec_.open_next, f.chord);
            MenuBox box;
            float inset = -1;
            if (repeat || (!down && !has(spec_.open_previous, f.chord)) || !anchor(f, box, inset)) return false;
            return did(f, menu_.command(down), "", "keys", box, inset);
        }
        if (has(spec_.pass, f.chord)) {
            if (repeat) return true;
            const auto lit = menu_.gesture().hovered();
            const std::string row = lit && *lit < rows_.size() ? rows_[*lit].id : std::string();
            (void)menu_.pass(true);
            tell(f, "pass", "", ",\"chord\":" + jl::json_escape(f.chord) + ",\"row\":" + jl::json_escape(row));
            return false;
        }
        const bool up = has(spec_.open_previous, f.chord) || has(spec_.previous, f.chord);
        const bool down = has(spec_.open_next, f.chord) || has(spec_.next, f.chord);
        if (repeat && !((up || down) && spec_.repeats)) return true;
        const auto k = up ? DropMenu::Key::Up
                     : down ? DropMenu::Key::Down
                     : has(spec_.confirm, f.chord) ? DropMenu::Key::Enter
                     : has(spec_.dismiss, f.chord) ? DropMenu::Key::Escape
                                                   : DropMenu::Key::Other;
        return did(f, menu_.key(k), k == DropMenu::Key::Escape ? "escape" : "pick");
    }

    // A box of the menu's own under `parent`: a column over everything drawn before it (v1: Part::SelectorLayer).
    PrLayoutNode element(Frame& f, PrLayoutNode parent, PrUiKey key) const {
        return prUiElement(f.ui, parent, key, layer_style(f), 0);
    }
    static PrLayoutStyleIndex layer_style(Frame& f) {
        auto box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;   // a row's width holds its padding
        box.display = PrLayoutDisplay_Flex;
        box.position = PrLayoutPosition_Absolute;
        box.zIndexed = 1;
        for (auto& edge : box.inset) edge = prLayoutLengthPx(0);
        auto flex = prLayoutFlexStyleDefault();
        flex.direction = PrLayoutFlexDirection_Column;
        flex.grow = 1;
        flex.basis = prLayoutLengthPx(0);
        flex.alignItems = PrLayoutAlignment_Center;
        flex.justifyContent = PrLayoutAlignment_Center;
        auto effect = prLayoutEffectStyleDefault();
        effect.zIndex = kLayerLevel;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
        return prLayoutStyleIntern(f.tree, &record);
    }

    // Sets a node's box to `at` in the window (v1: src/view.cpp placeFixed).
    static void place_fixed(Frame& f, PrLayoutNode node, const MenuBox& at, PrColor fill, float corner) {
        f.restyle_box(node, [&](PrLayoutBoxStyle& box) {
            box.position = PrLayoutPosition_Fixed;
            box.inset[PrRectSide_Left] = prLayoutLengthPx(at.left);
            box.inset[PrRectSide_Top] = prLayoutLengthPx(at.top);
            box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
            box.width = prLayoutLengthPx(at.width());
            box.height = prLayoutLengthPx(at.height());
        });
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
            decoration.background = prColor16FromColor(fill);
            for (auto& r : decoration.radii) r = prLayoutLengthPx(corner);
        });
    }

    static void restyle_effect(Frame& f, PrLayoutNode node, std::int32_t level) {
        f.restyle(node, [&](PrLayoutStyle& record) {
            auto effect = prLayoutEffectStyleRecord(f.tree, record.groups[PrLayoutGroup_Effect]);
            effect.zIndex = level;
            record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
        });
    }

    static PrColor clear() { return PrColor{0, 0, 0, 0}; }

    // The tab's highlight and the menu as one filled shape under the rows; the tab's own fill goes, and its label stands
    // over the shape (v1: src/view.cpp joinedPanel).
    void joined(Frame& f, PrLayoutNode layer) const {
        const MenuBox& panel = layout_.menu;
        const MenuBox all{std::min(anchor_box_.left, panel.left), std::min(anchor_box_.top, panel.top),
                          std::max(anchor_box_.right, panel.right), panel.bottom};
        if (all.width() <= 0 || all.height() <= 0) return;
        window::JoinStyle style;
        style.anchor_radius = spec_.anchor_radius;
        style.panel_radius = spec_.radius;
        style.join_radius = spec_.join_radius;
        const auto outline = window::joined_outline(anchor_box_, panel, style);
        PrPath* path = prPathCreate();
        const auto at = [&](window::JoinPoint p) { return PrVec2{p.x - all.left, p.y - all.top}; };
        // A quarter circle as one cubic: each control point this far from its end toward the corner.
        constexpr float kQuarter = 0.5522847f;
        window::JoinPoint from = outline.start;
        prPathMoveTo(path, at(from));
        for (const auto& piece : outline.segments) {
            if (piece.curve) {
                const auto toward = [&](window::JoinPoint p) {
                    return window::JoinPoint{p.x + kQuarter * (piece.corner.x - p.x), p.y + kQuarter * (piece.corner.y - p.y)};
                };
                prPathCubicTo(path, at(toward(from)), at(toward(piece.to)), at(piece.to));
            } else {
                prPathLineTo(path, at(piece.to));
            }
            from = piece.to;
        }
        prPathClose(path);
        const PrLayoutNode node =
            prLayoutTreeFrameReplaced(f.tree, layer, key_of(given_key() + ":shape"), layer_style(f));
        place_fixed(f, node, all, clear(), 0);
        restyle_effect(f, node, kShapeLevel);
        // Never the pointer's target: a press on the tab under it that becomes the tab's drag is the tab's, wherever on
        // the tab it began.
        f.restyle_color(node, [](PrLayoutColorStyle& color) { color.pointerEvents = PrLayoutPointerEvents_None; });
        prLayoutTreeFrameSetNaturalSize(f.tree, node, PrLayoutNaturalSize{prLayoutUnitFromPx(all.width()),
                                                                          prLayoutUnitFromPx(all.height()), 0});
        const PrLayoutPathPart part{path, 0};
        PrLayoutContent content{};
        content.kind = PrLayoutContentKind_Path;
        content.path = PrLayoutPath{&part, 1, PrVec2{all.width(), all.height()}, prColor16FromColor(spec_.fill),
                                    PrPathFillRule_NonZero, PrPathJoin_Round, PrPathCap_Round};
        prLayoutTreeFrameSetContent(f.tree, node, &content);
        prPathDestroy(path);   // the tree keeps its own
        f.remember(given_key() + ":shape", node);

        const PrLayoutNode tab = f.find(spec_.anchor);
        if (tab != kPrLayoutNodeNone) {
            f.restyle_decoration(tab, [](PrLayoutDecorationStyle& d) { d.background = prColor16FromColor(clear()); });
        }
        const PrLayoutNode label = f.find(spec_.anchor_label);
        if (label == kPrLayoutNodeNone) return;
        f.restyle_box(label, [](PrLayoutBoxStyle& box) {
            if (box.position == PrLayoutPosition_Static) box.position = PrLayoutPosition_Relative;
            box.zIndexed = 1;
        });
        restyle_effect(f, label, kAnchorLabelLevel);
    }

    void draw(Frame& f, PrLayoutNode parent) {
        const PrKitTextRole role = spec_.label.role.value_or(PrKitTextRole_Body);
        const float light = std::round(spec_.light_em * spec_.em);
        const float light_column = light + std::round(spec_.light_gap_em * spec_.em);
        const float mark_width = f.advance(spec_.mark, role) + f.advance(" ", role);
        const auto lights = [&](const Row& row) { return row.light ? light_column : 0.0f; };
        const auto marks = [&](const Row& row) { return row.shown ? mark_width : 0.0f; };
        float widest = 0;
        for (const auto& row : rows_) widest = std::max(widest, lights(row) + f.advance(row.label, role) + marks(row));
        // The rows' text starts where the tab's does.
        auto placed = spec_.style;
        if (text_inset_ >= 0) placed.padding_x = text_inset_;
        layout_ = window::layout_drop_menu(anchor_box_, rows_.size(), widest, spec_.em, f.width, placed);
        const PrLayoutNode layer = element(f, parent, ui_key());
        place_fixed(f, layer, layout_.menu, spec_.join ? clear() : spec_.fill, spec_.radius);
        f.remember(given_key(), layer);
        if (spec_.join) joined(f, layer);
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const Row& row = rows_[i];
            const std::string name = given_key() + ":row:" + row.id;
            const PrLayoutNode node = element(f, layer, key_of(name));
            const bool lit = menu_.gesture().hovered() == std::optional<std::size_t>(i);
            place_row(f, node, layout_.rows[i].height(), placed.padding_x, lit, i == 0, i + 1 == rows_.size());
            f.remember(name, node, row.shown ? row.label + " " + spec_.mark : row.label);
            if (row.light) dot(f, node, name + ":light", *row.light, light, light_column - light);
            LabelSpec text = spec_.label;
            text.text = window::ellipsize(row.label, layout_.text_max - lights(row) - marks(row),
                                          [&](std::string_view t) { return f.advance(t, role); });
            const PrLayoutNode words = text.declare(f, node, key_of("label"), name + ":label");
            f.restyle_flex(words, [](PrLayoutFlexStyle& flex) { flex.grow = 1; });
            if (!row.shown) continue;
            LabelSpec mark = spec_.label;
            mark.text = spec_.mark;
            if (spec_.mark_ink) mark.ink = spec_.mark_ink;
            (void)mark.declare(f, node, key_of("mark"), name + ":mark");
        }
    }

    // A row's box inside the menu, lit or not; the first row's top corners and the last one's bottom corners are the
    // menu's (v1: src/view.cpp placeRow).
    void place_row(Frame& f, PrLayoutNode node, float height, float left, bool lit, bool first, bool last) const {
        f.restyle_box(node, [&](PrLayoutBoxStyle& box) {
            box.position = PrLayoutPosition_Static;
            box.display = PrLayoutDisplay_Flex;
            for (auto& edge : box.inset) edge = prLayoutLengthAuto();
            box.height = box.minHeight = prLayoutLengthPx(height);
            box.width = prLayoutLengthPercent(100);
            box.padding[PrRectSide_Top] = box.padding[PrRectSide_Bottom] = prLayoutLengthPx(0);
            box.padding[PrRectSide_Left] = prLayoutLengthPx(left);
            box.padding[PrRectSide_Right] = prLayoutLengthPx(spec_.style.padding_x);
        });
        f.restyle_flex(node, [](PrLayoutFlexStyle& flex) {
            flex.direction = PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_Center;
            flex.justifyContent = PrLayoutAlignment_FlexStart;
        });
        PrColor fill = clear();
        if (lit) {
            fill = spec_.hover_fill;
            fill.a = spec_.hover_opacity;
        }
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
            decoration.background = prColor16FromColor(fill);
            // Horizontal then vertical for each corner, from the top left clockwise.
            for (std::size_t i = 0; i < std::size(decoration.radii); ++i) {
                decoration.radii[i] = prLayoutLengthPx((i < 4 ? first : last) ? spec_.radius : 0.0f);
            }
        });
    }

    void dot(Frame& f, PrLayoutNode row, const std::string& name, PrColor color, float size, float after) const {
        const PrLayoutNode node = element(f, row, key_of(name));
        f.restyle_box(node, [&](PrLayoutBoxStyle& box) {
            box.position = PrLayoutPosition_Static;
            for (auto& edge : box.inset) edge = prLayoutLengthAuto();
            box.width = box.minWidth = box.height = box.minHeight = prLayoutLengthPx(size);
            box.margin[PrRectSide_Right] = prLayoutLengthPx(after);
        });
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
            decoration.background = prColor16FromColor(color);
            for (auto& r : decoration.radii) r = prLayoutLengthPx(size / 2);
        });
        f.restyle_flex(node, [](PrLayoutFlexStyle& flex) {
            flex.grow = flex.shrink = 0;
            flex.basis = prLayoutLengthAuto();
        });
        f.remember(name, node);
    }

    Spec spec_, next_;
    DropMenu menu_;
    std::vector<Row> rows_;          // the ones it opened with
    DropMenuLayout layout_;          // as last drawn, for the pointer
    MenuBox anchor_box_;             // the tab, as the event that opened it found it
    float text_inset_ = -1;
    bool place_ = false;             // a tab key brought it here: its tab's place is still to be found
};

}  // namespace

std::unique_ptr<Element> make_drop_menu() { return std::make_unique<Menu>(); }

}  // namespace nexus::app::window_prax
