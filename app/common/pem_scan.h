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

// Matches "-----BEGIN ... PRIVATE KEY[ BLOCK]-----" or "-----END ... PRIVATE KEY[ BLOCK]-----" on one line.
inline std::size_t find_marker_end(std::string_view line, std::string_view prefix, bool at_zero = false) noexcept {
    const std::size_t p = at_zero ? (line.substr(0, prefix.size()) == prefix ? 0 : std::string_view::npos) : line.find(prefix);
    if (p == std::string_view::npos) return std::string_view::npos;
    const std::size_t pk = line.find("PRIVATE KEY", p + prefix.size());
    if (pk == std::string_view::npos) return std::string_view::npos;
    std::size_t tail = pk + 11;
    if (line.substr(tail, 6) == " BLOCK") tail += 6;
    return (line.substr(tail, 5) == "-----") ? (tail + 5) : std::string_view::npos;
}

inline bool is_armor_header(std::string_view line) noexcept {
    for (std::string_view pfx : {"proc-type:", "dek-info:", "version:", "comment:", "charset:", "messageid:", "hash:"}) {
        if (ci_starts_with(line, pfx)) return true;
    }
    return false;
}

inline bool is_base64_line(std::string_view line) noexcept {
    if (line.empty()) return false;
    for (unsigned char c : line) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '+' || c == '/' || c == '=';
        if (!ok) return false;
    }
    return true;
}

// Scans a PEM/PGP private key span starting at `pos` in `s`. Sets `closed_out = true` iff an END marker closed it.
inline std::size_t scan_pem_span(std::string_view s, std::size_t pos, bool& closed_out) noexcept {
    closed_out = false;
    std::size_t blen = 0;
    const std::size_t fb = next_line_break(s, pos, blen);
    const std::size_t hdr_end = find_marker_end((fb == std::string_view::npos) ? s.substr(pos) : s.substr(pos, fb - pos),
                                                "-----BEGIN ", true);
    if (hdr_end == std::string_view::npos) return 0;
    std::size_t p = pos + hdr_end;
    if (fb != std::string_view::npos && p == fb) p += blen;
    bool saw_armor = false, used_blank = false;
    while (p < s.size()) {
        const std::size_t brk = next_line_break(s, p, blen);
        const std::string_view line = (brk == std::string_view::npos) ? s.substr(p) : s.substr(p, brk - p);
        const std::size_t eend = find_marker_end(line, "-----END ");
        if (eend != std::string_view::npos) {
            closed_out = true;
            return (p + eend) - pos;
        }
        if (is_armor_header(line)) {
            saw_armor = true;
            used_blank = false;
        } else if (line.empty() && saw_armor && !used_blank) {
            used_blank = true;
        } else if (is_base64_line(line)) {
            saw_armor = false;
        } else {
            return p - pos;
        }
        p = (brk == std::string_view::npos) ? s.size() : (brk + blen);
    }
    return s.size() - pos;
}

} // namespace nexus::app::pem_scan
