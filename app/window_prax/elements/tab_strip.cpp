#include "tab_strip.h"

#include "kit_names.h"
#include "label.h"

#include "pr/color_space.h"
#include "pr/kit_button.h"
#include "pr/kit_icon.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace nexus::app::window_prax {

namespace {

// A held tab no tree declares, selected while the tree selects none, so the kit never keeps a choice of its own
// (v1: src/view.cpp kNoTab).
constexpr std::uint64_t kNoTab = ~std::uint64_t(0);

// The kit's group of the strips that exchange tabs (v1: src/view.cpp strip).
constexpr std::uint64_t kExchange = 0x4e78546162477270u;

// A kit tab's id: nonzero and never the held empty tab, from the game's id for it.
std::uint64_t kit_id_of(std::string_view id) {
    std::uint64_t h = prHashString(view_of(id), 0x4e78546162u);
    if (h == 0 || h == kNoTab) h = 1;
    return h;
}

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

// The control under a tab's title: a label's own fields, and the button they stand in.
struct CaptionSpec {
    LabelSpec label;
    std::optional<float> height, icon_size;
    std::optional<PrColor> fill;

    bool read(Reader& r, const JsonValue& node, const std::string& at) {
        return label.read(r, node, at) && r.length(node, "button_height", height, at) &&
               r.length(node, "icon_size", icon_size, at) && r.color(node, "fill", fill, at);
    }
};

struct TabSpec {
    std::string id;
    std::uint64_t kit_id = 0;
    bool selected = false;
    std::optional<float> height, margin_left, radius;
    std::optional<PrKitAlign> align;
    std::optional<PrColor> background;
    std::optional<PulseSpec> pulse;
    bool bottom_rule = true;
    std::optional<LabelSpec> label;
    std::optional<CaptionSpec> caption;
    std::vector<PrKitTextRole> reserve;   // measure the label in each of these roles; the tab is as wide as the widest

    bool read(Reader& r, const JsonValue& node, const std::string& where) {
        if (!r.text(node, "id", id, where)) return false;
        if (id.empty()) return r.fail(where + " has no id");
        kit_id = kit_id_of(id);
        std::optional<bool> chosen, rule;
        if (!r.flag(node, "selected", chosen, where) || !r.flag(node, "bottom_rule", rule, where) ||
            !r.length(node, "height", height, where) || !r.length(node, "margin_left", margin_left, where) ||
            !r.length(node, "radius", radius, where) || !r.choice(node, "align", kAligns, align, where) ||
            !r.color(node, "background", background, where)) {
            return false;
        }
        selected = chosen.value_or(false);
        bottom_rule = rule.value_or(true);
        if (const auto* p = Reader::field(node, "pulse")) {
            if (!pulse.emplace().read(r, *p, where + ".pulse")) return false;
        }
        if (const auto* l = Reader::field(node, "label")) {
            if (!label.emplace().read(r, *l, where + ".label")) return false;
        }
        if (const auto* c = Reader::field(node, "caption")) {
            if (!caption.emplace().read(r, *c, where + ".caption")) return false;
        }
        const auto* list = Reader::field(node, "reserve");
        if (list == nullptr) return true;
        const auto* roles = list->as_array();
        if (roles == nullptr) return r.fail(where + ".reserve is not a list of roles");
        for (const auto& name : *roles) {
            const auto* s = name.as_string();
            std::optional<PrKitTextRole> role;
            for (const auto& [n, v] : kRoles) {
                if (s != nullptr && n == *s) role = v;
            }
            if (!role) return r.fail(where + ".reserve names a role the kit does not have");
            reserve.push_back(*role);
        }
        return true;
    }
};

struct Spec {
    std::optional<PrKitControlSize> size;
    std::optional<PrKitDirection> direction;
    std::optional<PrKitFlex> flex;
    std::optional<bool> reorderable, grow, keys, exchange;
    std::optional<float> height;
    std::vector<TabSpec> tabs;

