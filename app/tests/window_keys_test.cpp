// The window's key translator (app/engine/window_keys.h): the chord of a key as each platform's window sends it. The
// platform is an argument, so all three are read on any machine. Expected names: v1.0.80's toolkit (prAppKeyName) and
// src/window_app.cpp chord, with Command and Option by key position (src/style.h).
//
// It would catch: a platform's Command on the wrong modifier, a Windows virtual key read as the character it shares a
// number with (0x27 is Right, not an apostrophe), Shift's symbol lost (Command-Shift-+ zooms), a modifier alone that
// makes a chord, caps lock in a chord, and letters that are not capitals.
//
// Then mac mode (app/engine/window_edit_keys.h), chord by chord on and off, on Linux and Windows, with macOS as the
// reference it never changes: v1.0.80's tests/window/edit_keys_test.cpp, its rows as they were.
#include "app/engine/window_edit_keys.h"
#include "app/engine/window_keys.h"

#include <cstdio>
#include <string>

namespace {

using nexus::app::engine::KeyPlatform;
namespace mod = nexus::core::interface::mod;

int g_failures = 0;

void chord(const char* what, KeyPlatform platform, std::uint32_t sym, std::uint32_t modifiers, const std::string& want) {
    nexus::core::interface::Input input;
    input.key_sym = sym;
    input.modifiers = modifiers;
    const std::string got = nexus::app::engine::key_chord(input, platform);
    if (got == want) return;
    ++g_failures;
    std::fprintf(stderr, "FAILED: %s: \"%s\", not \"%s\"\n", what, got.c_str(), want.c_str());
}

using nexus::app::engine::EditKey;

constexpr EditKey pass() { return {}; }
constexpr EditKey drop() { return {EditKey::Do::Drop, 0}; }
constexpr EditKey as(std::uint32_t modifiers) { return {EditKey::Do::Rewrite, modifiers}; }

// One chord as a PC keyboard sends it (Alt left of space, Super left of that), and what the field gets.
struct Row {
    const char* chord;
    const char* key;
    std::uint32_t modifiers;
    EditKey on, off;   // mac mode on, off
};

const Row kRows[] = {
    // Mac Command, by position: Alt.
    {"Alt+A (select all)", "A", mod::alt, as(mod::super), drop()},
    {"Alt+C (copy)", "C", mod::alt, as(mod::super), drop()},
    {"Alt+X (cut)", "X", mod::alt, as(mod::super), drop()},
    {"Alt+V (paste)", "V", mod::alt, as(mod::super), drop()},
    {"Alt+Z (undo)", "Z", mod::alt, as(mod::super), drop()},
    {"Alt+Shift+Z (redo)", "Z", mod::alt | mod::shift, as(mod::super | mod::shift), drop()},
    {"Alt+Left (line start)", "ArrowLeft", mod::alt, as(mod::super), drop()},
    {"Alt+Right (line end)", "ArrowRight", mod::alt, as(mod::super), drop()},
    {"Alt+Shift+Left (select to line start)", "ArrowLeft", mod::alt | mod::shift, as(mod::super | mod::shift), drop()},
    {"Alt+Up (text start)", "ArrowUp", mod::alt, as(mod::super), drop()},
    {"Alt+Down (text end)", "ArrowDown", mod::alt, as(mod::super), drop()},
    {"Alt+Backspace", "Backspace", mod::alt, as(mod::super), drop()},
    {"Alt+Delete", "Delete", mod::alt, as(mod::super), drop()},
    {"Alt+Home", "Home", mod::alt, as(mod::super), drop()},
    // Mac Option, by position: the Windows (Super) key.
    {"Super+Left (word left)", "ArrowLeft", mod::super, as(mod::alt), drop()},
    {"Super+Right (word right)", "ArrowRight", mod::super, as(mod::alt), drop()},
    {"Super+Shift+Right (select word)", "ArrowRight", mod::super | mod::shift, as(mod::alt | mod::shift), drop()},
    {"Super+Backspace (delete word)", "Backspace", mod::super, as(mod::alt), drop()},
    {"Super+Delete (delete word after)", "Delete", mod::super, as(mod::alt), drop()},
    // Both, by position: Command-Option.
    {"Alt+Super+Left", "ArrowLeft", mod::alt | mod::super, as(mod::alt | mod::super), drop()},
    // Control's editing acts: none on a Mac, a PC's without mac mode.
    {"Ctrl+A", "A", mod::control, drop(), pass()},
    {"Ctrl+C", "C", mod::control, drop(), pass()},
    {"Ctrl+X", "X", mod::control, drop(), pass()},
    {"Ctrl+V", "V", mod::control, drop(), pass()},
    {"Ctrl+Z", "Z", mod::control, drop(), pass()},
    {"Ctrl+Shift+Z", "Z", mod::control | mod::shift, drop(), pass()},
    {"Ctrl+Y (a PC's redo)", "Y", mod::control, drop(), as(mod::control | mod::shift)},
    // Control's word step: Prax's on every platform, so as on macOS with mac mode, and a PC's without.
    {"Ctrl+Left", "ArrowLeft", mod::control, pass(), pass()},
    {"Ctrl+Right", "ArrowRight", mod::control, pass(), pass()},
    {"Ctrl+Backspace", "Backspace", mod::control, pass(), pass()},
    {"Ctrl+Delete", "Delete", mod::control, pass(), pass()},
    {"Ctrl+Home", "Home", mod::control, pass(), pass()},
    // Unmodified and Shift keys: the field's own, in every mode.
    {"Left", "ArrowLeft", 0, pass(), pass()},
    {"Shift+Right", "ArrowRight", mod::shift, pass(), pass()},
    {"Home", "Home", 0, pass(), pass()},
    {"End", "End", 0, pass(), pass()},
    {"Backspace", "Backspace", 0, pass(), pass()},
    {"Shift+A (a capital)", "A", mod::shift, pass(), pass()},
    // Keys that are not editing keys: never touched (nexus's chords on them route as they are).
    {"Alt+T", "T", mod::alt, pass(), pass()},
    {"Alt+Enter", "Enter", mod::alt, pass(), pass()},
    {"Ctrl+R", "R", mod::control, pass(), pass()},
    {"Super+Tab", "Tab", mod::super, pass(), pass()},
};

// The code each platform sends for a key by its name.
std::uint32_t code_of(const std::string& key, KeyPlatform platform) {
    struct Code {
        const char* name;
        std::uint32_t mac, linux_, windows;
    };
    for (const Code& c : {Code{"ArrowLeft", 0xF702, 0xFF51, 0x25}, Code{"ArrowRight", 0xF703, 0xFF53, 0x27},
                          Code{"ArrowUp", 0xF700, 0xFF52, 0x26}, Code{"ArrowDown", 0xF701, 0xFF54, 0x28},
                          Code{"Home", 0xF729, 0xFF50, 0x24}, Code{"End", 0xF72B, 0xFF57, 0x23},
                          Code{"Backspace", 0x7F, 0xFF08, 0x08}, Code{"Delete", 0xF728, 0xFFFF, 0x2E},
                          Code{"Enter", 0x0D, 0xFF0D, 0x0D}, Code{"Tab", 0x09, 0xFF09, 0x09}}) {
        if (key == c.name) return platform == KeyPlatform::Mac ? c.mac : platform == KeyPlatform::Linux ? c.linux_ : c.windows;
    }
    return static_cast<std::uint32_t>(key[0]);
}

void mac_mode() {
    using nexus::app::engine::edit_key;
    using nexus::app::engine::output_copy_modifiers;
    const auto expect = [](bool ok, const std::string& what) {
        if (ok) return;
        ++g_failures;
        std::fprintf(stderr, "FAILED: mac mode: %s\n", what.c_str());
    };
    for (const auto platform : {KeyPlatform::Linux, KeyPlatform::Windows, KeyPlatform::Mac}) {
        const std::string on_platform = std::string(", ") + nexus::app::engine::key_platform_name(platform);
        for (const Row& row : kRows) {
            for (const bool mode : {true, false}) {
                nexus::core::interface::Input input;
                input.key_sym = code_of(row.key, platform);
                input.modifiers = row.modifiers;
                const EditKey want = platform == KeyPlatform::Mac ? pass() : mode ? row.on : row.off;
                const EditKey got = edit_key(input, mode, platform);
                const std::string what = std::string(row.chord) + (mode ? ", on" : ", off") + on_platform;
                expect(got.what == want.what && got.modifiers == want.modifiers, what);
                // Caps lock rides along and changes nothing.
                input.modifiers |= mod::caps_lock;
                const EditKey caps = edit_key(input, mode, platform);
                expect(caps.what == want.what && (want.what != EditKey::Do::Rewrite ||
                                                  caps.modifiers == (want.modifiers | mod::caps_lock)), what + ", caps lock");
            }
        }
    }
    for (const auto platform : {KeyPlatform::Linux, KeyPlatform::Windows}) {
        expect(output_copy_modifiers(mod::alt, true, platform) && !output_copy_modifiers(mod::control, true, platform) &&
                   output_copy_modifiers(mod::control, false, platform) && !output_copy_modifiers(mod::alt, false, platform) &&
                   !output_copy_modifiers(mod::super, true, platform) && !output_copy_modifiers(mod::super, false, platform) &&
                   output_copy_modifiers(mod::alt | mod::caps_lock, true, platform),
               "the selection's copy on a PC keyboard");
    }
    for (const bool mode : {true, false}) {
        expect(output_copy_modifiers(mod::super, mode, KeyPlatform::Mac) && output_copy_modifiers(mod::control, mode, KeyPlatform::Mac) &&
                   !output_copy_modifiers(mod::alt, mode, KeyPlatform::Mac),
               "the selection's copy on a Mac");
    }
}

}  // namespace

