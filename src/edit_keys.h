// Mac mode: the editing keys of a text field (the prompt, the find bar, a dialog's field, a native tab's text area) on a
// PC keyboard, as on a Mac by key position (Glenn, 2026-12-02: "I would like a mode personally (mac mode), where on
// windows and PC, all editing uses ALT instead of CTRL", "so it feels the same", "Make it on by default.").
//
// The setting is ui_flags.mac_mode (policy/rules/config.json, on by default; a person turns it off in their layer,
// `nexus_ui` set `ui_flags.mac_mode` false, live at the next frame). It changes nothing on macOS and iPad.
//
// Prax's text area reads its keys as a Mac does on every platform (pr/text_edit_command.h prTextEditCommandFromKey):
// Super is the Mac's Command (select all, copy, cut, paste, undo, Shift redo; arrows to the line's and the text's ends),
// and Alt or Control step by word. On a PC keyboard the key just left of space is Alt and the one left of that is the
// Windows (Super) key (style.h kCommand, kOption), so:
//   - mac mode on: a key held with Alt reaches the field as with Super (Command), and one held with Super as with Alt
//     (Option); a letter's editing act held with Control (A, C, X, V, Z, Y) does nothing, as Control does not edit on
//     a Mac. Control with an arrow, Backspace or Delete steps by word, as it does in nexus on macOS (Prax).
//   - mac mode off: a PC's text field. Control edits (Prax reads it as such), Control+Y redoes; a key held with Alt or
//     Super does no editing.
// Nexus's own keys go first and are never changed here: every window shortcut (tab switching on Command+Left/Right,
// the transcript's top and bottom on Command+Up/Down, clearing the prompt on Command+Backspace/Delete), and in the
// prompt the ui_keys it captures itself (paste, copy and cut of a quote, send, queue, remove attachment), exactly as
// on macOS, where those captures route ahead of the text area (pr/ui.h prUiKeyCaptured).
#pragma once

#include <string_view>

#include "pr/app_input.h"

namespace nexus {

// What becomes of a key bound for a focused text field.
enum class EditKeyAction {
    Pass,      // on to the field as it came
    Rewrite,   // on to the field with EditKey::modifiers in place of its own
    Drop,      // taken: nothing edits
};

struct EditKey {
    EditKeyAction action = EditKeyAction::Pass;
    PrAppModifierFlags modifiers = 0;
};

// A PC keyboard: the platforms whose key left of space is Alt (style.h kKeyboardPlatform).
inline bool pcKeyboard(std::string_view platform) { return platform == "linux" || platform == "windows"; }

// The keys a text field edits with: the letters of its acts and the keys that move and delete.
inline bool editingKey(PrAppKey key) {
    switch (key) {
        case PrAppKey('A'): case PrAppKey('C'): case PrAppKey('X'): case PrAppKey('V'): case PrAppKey('Z'):
        case PrAppKey('Y'):
        case PrAppKey_Left: case PrAppKey_Right: case PrAppKey_Up: case PrAppKey_Down:
        case PrAppKey_Home: case PrAppKey_End: case PrAppKey_Backspace: case PrAppKey_Delete:
            return true;
        default:
            return false;
    }
}

inline bool editingLetter(PrAppKey key) {
    return key == PrAppKey('A') || key == PrAppKey('C') || key == PrAppKey('X') || key == PrAppKey('V') ||
        key == PrAppKey('Z') || key == PrAppKey('Y');
}

// What a focused text field gets for `key` held with `modifiers` on `platform` (style.h kKeyboardPlatform), with mac
// mode on or off. Only a key no window shortcut and no prompt capture took comes here (FrameHost::editKeyTaken).
inline EditKey editKey(std::string_view platform, bool macMode, PrAppKey key, PrAppModifierFlags modifiers) {
    if (!pcKeyboard(platform) || !editingKey(key)) return {};
    const auto caps = PrAppModifierFlags(modifiers & PrAppModifierFlag_CapsLock);
    const auto held = PrAppModifierFlags(modifiers & ~PrAppModifierFlag_CapsLock);
    const bool alt = (held & PrAppModifierFlag_Alt) != 0;
    const bool super = (held & PrAppModifierFlag_Super) != 0;
    const bool control = (held & PrAppModifierFlag_Control) != 0;
    if (macMode) {
        if (control && editingLetter(key)) return {EditKeyAction::Drop, 0};
        if (!alt && !super) return {};
        // By key position: Alt (left of space) is the Mac's Command, Prax's Super; Super (left of that) is Option,
        // Prax's Alt.
        auto mapped = PrAppModifierFlags(held & ~(PrAppModifierFlag_Alt | PrAppModifierFlag_Super));
        if (alt) mapped |= PrAppModifierFlag_Super;
        if (super) mapped |= PrAppModifierFlag_Alt;
        return {EditKeyAction::Rewrite, PrAppModifierFlags(mapped | caps)};
    }
    if (alt || super) return {EditKeyAction::Drop, 0};
    // A PC's redo: Control+Y, which Prax reads as Control+Shift+Z.
    if (key == PrAppKey('Y') && held == PrAppModifierFlag_Control)
        return {EditKeyAction::Rewrite, PrAppModifierFlags(PrAppModifierFlag_Control | PrAppModifierFlag_Shift | caps)};
    return {};
}

// Whether `modifiers` with C copies the transcript's selection (not a text field's): Command or Control on a Mac, as
// before; on a PC keyboard the editing key of the mode, Alt with mac mode on and Control with it off.
inline bool outputCopyModifiers(std::string_view platform, bool macMode, PrAppModifierFlags modifiers) {
    const auto held = PrAppModifierFlags(modifiers & ~PrAppModifierFlag_CapsLock);
    if (!pcKeyboard(platform)) return held == PrAppModifierFlag_Super || held == PrAppModifierFlag_Control;
    return held == (macMode ? PrAppModifierFlag_Alt : PrAppModifierFlag_Control);
}

} // namespace nexus
