#include "text_field.h"

#include "kit_names.h"
#include "place.h"

#include "pr/kit_input.h"
#include "pr/ui_text_edit.h"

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
        // The game's own echo of an edit is older than what was typed since: only a text it changed is taken.
        if (next_.text != spec_.text && next_.text != said_) text_ = next_.text;
        if (next_.text == text_) said_ = text_;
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
        const PrLayoutNode edit = prKitTextField(f.kit, parent, field, style);
        if (spec_.place.any) prKitPlace(f.kit, edit, spec_.place.kit);
        f.remember(given_key(), edit, text_);
        if (std::exchange(focus_, false)) {
            prUiSetFocus(f.ui, edit);
            prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{0, static_cast<std::uint32_t>(text_.size())});
        }
        PrStringView changed{};
        if (prKitTextChanged(f.kit, edit, &changed)) {
            text_.assign(changed.data, changed.size);
            said_ = text_;
            f.emit("{\"kind\":\"text_changed\",\"key\":" + jl::json_escape(given_key()) + ",\"text\":" +
                   jl::json_escape(text_) + "}");
        }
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
    std::string said_;   // the last text the game was told
    bool focus_ = false;
};

}  // namespace

std::unique_ptr<Element> make_text_field() { return std::make_unique<TextField>(); }

}  // namespace nexus::app::window_prax
