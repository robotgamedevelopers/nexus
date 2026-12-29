#include "tab_row.h"

#include "kit_names.h"
#include "tab_strip.h"

#include "pr/text_font.h"

#include <algorithm>
#include <utility>

namespace nexus::app::window_prax {

namespace {

// The face of one of the kit's roles at another size (v1: src/view.cpp strips, View::clockFont).
class SizedFont {
public:
    SizedFont() = default;
    ~SizedFont() { drop(); }
    SizedFont(const SizedFont&) = delete;
    SizedFont& operator=(const SizedFont&) = delete;

    // Null when the kit has no font for the role.
    PrTextFont* at(const Frame& f, PrKitTextRole role, float size) {
        PrTextFont* base = f.kit->fonts[role];
        if (base == base_ && size == size_) return font_;
        if (base != nullptr) prTextFontRetain(base);
        drop();
        base_ = base;   // held, so that a later font is never taken for it
        size_ = size;
        if (base == nullptr) return nullptr;
        auto face = prTextFontStyle(base);
        face.size = size;
        PrTextFontDesc desc{};
        desc.set = f.kit->theme.fonts;
        desc.families = f.kit->theme.types[role].mono ? &f.kit->theme.mono : &f.kit->theme.ui;
        desc.familyCount = 1;
        desc.style = face;
        desc.locale = prTextFontLocale(base);
        font_ = prTextFontCreate(&desc);
        return font_;
    }

private:
    void drop() {
        prTextFontRelease(font_);
        prTextFontRelease(base_);
        font_ = base_ = nullptr;
    }
    PrTextFont* base_ = nullptr;
    PrTextFont* font_ = nullptr;
    float size_ = 0.0f;
};

struct Trailing {
    std::string text;
    std::optional<PrKitTextRole> role;
    std::optional<PrKitTone> tone;
    std::optional<PrColor> ink;
    std::optional<float> size, left, right, top;

    bool read(Reader& r, const JsonValue& node, const std::string& where) {
        return r.text(node, "text", text, where) && r.choice(node, "role", kRoles, role, where) &&
               r.choice(node, "tone", kTones, tone, where) && r.color(node, "ink", ink, where) &&
               r.number(node, "size", 0.01, kMaxTextSize, size, where) &&
               r.length(node, "margin_left", left, where) && r.length(node, "margin_right", right, where) &&
               r.length(node, "margin_top", top, where, -kMaxLength);
    }
};

struct Spec {
    std::optional<float> height, lane_width, gap;
    std::optional<PrColor> fill;
    std::optional<Trailing> trailing;
    std::vector<Element*> children;
};

class TabRow final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        if (!r.length(node, "height", next_.height, where) || !r.length(node, "lane_width", next_.lane_width, where) ||
            !r.length(node, "gap", next_.gap, where) || !r.color(node, "fill", next_.fill, where)) {
            return false;
        }
        if (const auto* trailing = Reader::field(node, "trailing")) {
            if (!next_.trailing.emplace().read(r, *trailing, where + ".trailing")) return false;
        }
        return r.children(node, next_.children, where);
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        PrKitBoxStyle style{};
        style.direction = PrKitDirection_Row;
        if (spec_.height) style.place.height = prKitPx(*spec_.height);
        style.place.flex = PrKitFlex_Fixed;
        const PrLayoutNode row = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, style);
        if (spec_.fill) {
            f.restyle_decoration(row, [&](PrLayoutDecorationStyle& d) { d.background = prColor16FromColor(*spec_.fill); });
        }
        f.remember(given_key(), row);

        const bool split = spec_.lane_width.has_value();
        lane_ = kPrLayoutNodeNone;
        TabSpan span;
        if (!spec_.children.empty() || split) {
            lane_ = declare_lane(f, row);
            settle_choice(f);
            for (Element* child : spec_.children) {
                f.declare(*child, lane_);
                if (span.selected) continue;
                if (const auto* tabs = dynamic_cast<const TabRun*>(child)) {
                    tabs->add_to(span);
                } else {
                    span.measured = false;   // what stands before the selected tab has a width only its layout knows
                }
            }
            say_received(f);
        }

