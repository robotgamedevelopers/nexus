#include "text_field.h"

#include "kit_names.h"
#include "place.h"

#include "pr/kit_input.h"
#include "pr/ui_text_edit.h"

#include <algorithm>
#include <utility>

namespace nexus::app::window_prax {

namespace {

class TextField final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        return r.text(node, "text", next_.text, where) && r.text(node, "placeholder", next_.placeholder, where) &&
               r.choice(node, "size", kSizes, next_.size, where) && r.number(node, "focus", 0, 9e15, next_.focus, where) &&
               next_.place.read(r, node, where);
    }

    void commit() override {
        // The game's echo of an edit may be older than what was typed since: only a text it was not told is taken.
        if (next_.text != spec_.text) {
            const auto echo = std::find(said_.begin(), said_.end(), next_.text);
            if (echo != said_.end()) {
                said_.erase(said_.begin(), echo + 1);
            } else {
                text_ = next_.text;
                said_.clear();
            }
        }
        if (next_.focus && next_.focus != spec_.focus) focus_ = true;
        spec_ = std::move(next_);
        next_ = {};
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        PrKitTextField field{};
        field.key = ui_key();
        field.text = view_of(text_);
        field.placeholder = view_of(spec_.placeholder);
        PrKitFieldStyle style{};
        if (spec_.size) style.size = *spec_.size;
        const PrLayoutNode edit = edit_ = prKitTextField(f.kit, parent, field, style);
        if (spec_.place.any) prKitPlace(f.kit, edit, spec_.place.kit);
        f.remember(given_key(), edit, text_);
        if (std::exchange(focus_, false)) {
            prUiSetFocus(f.ui, edit);
            prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{0, static_cast<std::uint32_t>(text_.size())});
        }
        PrStringView changed{};
        if (prKitTextChanged(f.kit, edit, &changed)) {
            text_.assign(changed.data, changed.size);
            said_.push_back(text_);
            if (said_.size() > 64) said_.erase(said_.begin());   // a game that takes none of them
            f.emit("{\"kind\":\"text_changed\",\"key\":" + jl::json_escape(given_key()) + ",\"text\":" +
                   jl::json_escape(text_) + "}");
        }
    }

    // One line: Enter, Tab and Escape are never its own, and the game had them first.
    bool keyboard(const Frame& f, const PrAppEvent& e) const override {
        if (!f.has_keyboard(edit_)) return false;
        const bool key = e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp;
        return !key || (e.keyboard.key != PrAppKey_Enter && e.keyboard.key != PrAppKey_Tab &&
                        e.keyboard.key != PrAppKey_Escape);
    }

private:
    struct Spec {
        std::string text, placeholder;
        std::optional<PrKitControlSize> size;
        std::optional<double> focus;
        PlaceSpec place;
    };
    Spec spec_, next_;
    std::string text_;   // what the field holds
    std::vector<std::string> said_;   // the texts the game was told and has not given back yet, oldest first
    PrLayoutNode edit_ = kPrLayoutNodeNone;
    bool focus_ = false;
};

}  // namespace

std::unique_ptr<Element> make_text_field() { return std::make_unique<TextField>(); }

}  // namespace nexus::app::window_prax
