#pragma once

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

} // namespace nexus::sync