        PrLayoutNode end = row;
        float room = split ? *spec_.lane_width : f.width;
        if (split) {
            PrKitBoxStyle gap{};
            gap.place.width = prKitPx(spec_.gap.value_or(0.0f));
            gap.place.flex = PrKitFlex_Fixed;
            prKitBox(f.kit, row, PrKitBox{}, gap);
            PrKitBoxStyle rest{};
            rest.direction = PrKitDirection_Row;
            rest.justify = PrKitJustify_End;
            rest.overflow = PrKitOverflow_Clip;
            rest.place.minWidth = prKitPx(0);
            rest.place.flex = PrKitFlex_Fill;
            end = prKitBox(f.kit, row, PrKitBox{}, rest);
        } else if (lane_ == kPrLayoutNodeNone) {
            PrKitBoxStyle filler{};
            filler.place.flex = PrKitFlex_Fill;
            prKitBox(f.kit, row, PrKitBox{}, filler);
        }
        if (spec_.trailing && !spec_.trailing->text.empty()) {
            const float taken = declare_trailing(f, end, !split && lane_ != kPrLayoutNodeNone, room, span);
            if (!split) room -= taken;
        }
        reveal(f, room, span);
    }

    void laid_out(Frame& f) override {
        focus_the_selected(f);
        if (!std::exchange(reveal_after_layout_, false)) return;
        for (const Element* child : spec_.children) {
            const auto* tabs = dynamic_cast<const TabRun*>(child);
            if (tabs == nullptr || tabs->selected_node() == kPrLayoutNodeNone) continue;
            prUiReveal(f.ui, tabs->selected_node(), PrUiScrollBehavior_Instant);
            f.again();
            return;
        }
    }

