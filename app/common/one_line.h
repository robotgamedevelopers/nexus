// Words from outside (ssh, a far shell, a server) made fit to be shown and logged: valid UTF-8, one line, no longer than
// they may be. Done once, where they come in. What is not UTF-8 becomes U+FFFD: a script that is handed anything else
// refuses the whole call, and the window with it.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::app::common {

inline std::string one_line(std::string_view text, std::size_t most_bytes = 600) {
    std::string out;
    bool space = false;     // a run of blanks and line ends is one space, and none at either end
    for (std::size_t i = 0; i < text.size();) {
        const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(text[at]); };
        const unsigned char first = byte(i);
        std::size_t n = first < 0x80 ? 1 : first >= 0xC2 && first < 0xE0 ? 2 : first >= 0xE0 && first < 0xF0 ? 3
                        : first >= 0xF0 && first < 0xF5 ? 4 : 0;
        bool good = n != 0 && i + n <= text.size();
        unsigned long code = good ? (n == 1 ? first : first & (0x7Fu >> n)) : 0;
        for (std::size_t k = 1; good && k < n; ++k) {
            good = (byte(i + k) & 0xC0u) == 0x80u;
            code = (code << 6) | (byte(i + k) & 0x3Fu);
        }
        // Overlong forms, surrogates and what lies past Unicode are no characters either.
        if (good && ((n == 3 && code < 0x800) || (n == 4 && code < 0x10000) || (code >= 0xD800 && code < 0xE000) || code > 0x10FFFF)) {
            good = false;
        }
        const std::string_view piece = good ? text.substr(i, n) : std::string_view("\xEF\xBF\xBD");
        i += good ? n : 1;
        if (good && (code <= 0x20 || (code >= 0x7F && code < 0xA0) || code == 0x2028 || code == 0x2029)) {
            space = !out.empty();
            continue;
        }
        if (out.size() + (space ? 1 : 0) + piece.size() > most_bytes) break;
        if (space) out.push_back(' ');
        space = false;
        out.append(piece);
    }
    return out;
}

}  // namespace nexus::app::common
