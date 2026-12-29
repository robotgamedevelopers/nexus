// Who gets a key: the one order, asked by the window's host (window_host.cpp) for every key, release, text, composition
// and paste, and by everything that draws (app/window_prax: PraxWindow gives an element only what hears() says).
//
// What is open claims the keys; the first in the order holds them, and nobody else is told. A press stays its holder's:
// its repeats, its release and the text it types go to whoever held the keys when it went down, or to nobody once that is
// no longer the holder. So what is typed while a secret's field has the keys reaches that field and nothing else, though its card goes meanwhile.
//
// The model: app/engine/models/EngineWindowKeys.tla, bound by window_keys_walk.cpp through the real host.
#pragma once

#include "app/engine/window_keys.h"
#include "core/interface/interface.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>

namespace nexus::app::engine {

// In order: each comes before all below it.
enum class KeyHolder : std::uint8_t {
    Lock,          // the window is locked
    Help,          // /help's sheet, which stands over any other card (v1.0.80 src/view.cpp openModal)
    Secret,        // the field a secret or a sign-in's code is typed into
    Card,          // another card: the archive question, a page of the vault
    Lost,          // the Disconnected card
    Picker,        // the models, the efforts, the archived sessions, the accounts (window_picker.h)
    HandMenu,      // a menu or popup still drawn by hand
    SessionMenu,
    ImageMenu,
    Page,          // a dashboard's web page
    FindBar,
    Terminal,
    Prompt,
    Window         // nothing is typed into: the window's own keys alone
};
inline constexpr std::size_t kKeyHolders = 14;

constexpr const char* key_holder_name(KeyHolder h) {
    constexpr std::array<const char*, kKeyHolders> names{"lock", "help", "secret", "card", "lost", "picker", "hand_menu", "session_menu",
                                                         "image_menu", "page", "find_bar", "terminal", "prompt", "window"};
    return names[static_cast<std::size_t>(h)];
}

// What is open now, each by its place in the order. Window is always open.
class KeysOpen {
public:
    void set(KeyHolder h, bool open = true) noexcept { open_[static_cast<std::size_t>(h)] = open; }
    bool operator[](KeyHolder h) const noexcept { return h == KeyHolder::Window || open_[static_cast<std::size_t>(h)]; }
    KeyHolder holder() const noexcept {
        for (std::size_t i = 0; i + 1 < kKeyHolders; ++i) {
            if (open_[i]) return static_cast<KeyHolder>(i);
        }
        return KeyHolder::Window;
    }

private:
    std::array<bool, kKeyHolders> open_{};
};

// The tab in front has the keys, and with it the window's own bindings, which come before what is typed into the tab.
constexpr bool tab_has_keys(KeyHolder h) { return h >= KeyHolder::Page; }

// Whether a part of the window is told of a key while `holder` has the keys. Beside the holder itself, while a tab has
// them: the window's own parts (the strip's arrows), and the session menu, which its keys open.
constexpr bool hears_keys(KeyHolder part, KeyHolder holder) {
    return part == holder || (tab_has_keys(holder) && (part == KeyHolder::Window || part == KeyHolder::SessionMenu));
}

class KeyOrder {
public:
    struct Route {
        bool deliver = true;   // false: nobody gets it
        bool bindings = false;   // not the holder's to have, but the window's own bindings may answer it (a held tab key)
    };

    KeyHolder holder() const noexcept { return holder_; }

    // What is open changed, or may have. The holder that lost the keys, if one did: what it holds down is let go.
    std::optional<KeyHolder> update(const KeysOpen& open) {
        const KeyHolder now = open.holder();
        if (now == holder_) return std::nullopt;
        const KeyHolder before = holder_;
        holder_ = now;
        return before;
    }

