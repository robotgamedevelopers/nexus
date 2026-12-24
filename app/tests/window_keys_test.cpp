// The window's key translator (app/engine/window_keys.h): the chord of a key as each platform's window sends it. The
// platform is an argument, so all three are read on any machine. Expected names: v1.0.80's toolkit (prAppKeyName) and
// src/window_app.cpp chord, with Command and Option by key position (src/style.h).
//
// It would catch: a platform's Command on the wrong modifier, a Windows virtual key read as the character it shares a
// number with (0x27 is Right, not an apostrophe), Shift's symbol lost (Command-Shift-+ zooms), a modifier alone that
// makes a chord, caps lock in a chord, and letters that are not capitals.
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

    // The named keys.
    struct Row {
        const char* name;
        std::uint32_t mac, linux_, windows;
    };
    for (const Row& row : {Row{"ArrowUp", 0xF700, 0xFF52, 0x26}, Row{"ArrowDown", 0xF701, 0xFF54, 0x28},
                           Row{"ArrowLeft", 0xF702, 0xFF51, 0x25}, Row{"ArrowRight", 0xF703, 0xFF53, 0x27},
                           Row{"Home", 0xF729, 0xFF50, 0x24}, Row{"End", 0xF72B, 0xFF57, 0x23},
                           Row{"PageUp", 0xF72C, 0xFF55, 0x21}, Row{"PageDown", 0xF72D, 0xFF56, 0x22},
                           Row{"Enter", 0x0D, 0xFF0D, 0x0D}, Row{"Enter", 0x03, 0xFF8D, 0x0D}, Row{"Escape", 0x1B, 0xFF1B, 0x1B},
                           Row{"Backspace", 0x7F, 0xFF08, 0x08}, Row{"Delete", 0xF728, 0xFFFF, 0x2E}, Row{"Tab", 0x09, 0xFF09, 0x09},
                           Row{"Insert", 0xF727, 0xFF63, 0x2D}, Row{"F1", 0xF704, 0xFFBE, 0x70}, Row{"F20", 0xF717, 0xFFD1, 0x83},
                           Row{"Help", 0xF746, 0xFF6A, 0x2F}, Row{"ContextMenu", 0xF735, 0xFF67, 0x5D}}) {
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

    if (g_failures != 0) return 1;
    std::printf("window keys: every chord is v1's\n");
    return 0;
}
