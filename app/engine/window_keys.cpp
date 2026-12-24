#include "app/engine/window_keys.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine {

namespace {

struct Named {
    std::uint32_t code;
    const char* name;
};

// X11 keysyms, then AppKit's function-key characters. Neither range meets the other's, a character or a Windows
// virtual key, so both are read on every platform, as the window read them before.
constexpr Named kNamed[] = {
    {0xFF51, "ArrowLeft"}, {0xFF52, "ArrowUp"}, {0xFF53, "ArrowRight"}, {0xFF54, "ArrowDown"},
    {0xFF50, "Home"}, {0xFF57, "End"}, {0xFF55, "PageUp"}, {0xFF56, "PageDown"},
    {0xFF0D, "Enter"}, {0xFF8D, "Enter"}, {0xFE34, "Enter"}, {0xFF1B, "Escape"},
    {0xFF08, "Backspace"}, {0xFFFF, "Delete"}, {0xFF9F, "Delete"},
    {0xFF09, "Tab"}, {0xFE20, "Tab"}, {0xFF89, "Tab"}, {0xFF63, "Insert"}, {0xFF9E, "Insert"},
    {0xFF95, "Home"}, {0xFF96, "ArrowLeft"}, {0xFF97, "ArrowUp"}, {0xFF98, "ArrowRight"}, {0xFF99, "ArrowDown"},
    {0xFF9A, "PageUp"}, {0xFF9B, "PageDown"}, {0xFF9C, "End"},
    {0xFF67, "ContextMenu"}, {0xFF6A, "Help"}, {0xFF0B, "Clear"}, {0xFF9D, "Clear"},
    {0xF700, "ArrowUp"}, {0xF701, "ArrowDown"}, {0xF702, "ArrowLeft"}, {0xF703, "ArrowRight"},
    {0xF727, "Insert"}, {0xF728, "Delete"}, {0xF729, "Home"}, {0xF72B, "End"}, {0xF72C, "PageUp"}, {0xF72D, "PageDown"},
    {0xF735, "ContextMenu"}, {0xF739, "Clear"}, {0xF746, "Help"},
};

constexpr Named kWindows[] = {
    {0x08, "Backspace"}, {0x09, "Tab"}, {0x0C, "Clear"}, {0x0D, "Enter"}, {0x1B, "Escape"},
    {0x21, "PageUp"}, {0x22, "PageDown"}, {0x23, "End"}, {0x24, "Home"},
    {0x25, "ArrowLeft"}, {0x26, "ArrowUp"}, {0x27, "ArrowRight"}, {0x28, "ArrowDown"},
    {0x2D, "Insert"}, {0x2E, "Delete"}, {0x2F, "Help"}, {0x5D, "ContextMenu"},
};

// The control characters macOS gives for its named keys (0x03 is the keypad's Enter, 0x19 Tab with Shift).
constexpr Named kControls[] = {
    {0x03, "Enter"}, {0x08, "Backspace"}, {0x09, "Tab"}, {0x0A, "Enter"}, {0x0D, "Enter"},
    {0x19, "Tab"}, {0x1B, "Escape"}, {0x7F, "Backspace"},
};

template <std::size_t N>
const char* find(const Named (&table)[N], std::uint32_t code) noexcept {
    for (const Named& named : table) {
        if (named.code == code) return named.name;
    }
    return nullptr;
}

std::string function_key(std::uint32_t n) { return "F" + std::to_string(n + 1); }

std::string character(std::uint32_t c) {
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    return c >= ' ' && c < 0x7F ? std::string(1, static_cast<char>(c)) : std::string();
}

// A Windows virtual key's character on a US keyboard, with Shift's where Shift is held, as the toolkit gives it there.
// Core sends no character with the key, so another layout's punctuation reads as the US one's.
std::string windows_character(std::uint32_t vk, bool shift) {
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
    if (vk >= '0' && vk <= '9') return std::string(1, shift ? ")!@#$%^&*("[vk - '0'] : static_cast<char>(vk));
    if (vk >= 0x60 && vk <= 0x69) return std::string(1, static_cast<char>('0' + (vk - 0x60)));
    switch (vk) {
    case 0x20: return " ";
    case 0x6A: return "*";
    case 0x6B: return "+";
    case 0x6D: return "-";
    case 0x6E: return ".";
    case 0x6F: return "/";
    case 0xBA: return shift ? ":" : ";";
    case 0xBB: return shift ? "+" : "=";
    case 0xBC: return shift ? "<" : ",";
    case 0xBD: return shift ? "_" : "-";
    case 0xBE: return shift ? ">" : ".";
    case 0xBF: return shift ? "?" : "/";
    case 0xC0: return shift ? "~" : "`";
    case 0xDB: return shift ? "{" : "[";
    case 0xDC: return shift ? "|" : "\\";
    case 0xDD: return shift ? "}" : "]";
    case 0xDE: return shift ? "\"" : "'";
    default: return {};
    }
}

}  // namespace

