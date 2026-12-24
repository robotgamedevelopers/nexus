#include "selector.h"

#include "label.h"
#include "pulse.h"

#include "pr/kit_button.h"

#include "app/window/session_menu.h"

#include <algorithm>
#include <set>
#include <utility>

namespace nexus::app::window_prax {

namespace {

struct Row {
    std::string id, text, mark;
    bool selected = false;
};

class Selector final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        if (!r.number(node, "visible_rows", 1, 100000, next_.visible, where) ||
            !r.length(node, "row_height", next_.row_height, where) || !r.length(node, "heading_gap", next_.heading_gap, where) ||
            !r.length(node, "row_gap", next_.row_gap, where) || !r.length(node, "text_max", next_.text_max, where) ||
            !r.length(node, "radius", next_.radius, where) || !r.color(node, "selected_fill", next_.fill, where) ||
            !label(r, node, "label", next_.label, where) || !label(r, node, "selected_label", next_.selected_label, where) ||
            !read_headings(r, node, where) || !read_rows(r, node, where)) {
            return false;
        }
        if (const auto* pulse = Reader::field(node, "selected")) {
            if (!next_.pulse.emplace().read(r, *pulse, where + ".selected")) return false;
        }
        return next_.row_height ? true : r.fail(where + " has no row_height");
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        std::size_t lit = spec_.rows.size();
        for (std::size_t i = 0; i < spec_.rows.size(); ++i) {
            if (spec_.rows[i].selected) lit = i;
        }
        const std::string lit_id = lit < spec_.rows.size() ? spec_.rows[lit].id : std::string();
        if (since_id_ != lit_id || !seen_) {
            since_id_ = lit_id;
            since_s_ = f.time_s;
            seen_ = true;
        }
        pulsing_ = spec_.pulse && lit < spec_.rows.size() && f.idle_animation(spec_.pulse->battery_idle_seconds, since_s_);
        scroll(lit < spec_.rows.size() ? lit : 0);
        for (std::size_t i = 0; i < spec_.headings.size(); ++i) {
            const std::string name = given_key() + ":heading:" + std::to_string(i);
            (void)spec_.headings[i].declare(f, parent, key_of(name), name);
        }
        const std::size_t end = std::min(spec_.rows.size(), top_ + shown());
        for (std::size_t i = top_; i < end; ++i) declare_row(f, parent, spec_.rows[i], i == top_);
    }

    bool wants_frame(double) const override {
        return pulsing_;
    }

private:
    struct Spec {
        std::vector<LabelSpec> headings;
        std::vector<Row> rows;
        std::optional<double> visible;
        std::optional<float> row_height, heading_gap, row_gap, text_max, radius;
        std::optional<PrColor> fill;
        std::optional<PulseSpec> pulse;
        LabelSpec label, selected_label;
    };

    static bool label(Reader& r, const JsonValue& node, const char* name, LabelSpec& out, const std::string& where) {
        const auto* spec = Reader::field(node, name);
        return spec == nullptr || out.read(r, *spec, where + "." + name);
    }

    bool read_headings(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* list = Reader::field(node, "headings");
        if (list == nullptr) return true;
        const auto* items = list->as_array();
        if (items == nullptr) return r.fail(where + ".headings is not a list");
        for (std::size_t i = 0; i < items->size(); ++i) {
            if (!next_.headings.emplace_back().read(r, (*items)[i], where + ".headings[" + std::to_string(i) + "]")) return false;
        }
        return true;
    }

    bool read_rows(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* list = Reader::field(node, "rows");
        if (list == nullptr) return true;
        const auto* items = list->as_array();
        if (items == nullptr) return r.fail(where + ".rows is not a list");
        std::set<std::string> ids;
        for (std::size_t i = 0; i < items->size(); ++i) {
            const std::string at = where + ".rows[" + std::to_string(i) + "]";
            Row row;
            std::optional<bool> selected;
            if (!r.text((*items)[i], "id", row.id, at) || !r.text((*items)[i], "text", row.text, at) ||
                !r.text((*items)[i], "mark", row.mark, at) || !r.flag((*items)[i], "selected", selected, at)) {
                return false;
            }
            if (row.id.empty()) return r.fail(at + " has no id");
            if (!ids.insert(row.id).second) return r.fail(where + " holds the row '" + row.id + "' twice");
            row.selected = selected.value_or(false);
            next_.rows.push_back(std::move(row));
        }
        return true;
    }

    std::size_t shown() const {
        return spec_.visible ? static_cast<std::size_t>(*spec_.visible) : std::max<std::size_t>(1, spec_.rows.size());
    }

    // v1: "the rows scroll, the first shown moved only as far as keeps the highlighted one in sight".
    void scroll(std::size_t lit) {
        const std::size_t room = shown();
        if (spec_.rows.size() <= room) {
            top_ = 0;
            return;
        }
        if (lit < top_) top_ = lit;
        if (lit >= top_ + room) top_ = lit + 1 - room;
        top_ = std::min(top_, spec_.rows.size() - room);
    }

    void declare_row(Frame& f, PrLayoutNode parent, const Row& row, bool first) {
        const std::string name = given_key() + ":row:" + row.id;
        PrKitButtonStyle style{};
        style.variant = PrKitButtonVariant_Ghost;
        PrKitButton button{};
        button.key = key_of(name);
        const PrLayoutNode node = prKitButton(f.kit, parent, button, style);
        PrKitPlace place{};
        place.height = prKitPx(*spec_.row_height);
        place.margin.top = (first ? spec_.headings.empty() ? 0.0f : spec_.heading_gap.value_or(0.0f) : spec_.row_gap.value_or(0.0f));
        place.align = PrKitAlign_Stretch;
        prKitPlace(f.kit, node, place);
        LabelSpec words = row.selected ? spec_.selected_label : spec_.label;
        const PrKitTextRole role = spec_.label.role.value_or(PrKitTextRole_Body);
        const std::string mark = row.mark.empty() ? std::string() : row.mark + " ";
        words.text = mark + row.text;
        if (spec_.text_max) {
            words.text = mark + window::ellipsize(row.text, *spec_.text_max - (mark.empty() ? 0.0f : f.advance(mark, role)),
                                                  [&](std::string_view t) { return f.advance(t, role); });
        }
        (void)words.declare(f, node, key_of("label"), name + ":label");
        f.remember(name, node, words.text);
        if (row.selected) {
            const auto fill = spec_.pulse ? std::optional<PrColor>(pulsing_ ? spec_.pulse->at(f.time_s, since_s_, prUiDisplay(f.ui).headroom)
                                                                         : spec_.pulse->still())
                                          : spec_.fill;
            f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
                if (fill) d.background = prColor16FromColor(*fill);
                d.outlineWidth = prLayoutUnitFromPx(0);
                if (spec_.radius) {
                    for (auto& corner : d.radii) corner = prLayoutLengthPx(*spec_.radius);
                }
            });
        }
        if (prKitActivated(f.kit, node)) {
            f.emit("{\"kind\":\"row_picked\",\"list\":" + jl::json_escape(given_key()) + ",\"row\":" + jl::json_escape(row.id) + "}");
        }
    }

    Spec spec_, next_;
    std::size_t top_ = 0;      // the first row shown
    std::string since_id_;     // the lit row, and since when
    double since_s_ = 0.0;
    bool seen_ = false;
    bool pulsing_ = false;     // the lit row breathes; on a battery it stops, as the selected tab does
};

}  // namespace

std::unique_ptr<Element> make_selector() { return std::make_unique<Selector>(); }

}  // namespace nexus::app::window_prax
