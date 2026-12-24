#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::common {

inline void append_u16_hex(std::string& out, std::uint16_t u, const char* hex) {
    out.append({'\\', 'u', hex[(u >> 12) & 0xF], hex[(u >> 8) & 0xF], hex[(u >> 4) & 0xF], hex[u & 0xF]});
}

// Produces JSON-escaped needle variants (control chars and UTF-8 -> \uXXXX / UTF-16 surrogates)
// so registered secrets cannot slip past JSON-serialized RPC/audit/log payloads.
inline std::string json_escape_needle(std::string_view s, bool hex_ctrl, bool esc_non_ascii, bool upper) {
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    static constexpr std::string_view kCtrl = "\b\f\n\r\t";
    static constexpr std::string_view kEsc = "bfnrt";
    std::string out;
    // The longest it can come out (a control byte as \u00XX, six for one), so it never grows: a growth would free a
    // copy of the secret's bytes unwiped.
    out.reserve(s.size() * 6);
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"' || c == '\\') {
            out.append({'\\', static_cast<char>(c)});
            ++i;
        } else if (c < 0x20u) {
            const std::size_t ci = hex_ctrl ? std::string_view::npos : kCtrl.find(static_cast<char>(c));
            if (ci != std::string_view::npos) out.append({'\\', kEsc[ci]});
            else append_u16_hex(out, c, hex);
            ++i;
        } else if (esc_non_ascii && c >= 0xC0u) {
            const std::size_t len = (c < 0xE0u) ? 2 : (c < 0xF0u ? 3 : (c < 0xF8u ? 4 : 0));
            if (len == 0 || i + len > s.size()) {
                out.push_back(static_cast<char>(c));
                ++i;
                continue;
            }
            std::uint32_t cp = c & ((1u << (7 - len)) - 1u);
            for (std::size_t k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
            if (cp <= 0xFFFFu) {
                append_u16_hex(out, static_cast<std::uint16_t>(cp), hex);
            } else {
                cp -= 0x10000u;
                append_u16_hex(out, static_cast<std::uint16_t>(0xD800u + (cp >> 10)), hex);
                append_u16_hex(out, static_cast<std::uint16_t>(0xDC00u + (cp & 0x3FFu)), hex);
            }
            i += len;
        } else {
            out.push_back(static_cast<char>(c));
            ++i;
        }
    }
    return out;
}

} // namespace nexus::app::common