const char* key_platform_name(KeyPlatform platform) noexcept {
    switch (platform) {
    case KeyPlatform::Mac: return "macos";
    case KeyPlatform::Linux: return "linux";
    case KeyPlatform::Windows: return "windows";
    }
    return "macos";
}

std::string key_name(const core::interface::Input& input, KeyPlatform platform) {
    const std::uint32_t code = input.key_sym;
    if (const char* name = find(kNamed, code)) return name;
    if (code >= 0xFFBE && code <= 0xFFD1) return function_key(code - 0xFFBE);   // X11 F1 to F20
    if (code >= 0xF704 && code <= 0xF717) return function_key(code - 0xF704);   // AppKit F1 to F20
    if (code >= 0xFFB0 && code <= 0xFFB9) return std::string(1, static_cast<char>('0' + (code - 0xFFB0)));   // keypad
    if (platform == KeyPlatform::Windows) {
        if (const char* name = find(kWindows, code)) return name;
        if (code >= 0x70 && code <= 0x83) return function_key(code - 0x70);
        return windows_character(code, (input.modifiers & core::interface::mod::shift) != 0);
    }
    if (const char* name = find(kControls, code)) return name;
    return character(code);
}

bool modifier_alone(const core::interface::Input& input, KeyPlatform platform) {
    const std::uint32_t code = input.key_sym;
    if (platform == KeyPlatform::Windows) {
        return (code >= 0x10 && code <= 0x12) || code == 0x14 || code == 0x5B || code == 0x5C || code == 0x90 ||
               (code >= 0xA0 && code <= 0xA5);
    }
    // X11's names, which core gives a Mac's too: Shift_L to Hyper_R, the third-level shift, Num_Lock.
    return (code >= 0xFFE1 && code <= 0xFFEE) || code == 0xFE03 || code == 0xFF7F;
}

std::string key_chord(const core::interface::Input& input, KeyPlatform platform) {
    namespace mod = core::interface::mod;
    const std::string key = key_name(input, platform);
    if (key.empty()) return {};
    const bool mac = platform == KeyPlatform::Mac;
    std::string chord;
    if ((input.modifiers & (mac ? mod::super : mod::alt)) != 0) chord += "Command+";
    if ((input.modifiers & (mac ? mod::alt : mod::super)) != 0) chord += "Option+";
    if ((input.modifiers & mod::control) != 0) chord += "Control+";
    if ((input.modifiers & mod::shift) != 0) chord += "Shift+";
    return chord + key;
}

bool key_may_type(const core::interface::Input& input, KeyPlatform platform) {
    namespace mod = core::interface::mod;
    // Windows' Alt codes: a character by its number, Alt held, on the keypad, whose keys are arrows and the like with
    // Num Lock off.
    if (platform == KeyPlatform::Windows && (input.modifiers & mod::alt) != 0) {
        const auto vk = input.key_sym;
        if ((vk >= 0x60 && vk <= 0x6F) || (vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E || vk == 0x0C) return true;
    }
    const std::string key = key_name(input, platform);
    if (key.size() > 1 && key != "Space") return false;   // Enter, Escape, F5: a name, not a character
    const auto command = platform == KeyPlatform::Mac ? mod::super : mod::alt;
    if (platform == KeyPlatform::Windows) return true;   // with Alt too: an Alt code may be in hex, its digits A to F
    return key.empty() || (input.modifiers & (mod::super | mod::alt | mod::control)) != command;
}

std::string window_key_event_json(const core::interface::Input& input) {
    return "{\"kind\":\"key\",\"chord\":" + nexus::starlark::detail::json_escape(key_chord(input)) +
           ",\"repeat\":" + (input.repeated ? "true}" : "false}");
}

}  // namespace nexus::app::engine
