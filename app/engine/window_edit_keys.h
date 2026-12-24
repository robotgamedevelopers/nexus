// Mac mode: the editing keys of a text field on a PC keyboard, as on a Mac by key position. v1.0.80's src/edit_keys.h,
// carried over core's input in place of the toolkit's. The setting is ui_flags.mac_mode, on as shipped (window_config.star
// mac_mode); it changes nothing on macOS.
//
// The toolkit's text area reads its keys as a Mac does on every platform: Super is Command (select all, copy, cut,
// paste, undo, Shift redo; arrows to the line's and the text's ends), and Alt or Control step by word. So on a PC:
//   - mac mode on: a key held with Alt reaches the field as with Super, and one held with Super as with Alt; a letter's
//     editing act held with Control (A, C, X, V, Z, Y) does nothing. Control with an arrow, Backspace or Delete steps
//     by word.
//   - mac mode off: Control edits, Control+Y redoes, and a key held with Alt or Super edits nothing.
// The window's bindings and the prompt's own keys (ui_keys) go first and are never changed here: only a key none of them
// took is asked about.
#pragma once

#include "app/engine/window_keys.h"
#include "core/interface/interface.h"

#include <cstdint>
#include <string>

namespace nexus::app::engine {

struct EditKey {
    enum class Do : std::uint8_t {
        Pass,      // on to the field as it came
        Rewrite,   // on to the field with `modifiers` in place of its own
        Drop,      // taken: nothing edits
    };
    Do what = Do::Pass;
    std::uint32_t modifiers = 0;
};

inline bool editing_letter(const std::string& key) {
    return key == "A" || key == "C" || key == "X" || key == "V" || key == "Z" || key == "Y";
}

inline bool editing_key(const std::string& key) {
    return editing_letter(key) || key == "ArrowLeft" || key == "ArrowRight" || key == "ArrowUp" || key == "ArrowDown" ||
           key == "Home" || key == "End" || key == "Backspace" || key == "Delete";
}

// What a focused text field gets for the key.
inline EditKey edit_key(const core::interface::Input& input, bool mac_mode, KeyPlatform platform = kHostKeyPlatform) {
    namespace mod = core::interface::mod;
    using Do = EditKey::Do;
    const std::string key = key_name(input, platform);
    if (platform == KeyPlatform::Mac || !editing_key(key)) return {};
    const std::uint32_t caps = input.modifiers & mod::caps_lock;
    const std::uint32_t held = input.modifiers & ~mod::caps_lock;
    const bool alt = (held & mod::alt) != 0;
    const bool super = (held & mod::super) != 0;
    if (mac_mode) {
        if ((held & mod::control) != 0 && editing_letter(key)) return {Do::Drop, 0};
        if (!alt && !super) return {};
        std::uint32_t mapped = held & ~(mod::alt | mod::super);
        if (alt) mapped |= mod::super;
        if (super) mapped |= mod::alt;
        return {Do::Rewrite, mapped | caps};
    }
    if (alt || super) return {Do::Drop, 0};
    if (key == "Y" && held == mod::control) return {Do::Rewrite, mod::control | mod::shift | caps};
    return {};
}

// Whether these modifiers with C copy the transcript's selection, which is no text field's: Command or Control on a Mac;
// on a PC keyboard the mode's editing key, Alt with mac mode on and Control with it off.
inline bool output_copy_modifiers(std::uint32_t modifiers, bool mac_mode, KeyPlatform platform = kHostKeyPlatform) {
    namespace mod = core::interface::mod;
    const std::uint32_t held = modifiers & ~mod::caps_lock;
    if (platform == KeyPlatform::Mac) return held == mod::super || held == mod::control;
    return held == (mac_mode ? mod::alt : mod::control);
}

}  // namespace nexus::app::engine
