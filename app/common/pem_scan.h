#pragma once

#include <cstddef>
#include <string_view>

namespace nexus::app::pem_scan {

inline bool ci_starts_with(std::string_view s, std::string_view lower_pfx) noexcept {
    if (s.size() < lower_pfx.size()) return false;
    for (std::size_t i = 0; i < lower_pfx.size(); ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != lower_pfx[i]) return false;
    }
    return true;
}

// Finds next line break: \r\n, \n, lone \r, or JSON-escaped \r\n / \n.
inline std::size_t next_line_break(std::string_view s, std::size_t from, std::size_t& break_len) noexcept {
    for (std::size_t i = from; i < s.size(); ++i) {
        if (s[i] == '\r') {
            break_len = (i + 1 < s.size() && s[i + 1] == '\n') ? 2 : 1;
            return i;
        }
        if (s[i] == '\n') {
            break_len = 1;
            return i;
        }
        if (s[i] == '\\' && i + 1 < s.size()) {
            if (s[i + 1] == 'r' && i + 3 < s.size() && s[i + 2] == '\\' && s[i + 3] == 'n') {
                break_len = 4;
                return i;
            }
            if (s[i + 1] == 'n') {
                break_len = 2;
                return i;
            }
        }
    }
    break_len = 0;
    return std::string_view::npos;
}

// Matches "PRIVATE KEY[ BLOCK]-----" on a single line starting from `from`.
inline std::size_t find_marker_tail(std::string_view line, std::size_t from = 0) noexcept {
    std::size_t pos = from;
    while (pos < line.size()) {
        const std::size_t pk = line.find("PRIVATE KEY", pos);
        if (pk == std::string_view::npos) return std::string_view::npos;
        std::size_t tail = pk + 11;
        if (line.substr(tail, 6) == " BLOCK") tail += 6;
        if (line.substr(tail, 5) == "-----") return tail + 5;
        pos = pk + 11;
    }
    return std::string_view::npos;
}

// Matches "-----BEGIN ... PRIVATE KEY[ BLOCK]-----" or "-----END ... PRIVATE KEY[ BLOCK]-----" on one line.
inline std::size_t find_marker_end(std::string_view line, std::string_view prefix, bool at_zero = false) noexcept {
    const std::size_t p = at_zero ? (line.substr(0, prefix.size()) == prefix ? 0 : std::string_view::npos) : line.find(prefix);
    if (p == std::string_view::npos) return std::string_view::npos;
    return find_marker_tail(line, p + prefix.size());
}

inline bool contains_private_key_marker(std::string_view s) noexcept {
    std::size_t p = 0;
    while (p < s.size()) {
        std::size_t blen = 0;
        const std::size_t brk = next_line_break(s, p, blen);
        const std::string_view line = (brk == std::string_view::npos) ? s.substr(p) : s.substr(p, brk - p);
        if (find_marker_end(line, "-----BEGIN ") != std::string_view::npos ||
            find_marker_end(line, "-----END ") != std::string_view::npos ||
            find_marker_tail(line) != std::string_view::npos) {
            return true;
        }
        p = (brk == std::string_view::npos) ? s.size() : (brk + blen);
    }
    return false;
}

} // namespace nexus::app::pem_scan
