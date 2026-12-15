// The Android tablet's keys and soft keyboard, with no device (cmake/android.cmake runs it through qemu's user mode,
// like every Android test). No time, no files, no network.
//
// - A hardware key: Android's key code and meta state, through Prax's own table (its Android backend's androidKeyOf
//   and androidModifiersOf, compiled here from the pinned source), to the key and modifiers nexus's shared rules read:
//   the queue keys of AGENTS.md ("Prompts and sending"), arrows, Tab, Escape, Backspace and Delete, and the editing
//   keys of a PC keyboard (edit_keys.h): on Android, as on Linux and Windows, Alt, the key left of space, is Command
//   (style.h kCommand), and Control steps by word.
// - The soft keyboard (android_ime.h): each of the input connection's edits becomes the events Prax's window takes,
//   as UIKit's text input does on iOS: text, a composition and its end, and the keys Return and deleting press.
// - A key's character (android_ime.h keyText): typed as text, unless held with Control, Alt or Meta.
//
// Usage: android_keys_unit [CASE]   (no CASE: every case)

#include <android/input.h>
#include <android/keycodes.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "app/backends/android/src/android_input.h"

#include "android_ime.h"
#include "edit_keys.h"
#include "style.h"

namespace {

using nexus::android::ImeAction;
using nexus::android::ImeSession;
using Kind = nexus::android::ImeAction::Kind;

int failures = 0;

void expect(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

// A hardware key as nexus gets it: Prax's key and modifiers for Android's key code and meta state.
struct Pressed {
    bool known = false;
    PrAppKey key{};
    PrAppModifierFlags modifiers = 0;
};

Pressed press(int32_t keycode, int32_t meta = 0) {
    pr_impl::AndroidKey k{};
    Pressed p;
    p.known = pr_impl::androidKeyOf(keycode, &k);
    p.key = k.key;
    p.modifiers = pr_impl::androidModifiersOf(meta);
    return p;
}

std::string named(const Pressed& p) {
    char s[64];
    std::snprintf(s, sizeof s, "key %d, modifiers 0x%x%s", int(p.key), unsigned(p.modifiers), p.known ? "" : ", unknown");
    return s;
}

// AGENTS.md's queue keys on the tablet's keyboard: Enter holds the message, Shift-Enter breaks the line, Command-Enter
// (Alt-Enter here) sends at once, Command-Shift-Enter forces it, Command-Escape stops; Escape dismisses. The policy
// names them with Command (policy/rules/config.json ui_keys), which is style.h kCommand: Alt, as on Linux and Windows.
void queueKeys() {
    expect(nexus::style::kCommand == PrAppModifierFlag_Alt, "Command is Alt, the key left of space");
    expect(std::string(nexus::style::kKeyboardPlatform) == "linux", "the keyboard is a PC's",
        nexus::style::kKeyboardPlatform);
    const struct {
        int32_t keycode;
        int32_t meta;
        PrAppKey key;
        PrAppModifierFlags modifiers;
        const char* what;
    } cases[] = {
        {AKEYCODE_ENTER, 0, PrAppKey_Enter, 0, "Enter holds"},
        {AKEYCODE_NUMPAD_ENTER, 0, PrAppKey_Enter, 0, "the keypad's Enter holds"},
        {AKEYCODE_ENTER, AMETA_SHIFT_ON | AMETA_SHIFT_LEFT_ON, PrAppKey_Enter, PrAppModifierFlag_Shift, "Shift-Enter"},
        {AKEYCODE_ENTER, AMETA_ALT_ON | AMETA_ALT_LEFT_ON, PrAppKey_Enter, nexus::style::kCommand, "Command-Enter"},
        {AKEYCODE_ENTER, AMETA_ALT_ON | AMETA_ALT_LEFT_ON | AMETA_SHIFT_ON | AMETA_SHIFT_LEFT_ON, PrAppKey_Enter,
            PrAppModifierFlags(nexus::style::kCommand | PrAppModifierFlag_Shift), "Command-Shift-Enter"},
        {AKEYCODE_ESCAPE, 0, PrAppKey_Escape, 0, "Escape"},
        {AKEYCODE_ESCAPE, AMETA_ALT_ON | AMETA_ALT_LEFT_ON, PrAppKey_Escape, nexus::style::kCommand, "Command-Escape"},
        {AKEYCODE_TAB, 0, PrAppKey_Tab, 0, "Tab"},
        {AKEYCODE_DPAD_UP, 0, PrAppKey_Up, 0, "Up"},
        {AKEYCODE_DPAD_DOWN, 0, PrAppKey_Down, 0, "Down"},
        {AKEYCODE_DPAD_LEFT, 0, PrAppKey_Left, 0, "Left"},
        {AKEYCODE_DPAD_RIGHT, 0, PrAppKey_Right, 0, "Right"},
        {AKEYCODE_DEL, 0, PrAppKey_Backspace, 0, "Backspace (Android's DEL)"},
        {AKEYCODE_FORWARD_DEL, 0, PrAppKey_Delete, 0, "Delete (Android's FORWARD_DEL)"},
    };
    for (const auto& c : cases) {
        const Pressed p = press(c.keycode, c.meta);
        expect(p.known && p.key == c.key && p.modifiers == c.modifiers, c.what, named(p));
    }
}

// The editing keys of the prompt on a PC keyboard (edit_keys.h, mac mode on by default): Alt-Backspace reaches the
// field as the Mac's Command-Backspace and Alt-C as Command-C; Control-Backspace and Control-Left step by word, as
// Prax reads them; Control-C edits nothing.
void editingKeys() {
    const auto edit = [](int32_t keycode, int32_t meta) {
        const Pressed p = press(keycode, meta);
        return nexus::editKey(nexus::style::kKeyboardPlatform, true, p.key, p.modifiers);
    };
    const int32_t alt = AMETA_ALT_ON | AMETA_ALT_LEFT_ON;
    const int32_t control = AMETA_CTRL_ON | AMETA_CTRL_LEFT_ON;
    nexus::EditKey e = edit(AKEYCODE_DEL, alt);
    expect(e.action == nexus::EditKeyAction::Rewrite && e.modifiers == PrAppModifierFlag_Super,
        "Alt-Backspace is Command-Backspace");
    e = edit(AKEYCODE_C, alt);
    expect(e.action == nexus::EditKeyAction::Rewrite && e.modifiers == PrAppModifierFlag_Super, "Alt-C is Command-C");
    e = edit(AKEYCODE_DEL, control);
    expect(e.action == nexus::EditKeyAction::Pass, "Control-Backspace steps back by word");
    e = edit(AKEYCODE_DPAD_LEFT, control);
    expect(e.action == nexus::EditKeyAction::Pass, "Control-Left steps by word");
    e = edit(AKEYCODE_C, control);
    expect(e.action == nexus::EditKeyAction::Drop, "Control-C edits nothing");
    e = edit(AKEYCODE_DEL, 0);
    expect(e.action == nexus::EditKeyAction::Pass && press(AKEYCODE_DEL).modifiers == 0, "Backspace alone");
}

std::string shown(const std::vector<ImeAction>& actions) {
    std::string s;
    for (const ImeAction& a : actions) {
        if (!s.empty()) s += ", ";
        switch (a.kind) {
            case Kind::Text: s += "Text(" + a.text + ")"; break;
            case Kind::CompositionUpdate: s += "Update(" + a.text + "@" + std::to_string(a.caret) + ")"; break;
            case Kind::CompositionEnd: s += "End(" + a.text + ")"; break;
            case Kind::Key: s += "Key(" + std::to_string(a.keycode) + ")"; break;
        }
    }
    return "[" + s + "]";
}

void same(const std::vector<ImeAction>& got, const std::vector<ImeAction>& want, const char* what) {
    expect(got == want, what, shown(got) + ", wanted " + shown(want));
}

// Committed text is typed; a word composed (autocorrect's, a swipe's) is updated whole, caret at its end, and its
// commit ends the composition with the committed text, then types it, as Prax's events say (pr/app_event.h).
void commitAndCompose() {
    ImeSession s;
    same(s.commit("hello"), {{Kind::Text, "hello", 0, 0}}, "a commit types its text");
    same(s.compose("wor"), {{Kind::CompositionUpdate, "wor", 3, 0}}, "a composition, caret at its end");
    same(s.compose("worl\xc3\xa9"), {{Kind::CompositionUpdate, "worl\xc3\xa9", 6, 0}}, "the caret in bytes");
    same(s.commit("world"), {{Kind::CompositionEnd, "world", 0, 0}, {Kind::Text, "world", 0, 0}},
        "a commit ends the composition, then types");
    expect(!s.composing(), "nothing composed after the commit");
    same(s.compose("tes"), {{Kind::CompositionUpdate, "tes", 3, 0}}, "composing again");
    same(s.finishComposing(), {{Kind::CompositionEnd, "tes", 0, 0}, {Kind::Text, "tes", 0, 0}},
        "finishing commits what is composed");
    same(s.finishComposing(), {}, "finishing with nothing composed does nothing");
    same(s.compose("ab"), {{Kind::CompositionUpdate, "ab", 2, 0}}, "composing");
    same(s.compose(""), {{Kind::CompositionEnd, "", 0, 0}}, "an empty composition cancels it");
    same(s.compose(""), {}, "and again does nothing");
}

// Return is Enter whichever way the input method sends it; deleting before the caret is Backspace and after it
// Delete, once for each character; a composition under way is committed first.
void returnAndDelete() {
    using nexus::android::kKeycodeDel;
    using nexus::android::kKeycodeEnter;
    using nexus::android::kKeycodeForwardDel;
    ImeSession s;
    same(s.commit("\n"), {{Kind::Key, "", 0, kKeycodeEnter}}, "a newline committed is Enter");
    same(s.editorAction(), {{Kind::Key, "", 0, kKeycodeEnter}}, "the editor's action is Enter");
    same(s.deleteAround(2, 1), {{Kind::Key, "", 0, kKeycodeDel}, {Kind::Key, "", 0, kKeycodeDel},
        {Kind::Key, "", 0, kKeycodeForwardDel}}, "two before and one after");
    same(s.deleteAround(0, 0), {}, "nothing to delete");
    s.compose("hel");
    same(s.editorAction(), {{Kind::CompositionEnd, "hel", 0, 0}, {Kind::Text, "hel", 0, 0},
        {Kind::Key, "", 0, kKeycodeEnter}}, "Return commits the word, then Enter");
    s.compose("x");
    same(s.commit("\n"), {{Kind::CompositionEnd, "x", 0, 0}, {Kind::Text, "x", 0, 0},
        {Kind::Key, "", 0, kKeycodeEnter}}, "a newline committed while composing: the word, then Enter");
    s.compose("ab");
    same(s.deleteAround(1, 0), {{Kind::CompositionEnd, "ab", 0, 0}, {Kind::Text, "ab", 0, 0},
        {Kind::Key, "", 0, kKeycodeDel}}, "deleting while composing commits first");
    same(s.commit(""), {}, "an empty commit with nothing composed does nothing");
}

// A key's character is typed, in UTF-8, unless held with Control, Alt or Meta, or a control character.
void keyCharacters() {
    using nexus::android::keyText;
    expect(keyText('a', false, false, false) == "a", "a");
    expect(keyText('A', false, false, false) == "A", "Shift's A, as the key event gives it");
    expect(keyText(' ', false, false, false) == " ", "space");
    expect(keyText(0xe9, false, false, false) == "\xc3\xa9", "e acute in two bytes");
    expect(keyText(0x20ac, false, false, false) == "\xe2\x82\xac", "the euro sign in three");
    expect(keyText(0x1f600, false, false, false) == "\xf0\x9f\x98\x80", "an emoji in four");
    expect(keyText('c', true, false, false).empty(), "Control-C types nothing");
    expect(keyText('c', false, true, false).empty(), "Alt-C (Command-C) types nothing");
    expect(keyText('c', false, false, true).empty(), "Meta-C types nothing");
    expect(keyText(0, false, false, false).empty(), "no character");
    expect(keyText('\n', false, false, false).empty() && keyText('\t', false, false, false).empty() &&
        keyText(0x7f, false, false, false).empty(), "Enter, Tab and Delete type nothing: they are keys");
    expect(keyText(0xd800, false, false, false).empty(), "a lone surrogate types nothing");
}

void utfConversion() {
    using nexus::android::utf16FromUtf8;
    using nexus::android::utf8FromUtf16;
    const std::string mixed = "https://ja.wikipedia.org/wiki/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e/\xf0\x9f\x9a\x80";
    const std::vector<uint16_t> u16 = utf16FromUtf8(mixed);
    // U+1F680 (🚀) is UTF-16 surrogate pair D83D DE80.
    expect(u16.size() >= 2 && u16[u16.size() - 2] == 0xd83d && u16[u16.size() - 1] == 0xde80, "emoji to surrogate pair");
    expect(utf8FromUtf16(u16.data(), u16.size()) == mixed, "UTF-8 <-> UTF-16 roundtrip");
    // Lone surrogates and ill-formed UTF-8 map to U+FFFD rather than emitting invalid CESU-8.
    const uint16_t lone[] = {0xd83d, 'x', 0xdc00};
    expect(utf8FromUtf16(lone, 3) == "\xef\xbf\xbdx\xef\xbf\xbd", "lone surrogates become U+FFFD");
    const std::vector<uint16_t> bad = utf16FromUtf8("\xff\xc0\x80");
    expect(bad == std::vector<uint16_t>{0xfffd, 0xfffd, 0xfffd}, "invalid UTF-8 bytes become U+FFFD");
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<const char*, std::function<void()>>> cases{
        {"queueKeys", queueKeys},
        {"editingKeys", editingKeys},
        {"commitAndCompose", commitAndCompose},
        {"returnAndDelete", returnAndDelete},
        {"keyCharacters", keyCharacters},
        {"utfConversion", utfConversion},
    };
    int ran = 0;
    for (const auto& [name, run] : cases) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        run();
        ++ran;
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    }
    if (ran == 0) {
        std::fprintf(stderr, "android_keys_unit: no case named %s\n", argc > 1 ? argv[1] : "");
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
