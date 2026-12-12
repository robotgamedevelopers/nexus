#pragma once

#include <string>
#include <string_view>
#include <vector>

// Go's %q for a string, and for a []string (space-separated, no commas).
inline std::string go_quote(std::string_view s) {
    std::string o;
    o.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '\\': o += "\\\\"; break;
        case '"': o += "\\\""; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7f) {
                char buf[8];
                buf[0] = '\\'; buf[1] = 'x';
                const char* hex = "0123456789abcdef";
                buf[2] = hex[c >> 4];
                buf[3] = hex[c & 0xf];
                buf[4] = 0;
                o += buf;
            } else {
                o.push_back(static_cast<char>(c));
            }
        }
    }
    o.push_back('"');
    return o;
}

inline std::string go_quote_list(const std::vector<std::string>& v) {
    std::string o = "[";
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i != 0) o.push_back(' ');
        o += go_quote(v[i]);
    }
    o.push_back(']');
    return o;
}
