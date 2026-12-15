// Strict launch-argument integer parsers for the iOS app (src/main_ios.cpp), rejecting trailing garbage or
// out-of-range values that atoi/strtol silently accept.

#pragma once

#include <cstddef>
#include <limits>
#include <string_view>

namespace nexus::ios {

inline bool parsePort(std::string_view text, int* out) {
    if (text.empty() || text.size() > 5) return false;
    long port = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        port = port * 10 + (c - '0');
    }
    if (port < 1 || port > 65535) return false;
    if (out != nullptr) *out = int(port);
    return true;
}

inline bool parseTabIndex(std::string_view text, std::size_t* out) {
    if (text.empty()) return false;
    std::size_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        const std::size_t digit = static_cast<std::size_t>(c - '0');
        if (value > (std::numeric_limits<std::size_t>::max() - digit) / 10) return false;
        value = value * 10 + digit;
    }
    if (out != nullptr) *out = value;
    return true;
}

} // namespace nexus::ios
