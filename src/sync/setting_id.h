#pragma once

#include <string>
#include <string_view>

namespace nexus::sync {

// Whether `text` is a model or effort identifier a driver may be given (`--model <text>`, `--effort <text>`): 1 to 128
// characters, the first a letter or digit, the rest letters, digits or one of `._:/@+-[]`. Never one starting with '-'
// (a session's model "--no-sandbox" would otherwise be a flag in the driver's argv), never whitespace or a control
// character. Empty, the harness's own default, is not an identifier: callers take it as "none" before asking.
inline bool settingIdentifier(std::string_view text) {
    if (text.empty() || text.size() > 128) return false;
    auto alnum = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    if (!alnum(text.front())) return false;
    for (const char c : text) {
        if (!alnum(c) && std::string_view("._:/@+-[]").find(c) == std::string_view::npos) return false;
    }
    return true;
}

// `text` when it is empty or an identifier (settingIdentifier), else empty: a setting no driver is given.
inline std::string_view settingOrNone(std::string_view text) {
    return text.empty() || settingIdentifier(text) ? text : std::string_view();
}

// A value as a notice quotes it: at most 64 bytes (then "..."), each control character, quote and backslash written
// as an escape, so a dropped setting can never put a newline, a forged line or a wall of text in the session.
inline std::string quotedSetting(std::string_view text) {
    static const char* const hex = "0123456789abcdef";
    std::string out = "\"";
    std::size_t n = 0;
    for (const char c : text) {
        if (n++ == 64) {
            out += "...";
            break;
        }
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (u < 0x20 || u == 0x7f) {
            out += "\\x";
            out += hex[u >> 4];
            out += hex[u & 15];
        } else {
            out += c;
        }
    }
    return out + "\"";
}

} // namespace nexus::sync
