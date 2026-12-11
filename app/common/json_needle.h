#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::common {

inline void append_u16_hex(std::string& out, std::uint16_t u, const char* hex) {
    out.append({'\\', 'u', hex[(u >> 12) & 0xF], hex[(u >> 8) & 0xF], hex[(u >> 4) & 0xF], hex[u & 0xF]});
}

// Decodes one valid UTF-8 scalar value at s[i] (c >= 0xC0). Rejects overlong sequences,
// invalid continuation bytes, UTF-16 surrogates (U+D800..U+DFFF), and > U+10FFFF so
// malformed byte prefixes can never swallow following quotes/backslashes or emit bad surrogates.
inline bool decode_utf8_at(std::string_view s, std::size_t i, std::uint32_t& cp_out, std::size_t& len_out) noexcept {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0xC2u || c > 0xF4u) return false;
    const std::size_t len = (c < 0xE0u) ? 2u : (c < 0xF0u ? 3u : 4u);
    if (len > s.size() - i) return false;
    for (std::size_t k = 1; k < len; ++k) {
        if ((static_cast<unsigned char>(s[i + k]) & 0xC0u) != 0x80u) return false;
    }
    std::uint32_t cp = static_cast<std::uint32_t>(c) & ((1u << (7u - len)) - 1u);
    for (std::size_t k = 1; k < len; ++k) {
        cp = (cp << 6u) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
    }
    if (len == 3u && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) return false;
    if (len == 4u && (cp < 0x10000u || cp > 0x10FFFFu)) return false;
    cp_out = cp;
    len_out = len;
    return true;
}

// Produces JSON-escaped needle variants (control chars and UTF-8 -> \uXXXX / UTF-16 surrogates)
// so registered secrets cannot slip past JSON-serialized RPC/audit/log payloads.
inline std::string json_escape_needle(std::string_view s, bool hex_ctrl, bool esc_non_ascii, bool upper) {
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    static constexpr std::string_view kCtrl = "\b\f\n\r\t";
    static constexpr std::string_view kEsc = "bfnrt";
    std::string out;
    out.reserve(s.size());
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
            std::uint32_t cp = 0;
            std::size_t len = 0;
            if (!decode_utf8_at(s, i, cp, len)) {
                out.push_back(static_cast<char>(c));
                ++i;
                continue;
            }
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
