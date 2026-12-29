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
               r.flag(node, "copies", next_.copies, where) &&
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
        // Known by the field's name past its element: a field that comes back takes no keyboard, only a new ask does.
        const auto asked = f.kept<double>("text_field.focus." + given_key());
        if (spec_.focus && *spec_.focus != *asked) {
            *asked = *spec_.focus;
            prUiSetFocus(f.ui, edit);
            prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{0, static_cast<std::uint32_t>(text_.size())});
        }
        PrStringView changed{};
        if (prKitTextChanged(f.kit, edit, &changed)) {
            text_.assign(changed.data, changed.size);
            say(f);
        }
        if (const auto caret = std::exchange(place_caret_, std::nullopt)) {
            prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{*caret, *caret});
        }
    }

    engine::KeyHolder key_part() const override { return engine::KeyHolder::FindBar; }
    bool keys_open(const Frame& f) const override { return f.has_keyboard(edit_); }

    // Text, and the keys that edit a line: the keys that move and delete, with whatever is held; the letters of the edits
    // with Command or Control, a copy and a cut with nothing beside it, as event() takes them (the kit's cut deletes with
    // anything held, and here copies nothing); a character with nothing but Shift. Every other key is the window's.
    bool keyboard(const Frame& f, const PrAppEvent& e) const override {
        if (!f.has_keyboard(edit_)) return false;
        if (e.kind != PrAppEventKind_KeyDown && e.kind != PrAppEventKind_KeyUp) return true;
        const bool held = (e.modifiers & ~(PrAppModifierFlag_CapsLock | PrAppModifierFlag_Shift)) != 0;
        switch (e.keyboard.key) {
        case PrAppKey_Left: case PrAppKey_Right: case PrAppKey_Home: case PrAppKey_End: case PrAppKey_Backspace:
        case PrAppKey_Delete: return true;
        case PrAppKey('A'): case PrAppKey('V'): case PrAppKey('Z'):
            return !held || (e.modifiers & (PrAppModifierFlag_Super | PrAppModifierFlag_Control)) != 0;
        case PrAppKey('C'): case PrAppKey('X'): return !held || command_alone(e);
        case PrAppKey_Up: case PrAppKey_Down: return !held;
        default: return !held && e.keyboard.key >= PrAppKey(32) && e.keyboard.key < PrAppKey(127);
        }
    }

    // Copy and cut are taken before the kit has them: its clipboard is a window's of its own, and this one has none, so
    // that a cut there would only delete.
    bool event(Frame& f, const PrAppEvent& e) override {
        if (e.kind != PrAppEventKind_KeyDown || !f.has_keyboard(edit_)) return false;
        const bool cut = e.keyboard.key == PrAppKey('X');
        if ((!cut && e.keyboard.key != PrAppKey('C')) || !command_alone(e)) return false;
        if (!cut && !spec_.copies.value_or(true)) return false;   // the game has something else to copy
        const auto range = prUiTextEditSelection(f.ui, edit_);
        const std::size_t from = std::min<std::size_t>(std::min(range.anchor, range.caret), text_.size());
        const std::size_t to = std::min<std::size_t>(std::max(range.anchor, range.caret), text_.size());
        if (from == to) return false;   // nothing of the field's: the transcript's selection may be meant
        if (e.keyboard.repeat || !f.edits().copy_text(std::string_view(text_).substr(from, to - from)) || !cut) return true;
        text_.erase(from, to - from);
        place_caret_ = static_cast<std::uint32_t>(from);
        say(f);
        return true;
    }

private:
    static bool command_alone(const PrAppEvent& e) {
        const auto held = static_cast<PrAppModifierFlags>(e.modifiers & ~PrAppModifierFlag_CapsLock);
        return held == PrAppModifierFlag_Super || held == PrAppModifierFlag_Control;
    }

    void say(Frame& f) {
        said_.push_back(text_);
        if (said_.size() > 64) said_.erase(said_.begin());   // a game that takes none of them
        f.emit("{\"kind\":\"text_changed\",\"key\":" + jl::json_escape(given_key()) + ",\"text\":" +
               jl::json_escape(text_) + "}");
    }

    struct Spec {
        std::string text, placeholder;
        std::optional<PrKitControlSize> size;
        std::optional<double> focus;
        std::optional<bool> copies;   // off: a copy is left to the window, whatever is selected here
        PlaceSpec place;
    };
    Spec spec_, next_;
    std::string text_;   // what the field holds
    std::vector<std::string> said_;   // the texts the game was told and has not given back yet, oldest first
    PrLayoutNode edit_ = kPrLayoutNodeNone;
    std::optional<std::uint32_t> place_caret_;
};

}  // namespace

std::unique_ptr<Element> make_text_field() { return std::make_unique<TextField>(); }

}  // namespace nexus::app::window_prax