    // The index of the selected tab, or the number of tabs for none.
    std::size_t selected() const {
        std::size_t at = tabs.size();
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            if (tabs[i].selected) at = i;
        }
        return at;
    }
};

class TabStrip final : public Element, public TabRun {
public:
    ~TabStrip() override { prKitTabsDestroy(tabs_); }

    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        if (!r.choice(node, "size", kSizes, next_.size, where) ||
            !r.choice(node, "direction", kDirections, next_.direction, where) ||
            !r.choice(node, "flex", kFlexes, next_.flex, where) ||
            !r.flag(node, "reorderable", next_.reorderable, where) || !r.flag(node, "grow", next_.grow, where) ||
            !r.flag(node, "keys", next_.keys, where) || !r.flag(node, "exchange", next_.exchange, where) ||
            !r.length(node, "height", next_.height, where)) {
            return false;
        }
        const auto* list = Reader::field(node, "tabs");
        if (list == nullptr) return true;
        const auto* tabs = list->as_array();
        if (tabs == nullptr) return r.fail(where + ".tabs is not a list");
        std::set<std::uint64_t> seen;
        for (std::size_t i = 0; i < tabs->size(); ++i) {
            TabSpec tab;
            if (!tab.read(r, (*tabs)[i], where + ".tabs[" + std::to_string(i) + "]")) return false;
            if (!seen.insert(tab.kit_id).second) return r.fail(where + " holds the tab id '" + tab.id + "' twice");
            next_.tabs.push_back(std::move(tab));
        }
        return true;
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        pulsing_ = false;
        const std::size_t at = spec_.selected();
        const std::uint64_t selected = at < spec_.tabs.size() ? spec_.tabs[at].kit_id : 0;
        const std::string& selected_id = at < spec_.tabs.size() ? spec_.tabs[at].id : key();
        if (since_id_ != selected_id) {
            since_id_ = selected_id;
            since_s_ = f.time_s;
            if (chosen_ != selected_id) chosen_.clear();
        }
        sync_tabs(selected);
        PrKitChoiceStyle choice{};
        if (spec_.size) choice.size = *spec_.size;
        if (spec_.direction) choice.direction = *spec_.direction;
        const PrLayoutNode strip = prKitTabStrip(f.kit, parent,
            PrKitTabStrip{.key = ui_key(), .tabs = tabs_, .group = spec_.exchange.value_or(false) ? kExchange : 0,
                          .reorderable = spec_.reorderable.value_or(false), .collapsesSingle = false,
                          .disabled = false},
            choice);
        dropped_ = {};
        if (prKitTabMoved(f.kit, strip, &dropped_)) moved_ = f.serial;
        report_move(f);
        PrKitPlace place{};
        if (spec_.height) place.height = prKitPx(*spec_.height);
        if (spec_.flex) place.flex = *spec_.flex;
        prKitPlace(f.kit, strip, place);
        if (spec_.grow.value_or(false)) f.restyle_flex(strip, [](PrLayoutFlexStyle& flex) { flex.grow = 1; });
        f.remember(given_key(), strip);
        nodes_.clear();
        widths_.clear();
        for (const auto& tab : spec_.tabs) nodes_.push_back(declare_tab(f, strip, tab));
        // A click on a tab, or Left or Right on a focused one, selects it in the kit as the strip is declared. The game
        // hears of it, and the next round puts the tree's selection back until the game's next tree has the choice (v1:
        // src/view.cpp strip, "made through the model's select_tab").
        const std::uint64_t now = prKitTabsSelected(tabs_);
        // The kit selects the tab it dropped too: the move says so (tab_moved), and is not said twice.
        if (now == 0 || now == kNoTab || now == selected || moved_ == f.serial) return;
        for (const auto& tab : spec_.tabs) {
            if (tab.kit_id != now) continue;
            chosen_ = tab.id;
            say(f, "tab_chosen", tab.id);
        }
    }

    void laid_out(Frame& f) override {
        // A click on the selected tab chooses nothing in the kit; the game still hears of it (v1: the session menu
        // opens there, src/view.cpp routeSessionMenu, anchored on the active tab).
        const auto clicked = std::exchange(clicked_, {});
        if (!clicked.empty() && said_ != f.serial) say(f, "tab_clicked", clicked);
        // The keyboard never rests on a tab the tree does not select (v1: src/view.cpp keepFocusOnTheActiveTab), so the
        // next key steps from the one it does; and on none, where the game says it is not the strip's (`keys`). Not
        // while a press is held, nor in the frame that says a choice: the kit gives the pressed tab the keyboard before
        // its release chooses it, and the game's next tree is what judges that.
        const std::size_t focus = focused(f), at = spec_.selected();
        if (focus >= nodes_.size() || !press_.empty() || said_ == f.serial) return;
        if (!spec_.keys.value_or(true)) {
            prUiSetFocus(f.ui, kPrLayoutNodeNone);
        } else if (at < nodes_.size() && at != focus) {
            // Prax takes a focus asked for at the end of its next round: run that round now, or the next key would still
            // be routed from the tab before, and the next press's own focus replaced.
            prUiSetFocus(f.ui, nodes_[at]);
            f.again();
        }
    }

    bool event(Frame& f, const PrAppEvent& e) override {
        // Only the primary button presses a tab.
        if ((e.kind == PrAppEventKind_PointerDown || e.kind == PrAppEventKind_PointerUp) && e.pointer.button != 0) {
            return false;
        }
        switch (e.kind) {
        case PrAppEventKind_PointerDown: {
            const std::size_t at = tab_at(f, e.pointer.position);
            press_ = at < spec_.tabs.size() ? spec_.tabs[at].id : std::string();
            press_selected_ = at < spec_.tabs.size() && spec_.tabs[at].selected;
            dragged_ = false;
            // A press outside the strip takes the keyboard from it.
            if (at == spec_.tabs.size() && focused(f) < nodes_.size()) prUiSetFocus(f.ui, kPrLayoutNodeNone);
            return false;
        }
        case PrAppEventKind_PointerMove: {
            const std::size_t at = tab_at(f, e.pointer.position);
            if (at == spec_.tabs.size() || spec_.tabs[at].id != press_) dragged_ = true;
            return false;
        }
        case PrAppEventKind_PointerUp: {
            const std::size_t at = tab_at(f, e.pointer.position);
            if (!press_.empty() && press_selected_ && !dragged_ && at < spec_.tabs.size() && spec_.tabs[at].id == press_) {
                clicked_ = press_;
            }
            press_.clear();
            return false;
        }
        case PrAppEventKind_PointerCancel: press_.clear(); return false;
        case PrAppEventKind_KeyDown: return key_down(f, e);
        default: return false;
        }
    }

    // Left and Right alone, unmodified (caps lock aside): every other key goes on, and the strip keeps the keyboard.
    bool keyboard(const Frame& f, const PrAppEvent& e) const override {
        return e.kind == PrAppEventKind_KeyDown && has_keys(f) && arrow(e);
    }

    bool wants_frame(double) const override { return pulsing_; }

    void add_to(TabSpan& span) const override {
        for (std::size_t i = 0; i < spec_.tabs.size() && i < widths_.size(); ++i) {
            const auto& tab = spec_.tabs[i];
            span.measured = span.measured && widths_[i].has_value();
            span.left = span.right + tab.margin_left.value_or(0.0f);
            span.right = span.left + widths_[i].value_or(0.0f);
            if (i == spec_.selected()) {
                span.selected = true;
                return;
            }
        }
    }

    const std::string* selected_id() const override {
        const std::size_t at = spec_.selected();
        return at < spec_.tabs.size() ? &spec_.tabs[at].id : nullptr;
    }

    PrLayoutNode selected_node() const override {
        const std::size_t at = spec_.selected();
        return at < nodes_.size() ? nodes_[at] : kPrLayoutNodeNone;
    }

    bool holds(PrLayoutNode tab) const override { return std::find(nodes_.begin(), nodes_.end(), tab) != nodes_.end(); }

    const std::string& chosen_id() const override { return chosen_; }

    bool settled(const Frame& f) const override { return press_.empty() && said_ != f.serial; }

    bool received(std::uint64_t& kit_id, std::size_t& to) const override {
        if (dropped_.id == 0 || dropped_.kind != PrKitTabMoveKind_Received) return false;
        kit_id = dropped_.id;
        to = std::min<std::size_t>(dropped_.index, spec_.tabs.size());   // past the held empty tab is past the last
        return true;
    }

    const std::string* id_of(std::uint64_t kit_id) const override {
        for (const auto& tab : spec_.tabs) {
            if (tab.kit_id == kit_id) return &tab.id;
        }
        return nullptr;
    }

    void set_quiet(bool quiet) override { quiet_ = quiet; }