int main() {
    constexpr auto Mac = KeyPlatform::Mac;
    constexpr auto Linux = KeyPlatform::Linux;
    constexpr auto Windows = KeyPlatform::Windows;

    // Command and Option by position; the order of the modifiers is one.
    chord("Command-T, Mac", Mac, 't', mod::super, "Command+T");
    chord("Alt-T, Linux", Linux, 't', mod::alt, "Command+T");
    chord("Alt-T, Windows", Windows, 'T', mod::alt, "Command+T");
    chord("Option-Up, Mac", Mac, 0xF700, mod::alt, "Option+ArrowUp");
    chord("Super-Up, Linux", Linux, 0xFF52, mod::super, "Option+ArrowUp");
    chord("Super-Up, Windows", Windows, 0x26, mod::super, "Option+ArrowUp");
    chord("every modifier", Mac, 'c', mod::shift | mod::control | mod::alt | mod::super, "Command+Option+Control+Shift+C");
    chord("caps lock is no modifier", Mac, 'C', mod::super | mod::caps_lock, "Command+C");

    // Which keys may type a character: told to no script at a secret's card or a locked window.
    struct Types {
        const char* what;
        KeyPlatform platform;
        std::uint32_t sym, modifiers;
        bool may;
    };
    for (const Types& row : {
             Types{"a letter", Mac, 'q', 0, true}, Types{"a capital", Linux, 'Q', mod::shift, true},
             Types{"space", Windows, 0x20, 0, true}, Types{"a keypad's digit", Linux, 0xFFB7, 0, true},
             Types{"a key with no name (a dead key)", Linux, 0xFE51, 0, true},
             Types{"Option-E", Mac, 'e', mod::alt, true}, Types{"Option-Shift-E", Mac, 'e', mod::alt | mod::shift, true},
             Types{"AltGr-E, Windows", Windows, 'E', mod::alt | mod::control, true},
             Types{"Control-Shift-U, Linux", Linux, 'u', mod::control | mod::shift, true},
             Types{"an Alt code's digit", Windows, 0x62, mod::alt, true},
             Types{"the same with Num Lock off", Windows, 0x28, mod::alt, true},
             Types{"a hex Alt code's digit", Windows, 'E', mod::alt, true},
             Types{"Enter", Mac, 0x0D, 0, false}, Types{"Escape", Linux, 0xFF1B, 0, false}, Types{"F5", Windows, 0x74, 0, false},
             Types{"an arrow", Windows, 0x28, 0, false}, Types{"Command-Up, Linux", Linux, 0xFF52, mod::alt, false},
             Types{"Command-Q, Mac", Mac, 'q', mod::super, false}, Types{"Command-Shift-A, Linux", Linux, 'a', mod::alt | mod::shift, false},
         }) {
        nexus::core::interface::Input input;
        input.key_sym = row.sym;
        input.modifiers = row.modifiers;
        if (nexus::app::engine::key_may_type(input, row.platform) == row.may) continue;
        ++g_failures;
        std::fprintf(stderr, "FAILED: %s, %s: may type\n", row.what, nexus::app::engine::key_platform_name(row.platform));
    }

    // The named keys.
    struct Name {
        const char* name;
        std::uint32_t mac, linux_, windows;
    };
    for (const Name& row : {Name{"ArrowUp", 0xF700, 0xFF52, 0x26}, Name{"ArrowDown", 0xF701, 0xFF54, 0x28},
                           Name{"ArrowLeft", 0xF702, 0xFF51, 0x25}, Name{"ArrowRight", 0xF703, 0xFF53, 0x27},
                           Name{"Home", 0xF729, 0xFF50, 0x24}, Name{"End", 0xF72B, 0xFF57, 0x23},
                           Name{"PageUp", 0xF72C, 0xFF55, 0x21}, Name{"PageDown", 0xF72D, 0xFF56, 0x22},
                           Name{"Enter", 0x0D, 0xFF0D, 0x0D}, Name{"Enter", 0x03, 0xFF8D, 0x0D}, Name{"Escape", 0x1B, 0xFF1B, 0x1B},
                           Name{"Backspace", 0x7F, 0xFF08, 0x08}, Name{"Delete", 0xF728, 0xFFFF, 0x2E}, Name{"Tab", 0x09, 0xFF09, 0x09},
                           Name{"Insert", 0xF727, 0xFF63, 0x2D}, Name{"F1", 0xF704, 0xFFBE, 0x70}, Name{"F20", 0xF717, 0xFFD1, 0x83},
                           Name{"Help", 0xF746, 0xFF6A, 0x2F}, Name{"ContextMenu", 0xF735, 0xFF67, 0x5D}}) {
        chord("Mac", Mac, row.mac, 0, row.name);
        chord("Linux", Linux, row.linux_, 0, row.name);
        chord("Windows", Windows, row.windows, 0, row.name);
    }
    chord("Shift-Tab, Mac", Mac, 0x19, mod::shift, "Shift+Tab");
    chord("Shift-Tab, Linux", Linux, 0xFE20, mod::shift, "Shift+Tab");

    // Characters: a letter is a capital, and Shift's symbol is the key's where the platform gives it.
    chord("typed letter", Linux, 'q', 0, "Q");
    chord("Command-1", Mac, '1', mod::super, "Command+1");
    chord("Command-=", Windows, 0xBB, mod::alt, "Command+=");
    chord("Command-Shift-+, Mac", Mac, '+', mod::super | mod::shift, "Command+Shift++");
    chord("Command-Shift-+, Windows", Windows, 0xBB, mod::alt | mod::shift, "Command+Shift++");
    chord("Command--", Windows, 0xBD, mod::alt, "Command+-");
    chord("keypad 5, Linux", Linux, 0xFFB5, 0, "5");
    chord("keypad 5, Windows", Windows, 0x65, 0, "5");
    chord("an apostrophe is not Right", Mac, 0x27, 0, "'");
    chord("space", Mac, ' ', 0, " ");

    // No chord: a modifier alone, a character past ASCII, no key at all.
    for (const std::uint32_t sym : {0xFFE1u, 0xFFE9u, 0xFFEBu, 0xE9u, 0x0u}) chord("no chord", Linux, sym, mod::alt, "");
    for (const std::uint32_t sym : {0x10u, 0x11u, 0x12u, 0x5Bu}) chord("a modifier alone", Windows, sym, mod::alt, "");

    mac_mode();

    if (g_failures != 0) return 1;
    std::printf("window keys: every chord is v1's\n");
    return 0;
}
