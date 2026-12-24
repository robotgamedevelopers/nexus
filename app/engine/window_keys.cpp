#include "app/engine/window_keys.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine {

namespace {

// X11 keysyms on Linux, AppKit's function-key characters on macOS, virtual keys on Windows.
const char* named_key(std::uint32_t sym) {
    switch (sym) {
#if defined(_WIN32)
    case 0x25u: return "ArrowLeft";
    case 0x26u: return "ArrowUp";
    case 0x27u: return "ArrowRight";
    case 0x28u: return "ArrowDown";
#endif
    case 0xFF51u: case 0xF702u: return "ArrowLeft";
    case 0xFF52u: case 0xF700u: return "ArrowUp";
    case 0xFF53u: case 0xF703u: return "ArrowRight";
    case 0xFF54u: case 0xF701u: return "ArrowDown";
    case 0xFF50u: case 0xF729u: return "Home";
    case 0xFF57u: case 0xF72Bu: return "End";
    case 0xFF55u: case 0xF72Cu: return "PageUp";
    case 0xFF56u: case 0xF72Du: return "PageDown";
    case 0xFF1Bu: case 27u: return "Escape";
    case 0xFF0Du: case '\n': case '\r': return "Enter";
    case 0xFF09u: case '\t': return "Tab";
    case 0xFF08u: case 8u: case 127u: return "Backspace";
    case 0xFFFFu: case 0xF728u: return "Delete";
    case ' ': return "Space";
    default: return nullptr;
    }
}

}  // namespace

std::string window_key_chord(const core::interface::Input& input) {
    namespace mod = core::interface::mod;
    std::string key;
    if (const char* name = named_key(input.key_sym)) {
        key = name;
    } else if (input.key_sym > 32u && input.key_sym < 127u) {
        const char c = static_cast<char>(input.key_sym);
        key = std::string(1, c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c);
    } else {
        return {};
    }
    std::string chord;
    if ((input.modifiers & mod::control) != 0) chord += "Control+";
    if ((input.modifiers & mod::alt) != 0) chord += "Alt+";
    if ((input.modifiers & mod::shift) != 0) chord += "Shift+";
    if ((input.modifiers & mod::super) != 0) chord += "Command+";
    return chord + key;
}

std::string window_key_event_json(const core::interface::Input& input) {
    return "{\"kind\":\"key\",\"chord\":" + nexus::starlark::detail::json_escape(window_key_chord(input)) +
           ",\"repeat\":" + (input.repeated ? "true}" : "false}");
}

}  // namespace nexus::app::engine