private:
    // The kit tab with the keyboard, or their number for none.
    std::size_t focused(const Frame& f) const {
        const PrLayoutNode focus = prUiFocus(f.ui);
        if (focus == kPrLayoutNodeNone) return nodes_.size();
        return static_cast<std::size_t>(std::find(nodes_.begin(), nodes_.end(), focus) - nodes_.begin());
    }

    // Whether the arrows are the strip's now: the game gives them to it, and one of its tabs has the keyboard. Asked of
    // each key, not only after a frame: a click gives a tab the keyboard whatever the game says.
    bool has_keys(const Frame& f) const { return spec_.keys.value_or(true) && focused(f) < nodes_.size(); }

    // The tab at a point, or their number for none, or where something lies over the strip.
    std::size_t tab_at(const Frame& f, PrVec2 p) const {
        const PrLayoutNode top = f.topmost(p);
        for (std::size_t i = 0; i < nodes_.size() && i < spec_.tabs.size(); ++i) {
            if (f.inside(top, nodes_[i])) return i;
        }
        return spec_.tabs.size();
    }

    static bool arrow(const PrAppEvent& e) {
        const auto held = e.modifiers & static_cast<PrAppModifierFlags>(~PrAppModifierFlag_CapsLock);
        return held == 0 && (e.keyboard.key == PrAppKey_Left || e.keyboard.key == PrAppKey_Right);
    }

    bool key_down(Frame& f, const PrAppEvent& e) {
        if (!has_keys(f) || !arrow(e)) return false;
        if (e.keyboard.repeat) return true;
        // Where the kit stops, the game says where the key goes (window_tabs.star, tab_navigation_wrap).
        const bool left = e.keyboard.key == PrAppKey_Left;
        const std::size_t at = spec_.selected();
        if (spec_.tabs.empty() || at != (left ? 0 : spec_.tabs.size() - 1)) return false;
        f.emit("{\"kind\":\"strip_end\",\"strip\":" + jl::json_escape(given_key()) + ",\"key\":\"" +
               (left ? "left" : "right") + "\"}");
        return true;
    }

    void say(Frame& f, const char* kind, const std::string& id) {
        f.emit(std::string("{\"kind\":\"") + kind + "\",\"strip\":" + jl::json_escape(given_key()) + ",\"id\":" +
               jl::json_escape(id) + "}");
        said_ = f.serial;
    }

    // The strip's kit tabs hold exactly the tree's, in its order, then the empty tab; the tree's selected tab is
    // selected, or the empty tab when it selects none (v1: src/view.cpp syncTabs).
    void sync_tabs(std::uint64_t selected) {
        if (tabs_ == nullptr) tabs_ = prKitTabsCreate();
        std::vector<std::uint64_t> ids;
        for (const auto& t : spec_.tabs) ids.push_back(t.kit_id);
        ids.push_back(kNoTab);
        for (std::uint32_t i = prKitTabsCount(tabs_); i-- > 0;) {
            const std::uint64_t id = prKitTabsAt(tabs_, i);
            if (std::find(ids.begin(), ids.end(), id) == ids.end()) prKitTabsRemove(tabs_, id);
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const auto at = static_cast<std::uint32_t>(i);
            if (prKitTabsAt(tabs_, at) == ids[i]) continue;
            if (prKitTabsIndex(tabs_, ids[i]) == prKitTabsCount(tabs_)) {
                prKitTabsInsert(tabs_, ids[i], at);
            } else {
                prKitTabsMove(tabs_, tabs_, ids[i], at);
            }
        }
        prKitTabsSelect(tabs_, selected != 0 ? selected : kNoTab);
    }

    // A drop within a reorderable strip is applied by the kit as the strip is declared and not reported: it is read
    // back from the kit's order (v1: src/view.cpp mirrorMove). The next round puts the tree's order back until the
    // game's next tree has the move.
    void report_move(Frame& f) {
        std::vector<std::uint64_t> shown;
        for (std::uint32_t i = 0; i < prKitTabsCount(tabs_); ++i) {
            if (prKitTabsAt(tabs_, i) != kNoTab) shown.push_back(prKitTabsAt(tabs_, i));
        }
        const std::size_t n = spec_.tabs.size();
        if (shown.size() != n) return;
        std::size_t lo = 0;
        while (lo < n && shown[lo] == spec_.tabs[lo].kit_id) ++lo;
        if (lo == n) return;
        std::size_t hi = n - 1;
        while (hi > lo && shown[hi] == spec_.tabs[hi].kit_id) --hi;
        // One tab moved: from the first differing place to the last, or from the last to the first.
        const bool down = shown[lo] != spec_.tabs[hi].kit_id;
        const std::size_t from = down ? lo : hi, to = down ? hi : lo;
        std::string order;
        for (const auto& t : spec_.tabs) order += (order.empty() ? "" : ",") + jl::json_escape(t.id);
        f.emit("{\"kind\":\"tab_moved\",\"strip\":" + jl::json_escape(given_key()) + ",\"id\":" +
               jl::json_escape(spec_.tabs[from].id) + ",\"to\":" + std::to_string(to) + ",\"order\":[" + order + "]}");
        said_ = moved_ = f.serial;
        dragged_ = true;
    }

    PrLayoutNode declare_tab(Frame& f, PrLayoutNode strip, const TabSpec& spec) {
        const PrLayoutNode tab = prKitTab(f.kit, strip, PrKitTab{.id = spec.kit_id, .disabled = false});
        std::optional<PrColor> fill = spec.background;
        if (spec.pulse) {
            pulsing_ = f.idle_animation(spec.pulse->battery_idle_seconds, since_s_);
            fill = pulsing_ ? spec.pulse->at(f.time_s, since_s_, prUiDisplay(f.ui).headroom) : spec.pulse->still();
        }
        const bool quiet = quiet_ && !spec.selected;
        if (fill || spec.radius || !spec.bottom_rule || quiet) {
            f.restyle_decoration(tab, [&](PrLayoutDecorationStyle& decoration) {
                if (quiet) {
                    decoration.background = {};
                    decoration.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_None;
                }
                if (fill) decoration.background = prColor16FromColor(*fill);
                if (spec.radius) {
                    for (auto& corner : decoration.radii) corner = prLayoutLengthPx(*spec.radius);
                }
                if (!spec.bottom_rule) decoration.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_None;
            });
        }
        PrKitPlace place{};
        if (spec.height) place.height = prKitPx(*spec.height);
        if (spec.margin_left) place.margin.left = *spec.margin_left;
        if (spec.align) place.align = *spec.align;
        f.remember("tab:" + spec.id, tab);
        const bool captioned = spec.label && spec.caption;
        PrLayoutNode column = tab;
        if (captioned) {
            PrKitBoxStyle style{};
            style.direction = PrKitDirection_Column;
            style.align = PrKitAlign_Start;
            column = prKitBox(f.kit, tab, PrKitBox{}, style);
        }
        if (spec.label) (void)spec.label->declare(f, column, key_of("label"), "tab:" + spec.id + ":label");
        const float caption = captioned ? declare_caption(f, column, spec) : 0.0f;
        std::optional<float> width;
        if (spec.label && !spec.reserve.empty()) {
            float widest = caption;
            for (const auto role : spec.reserve) widest = std::max(widest, f.advance(spec.label->text, role));
            width = widest + f.sides(tab);
            place.width = prKitPx(*width);
        }
        widths_.push_back(width);
        prKitPlace(f.kit, tab, place);
        return tab;
    }

    // The small button under a tab's title (v1: src/view.cpp accountDropdown). Its width with its icon is returned.
    float declare_caption(Frame& f, PrLayoutNode column, const TabSpec& tab) {
        const CaptionSpec& spec = *tab.caption;
        const std::string name = "tab:" + tab.id + ":caption";
        PrKitButton control{};
        control.key = key_of(name);
        PrKitButtonStyle style{};
        style.variant = PrKitButtonVariant_Ghost;
        style.size = PrKitControlSize_Sm;
        const PrLayoutNode button = prKitButton(f.kit, column, control, style);
        if (spec.height) {
            PrKitPlace place{};
            place.height = prKitPx(*spec.height);
            prKitPlace(f.kit, button, place);
        }
        if (spec.fill) {
            f.restyle_decoration(button, [&](PrLayoutDecorationStyle& d) { d.background = prColor16FromColor(*spec.fill); });
        }
        f.remember(name, button, spec.label.text);
        (void)spec.label.declare(f, button, key_of("label"), name + ":label");
        const float icon = spec.icon_size.value_or(0.0f);
        if (icon > 0.0f) {
            prKitIcon(f.kit, button, PrKitIcon{.key = 0, .icon = PrStudioIconKind_ChevronDown},
                      PrKitIconStyle{.size = icon, .tone = spec.label.tone.value_or(PrKitTone_Auto), ._pad = {}});
        }
        if (prKitActivated(f.kit, button)) say(f, "tab_caption", tab.id);
        const auto record = prLayoutStyleRecord(f.tree, prLayoutTreeFrameStyle(f.tree, button));
        const auto flex = prLayoutFlexStyleRecord(f.tree, record.groups[PrLayoutGroup_Flex]);
        return f.advance(spec.label.text, spec.label.role.value_or(PrKitTextRole_Body)) + f.sides(button) + icon +
               prLayoutUnitToPx(prLayoutWordPxValue(flex.columnGap.bits));
    }

    Spec spec_, next_;
    PrKitTabs* tabs_ = nullptr;
    std::vector<PrLayoutNode> nodes_;   // the last round's tabs, in the tree's order
    std::vector<std::optional<float>> widths_;   // theirs, where the tree reserves them
    std::string chosen_;                // the tab the kit last chose
    PrKitTabMove dropped_{};            // the tab that left a strip for this one, or this one for none, this round
    bool quiet_ = false;
    std::string since_id_;              // the selected tab, and since when
    bool pulsing_ = false;      // the selected tab's fill moved in the last round
    double since_s_ = 0.0;
    std::string press_;                 // the tab a held press began on, empty for none
    bool press_selected_ = false;
    bool dragged_ = false;              // that press left its tab, or moved one
    std::string clicked_;               // the selected tab, pressed and released with no drag, until laid_out
    std::uint64_t said_ = 0;            // the frame that last reported a choice or a move
    std::uint64_t moved_ = 0;           // the frame that last reported a move
};

}  // namespace

std::unique_ptr<Element> make_tab_strip() { return std::make_unique<TabStrip>(); }

}  // namespace nexus::app::window_prax
