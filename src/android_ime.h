// The soft keyboard's edits on Android, apart from the activity (NexusActivity.java's input connection) and from Prax,
// so that they are tested without a device (tests/android/keys_unit.cpp). Pure: no JNI, no time, no state but the
// composition's.
//
// An input method edits through an InputConnection: it commits text, composes it (an autocorrect's word in progress,
// a swipe, a CJK reading), finishes the composition, deletes around the caret, sends keys and performs the editor's
// action. Each call becomes what Prax's window takes, as UIKit's text input does on iOS (Prax's uikit_view.mm):
//   - text           a Text event (pr/app_event.h), which the focused field types;
//   - a composition  CompositionUpdate with the whole composed text and the caret at its end, then CompositionEnd with
//                    the committed text (empty when it is cancelled) and, when anything was committed, a Text with it;
//   - a key          one of Android's key codes, which the activity sends through the window as a key press and
//                    release (BaseInputConnection.sendKeyEvent), so that it reaches nexus through Prax's key table as a
//                    hardware key does: Enter queues, Backspace and Delete delete, with the same shared rules
//                    (AGENTS.md, "Prompts and sending").
// So Return on the soft keyboard is Enter, as on iPad and iPhone, whether the input method commits a newline, sends
// the Enter key or performs the editor's action; deleting before the caret is Backspace, after it Delete, once for each
// character.
//
// A key that types a character (a hardware keyboard's letter, or a digit some input methods send as a key) types it
// as text: Prax's Android backend reports keys by position and meaning only, since the NDK has no keyboard layouts
// (pr/app_android.h), so the activity reads the character from the key event (KeyEvent.getUnicodeChar, which follows
// the keyboard's layout and its Shift) and it comes here. A key held with Control, Alt or Meta types nothing: it is a
// shortcut (Alt is Command, style.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::android {

// Android's key codes that the soft keyboard's edits press (android/keycodes.h).
constexpr int32_t kKeycodeEnter = 66;           // AKEYCODE_ENTER
constexpr int32_t kKeycodeDel = 67;             // AKEYCODE_DEL: Backspace
constexpr int32_t kKeycodeForwardDel = 112;     // AKEYCODE_FORWARD_DEL: Delete

// What one edit becomes, in order.
struct ImeAction {
    enum class Kind {
        Text,                   // a Text event of `text`
        CompositionUpdate,      // a CompositionUpdate of `text`, the caret at byte `caret`
        CompositionEnd,         // a CompositionEnd of `text`, empty when cancelled
        Key,                    // a press and release of the key `keycode`
    };
    Kind kind = Kind::Text;
    std::string text;           // UTF-8
    uint32_t caret = 0;         // CompositionUpdate: the caret in `text`, in bytes
    int32_t keycode = 0;        // Key

    bool operator==(const ImeAction&) const = default;
};

// One editing session's input method: what it composes. The activity makes a new one each time the prompt starts
// editing (a new input connection).
class ImeSession {
public:
    // InputConnection.commitText: the text typed, ending a composition if one is under way. A lone newline is Enter.
    std::vector<ImeAction> commit(const std::string& text);
    // InputConnection.setComposingText: the whole composed text, the caret at its end. Empty text cancels a composition.
    std::vector<ImeAction> compose(const std::string& text);
    // InputConnection.finishComposingText: the composed text committed as it stands.
    std::vector<ImeAction> finishComposing();
    // InputConnection.deleteSurroundingText, in characters (code points; the activity counts them in its copy of the
    // text): Backspace `before` times and Delete `after` times. A composition under way is committed first.
    std::vector<ImeAction> deleteAround(int before, int after);
    // InputConnection.performEditorAction (the soft keyboard's Return): Enter.
    std::vector<ImeAction> editorAction();

    bool composing() const { return composing_; }
    const std::string& composed() const { return composed_; }

private:
    std::vector<ImeAction> end(std::string committed);   // by value: it may be composed_, which it clears

    bool composing_ = false;
    std::string composed_;
};

// What a key pressed with the character `unicode` (KeyEvent.getUnicodeChar: 0 for none) types, as UTF-8: the
// character, or nothing for none, a control character, or a key held with Control, Alt or Meta.
std::string keyText(uint32_t unicode, bool control, bool alt, bool meta);

// Standard RFC 3629 UTF-8 <-> UTF-16 conversions (never Modified UTF-8): supplementary code points pair/split UTF-16
// surrogates cleanly, and ill-formed sequences map to U+FFFD.
std::string utf8FromUtf16(const uint16_t* chars, std::size_t length);
std::vector<uint16_t> utf16FromUtf8(std::string_view utf8);

} // namespace nexus::android