private:
    void say_received(Frame& f) const {
        for (const Element* child : spec_.children) {
            const auto* on = dynamic_cast<const TabRun*>(child);
            std::uint64_t tab = 0;
            std::size_t to = 0;
            if (on == nullptr || !on->received(tab, to)) continue;
            for (const Element* other : spec_.children) {
                const auto* from = dynamic_cast<const TabRun*>(other);
                const std::string* id = from != nullptr && from != on ? from->id_of(tab) : nullptr;
                if (id == nullptr) continue;
                f.emit("{\"kind\":\"tab_received\",\"strip\":" + jl::json_escape(child->given_key()) + ",\"id\":" +
                       jl::json_escape(*id) + ",\"to\":" + std::to_string(to) + "}");
            }
        }
    }

    PrLayoutNode declare_lane(Frame& f, PrLayoutNode row) const {
        PrKitBoxStyle style{};
        style.direction = PrKitDirection_Row;
        style.overflow = PrKitOverflow_Scroll;
        style.place.minWidth = prKitPx(0);
        style.place.flex = spec_.lane_width ? PrKitFlex_Fixed : PrKitFlex_Fill;
        if (spec_.lane_width) style.place.width = prKitPx(*spec_.lane_width);
        const std::string name = given_key() + ":lane";
        const PrLayoutNode lane = prKitBox(f.kit, row, PrKitBox{.key = key_of(name), .disabled = false}, style);
        f.restyle_box(lane, [](PrLayoutBoxStyle& box) { box.overflowY = PrLayoutOverflow_Hidden; });
        f.remember(name, lane);
        return lane;
    }

    // Whether a key chose the selected tab, and the pointer has not moved since (v1: View::keyboardTabSelection, set by
    // the window's bindings and not by the kit's own step within a strip).
    void settle_choice(const Frame& f) {
        const std::string* selected = nullptr;
        bool in_strip = false;
        for (const Element* child : spec_.children) {
            const auto* tabs = dynamic_cast<const TabRun*>(child);
            if (tabs == nullptr || tabs->selected_id() == nullptr) continue;
            selected = tabs->selected_id();
            in_strip = tabs->chosen_id() == *selected;
        }
        if (selected != nullptr && *selected != chosen_) {
            if (!in_strip) by_key_ = !chosen_.empty() && f.keys_last;   // a step in the strip leaves it as it was
            chosen_ = *selected;
        }
        by_key_ = by_key_ && f.keys_last;
        for (Element* child : spec_.children) {
            if (auto* tabs = dynamic_cast<TabRun*>(child)) tabs->set_quiet(by_key_);
        }
    }

    // Each strip keeps the keyboard with its own selected tab (tab_strip.cpp laid_out); this is the rest: a press or a
    // drag in one strip, with the selected tab in another, passes it on to that one (v1: src/view.cpp
    // keepFocusOnTheActiveTab).
    void focus_the_selected(Frame& f) const {
        const PrLayoutNode focus = prUiFocus(f.ui);
        if (focus == kPrLayoutNodeNone) return;
        PrLayoutNode selected = kPrLayoutNodeNone;
        bool astray = false;
        for (const Element* child : spec_.children) {
            const auto* tabs = dynamic_cast<const TabRun*>(child);
            if (tabs == nullptr) continue;
            const PrLayoutNode its = tabs->selected_node();
            if (its != kPrLayoutNodeNone) selected = its;
            if (its != kPrLayoutNodeNone || !tabs->holds(focus)) continue;
            if (!tabs->settled(f)) return;   // the tab pressed is being chosen: the game's next tree judges that
            astray = true;
        }
        if (!astray || selected == kPrLayoutNodeNone) return;
        prUiSetFocus(f.ui, selected);
        f.again();   // Prax takes it at the end of its next round
    }

    // The width it takes with its margins, when it yields to the selected tab; its own otherwise (0 is returned).
    float declare_trailing(Frame& f, PrLayoutNode parent, bool yields, float room, const TabSpan& span) {
        const Trailing& spec = *spec_.trailing;
        const PrKitTextRole role = spec.role.value_or(PrKitTextRole_Body);
        PrKitTextStyle style{};
        style.role = role;
        if (spec.tone) style.tone = *spec.tone;
        style.align = PrKitTextAlign_End;
        style.wrap = PrKitWrap_Clip;
        const std::string name = given_key() + ":trailing";
        const PrLayoutNode node =
            prKitLabel(f.kit, parent, PrKitLabel{.key = key_of(name), .text = view_of(spec.text)}, style);
        if (spec.ink) f.set_ink(node, *spec.ink);
        PrTextFont* font = f.kit->fonts[role];
        if (spec.size) {
            if (PrTextFont* sized = font_.at(f, role, *spec.size)) {
                font = sized;
                f.restyle(node, [&](PrLayoutStyle& record) {
                    auto type = prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
                    type.font = sized;
                    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &type);
                });
            }
        }
        PrKitPlace place{};
        place.flex = PrKitFlex_Fixed;
        place.align = PrKitAlign_Center;
        place.margin.left = spec.left.value_or(0.0f);
        place.margin.right = spec.right.value_or(0.0f);
        place.margin.top = spec.top.value_or(0.0f);
        float taken = 0.0f;
        if (yields) {
            const float reserve = span.selected && span.measured ? span.right - span.left : 0.0f;
            const float left_over = std::max(0.0f, room - reserve);
            place.margin.right = std::min(place.margin.right, left_over);
            place.margin.left = std::min(place.margin.left, left_over - place.margin.right);
            const float margins = place.margin.left + place.margin.right;
            const float width = std::min(f.advance(spec.text, font), std::max(0.0f, left_over - margins));
            place.width = prKitPx(width);
            taken = margins + width;
        }
        prKitPlace(f.kit, node, place);
        f.remember(name, node, spec.text);
        return taken;
    }

    void reveal(Frame& f, float room, const TabSpan& span) {
        if (!span.selected) {
            seen_ = {};
            return;
        }
        const Seen now{chosen_, room, span.measured ? span.right : 0.0f};
        if (now == seen_) return;
        seen_ = now;
        if (span.measured) {
            const float before = prLayoutUnitToPx(prLayoutNodeScroll(f.tree, lane_).x);
            const float offset = std::min(span.left, std::max(before, span.right - room));
            prLayoutNodeSetScroll(f.tree, lane_, PrLayoutVec{prLayoutUnitFromPx(offset), {}});
        } else {
            reveal_after_layout_ = true;
        }
    }

    struct Seen {
        std::string id;
        float room = 0.0f, end = 0.0f;
        bool operator==(const Seen&) const = default;
    };

    Spec spec_, next_;
    SizedFont font_;
    PrLayoutNode lane_ = kPrLayoutNodeNone;   // the last round's
    std::string chosen_;                      // the selected tab
    bool by_key_ = false;
    Seen seen_;                               // what the selected tab was last scrolled into sight for
    bool reveal_after_layout_ = false;
};

}  // namespace

std::unique_ptr<Element> make_tab_row() { return std::make_unique<TabRow>(); }

}  // namespace nexus::app::window_prax