    // A key, a release, a text or a paste; any other input is not asked about. Call update() first.
    Route route(const core::interface::Input& input) {
        using core::interface::InputKind;
        switch (input.kind) {
        case InputKind::key_down: {
            const auto id = key_id(input);
            after_composition_.reset();
            if (input.repeated) {
                const auto held = pressed_.find(id);
                if (held != pressed_.end() && held->second != holder_) {
                    typed_by_ = types(input) ? held->second : std::optional<KeyHolder>();
                    return {false, tab_has_keys(holder_) && held->second > KeyHolder::HandMenu};
                }
            }
            pressed_[id] = holder_;
            typed_by_ = types(input) ? holder_ : std::optional<KeyHolder>();
            return {};
        }
        case InputKind::key_up: {
            typed_by_.reset();   // what a press types comes before any release
            const auto held = pressed_.find(key_id(input));
            if (held == pressed_.end()) return {};
            const KeyHolder owner = held->second;
            pressed_.erase(held);
            // Command let go is said to whoever has the keys: a menu follows the tab keys until then.
            return {owner == holder_ || is_modifier(input), false};
        }
        case InputKind::text: {
            if (input.composing) {
                if (!composing_) composing_ = typed_by_.value_or(holder_);
                const KeyHolder owner = *composing_;
                after_composition_.reset();
                if (input.text.empty()) {   // over: what it came to is the next text
                    composing_.reset();
                    after_composition_ = owner;
                }
                typed_by_.reset();
                return {owner == holder_, false};
            }
            KeyHolder owner = holder_;
            if (composing_) owner = *composing_;
            else if (after_composition_) owner = *after_composition_;
            else if (typed_by_) owner = *typed_by_;
            composing_.reset();
            after_composition_.reset();
            typed_by_.reset();
            return {owner == holder_, false};
        }
        case InputKind::paste:
            typed_by_.reset();
            after_composition_.reset();
            return {};
        case InputKind::pointer_down:
        case InputKind::pointer_up:
        case InputKind::pointer_move:
        case InputKind::pointer_cancel:
        case InputKind::pointer_leave:
        case InputKind::scroll:
        case InputKind::focus:
        case InputKind::resize:
        case InputKind::drop: return {};
        }
        return {};
    }

    // The press just routed opened the holder of now (a key that opens the session menu): it is its press.
    void adopt(const core::interface::Input& input) {
        pressed_[key_id(input)] = holder_;
        if (typed_by_) typed_by_ = holder_;
    }

    // The window lost the keyboard: no release of what is held comes to it.
    void let_go() {
        pressed_.clear();
        composing_.reset();
        after_composition_.reset();
        typed_by_.reset();
    }

private:
    // Whether a text may follow the press. Return, Escape and the arrows send none.
    static bool types(const core::interface::Input& e) { return !is_modifier(e) && key_may_type(e); }
    static std::uint64_t key_id(const core::interface::Input& e) {
#if defined(__APPLE__)
        return e.key_code;   // always there, and 0 is the A key
#else
        return e.key_code != 0 ? e.key_code : (std::uint64_t{1} << 32) | e.key_sym;
#endif
    }
    // Shift, Control, Alt, Super and the locks: X11's names, which core uses on a Mac too, and Windows' virtual keys.
    static bool is_modifier(const core::interface::Input& e) {
#if defined(_WIN32)
        return (e.key_sym >= 0x10u && e.key_sym <= 0x12u) || e.key_sym == 0x5Bu || e.key_sym == 0x5Cu ||
               (e.key_sym >= 0xA0u && e.key_sym <= 0xA5u);
#else
        return e.key_sym >= 0xFFE1u && e.key_sym <= 0xFFEEu;
#endif
    }

    KeyHolder holder_ = KeyHolder::Window;
    std::map<std::uint64_t, KeyHolder> pressed_;     // the keys held down, each with whose press it was
    std::optional<KeyHolder> typed_by_;              // whose press the next text comes from; none once it came
    std::optional<KeyHolder> composing_;             // whose composition is under way
    std::optional<KeyHolder> after_composition_;     // whose just ended: its text comes next
};

}  // namespace nexus::app::engine
