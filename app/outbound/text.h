// nexus application: UTF-8, URL and date text the service clients share (mime.cpp, discord.cpp, bsky.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::outbound {

// The bytes of the valid UTF-8 character at s[i], or 0.
inline std::size_t utf8_step(std::string_view s, std::size_t i) {
    const auto at = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char b = at(i);
    if (b < 0x80u) return 1;
    const std::size_t n = b >= 0xC2u && b <= 0xDFu ? 2 : (b & 0xF0u) == 0xE0u ? 3 : b >= 0xF0u && b <= 0xF4u ? 4 : 0;
    if (n == 0 || i + n > s.size()) return 0;
    for (std::size_t k = 1; k < n; ++k) {
        if ((at(i + k) & 0xC0u) != 0x80u) return 0;
    }
    const unsigned char c = at(i + 1);
    if ((b == 0xE0u && c < 0xA0u) || (b == 0xEDu && c > 0x9Fu) || (b == 0xF0u && c < 0x90u) || (b == 0xF4u && c > 0x8Fu)) {
        return 0;
    }
    return n;
}

// How deep a service's JSON answer may nest. Python's reader, v1's, took about a thousand levels; 64, the broker's own
// bound, would let one deeply nested post in a feed lose the whole list. The reader recurses on a job's thread, whose stack is
// 512 KiB on macOS (outbound_bsky_test reads this deep on such a stack).
inline constexpr int kServiceJsonDepth = 128;

// `s` with U+FFFD for every byte that is part of no valid character, as v1's Python decoded an answer
// (errors="replace"): what a tool answers is always UTF-8.
inline std::string replace_invalid_utf8(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t n = utf8_step(s, i);
        if (n == 0) out += "\xEF\xBF\xBD";
        else out.append(s.data() + i, n);
        i += n == 0 ? 1 : n;
    }
    return out;
}

struct CivilDate {
    std::int64_t year, month, day;
};

// The date `days` after 1970-01-01 (H. Hinnant's days_from_civil, inverted).
inline CivilDate civil_date(std::int64_t days) {
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
    return {yoe + era * 400 + (month <= 2 ? 1 : 0), month, doy - (153 * mp + 2) / 5 + 1};
}

// urllib.parse.quote(s, safe="").
inline std::string percent_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(ch);
        } else {
            out += {'%', kHex[c >> 4], kHex[c & 0x0Fu]};
        }
    }
    return out;
}

}  // namespace nexus::app::outbound
