#pragma once

#include <string_view>

namespace nexus::app {

inline bool peer_question(std::string_view reply) {
    auto is_blank = [](char c) noexcept {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
    };
    while (!reply.empty() && is_blank(reply.front())) reply.remove_prefix(1);
    while (!reply.empty() && is_blank(reply.back())) reply.remove_suffix(1);
    const std::size_t nl = reply.find_last_of('\n');
    std::string_view line = (nl == std::string_view::npos) ? reply : reply.substr(nl + 1);
    while (!line.empty() && is_blank(line.front())) line.remove_prefix(1);
    while (!line.empty() && is_blank(line.back())) line.remove_suffix(1);
    static constexpr std::string_view kClosers[] = {
        "**", "__", "*", "_", "`", "\"", "'", ")", "]", "\xE2\x80\x9D", "\xE2\x80\x99"};
    for (bool again = true; again && !line.empty();) {
        again = false;
        for (std::string_view c : kClosers) {
            if (line.size() >= c.size() && line.substr(line.size() - c.size()) == c) {
                line.remove_suffix(c.size());
                while (!line.empty() && is_blank(line.back())) line.remove_suffix(1);
                again = true;
                break;
            }
        }
    }
    if (!line.empty() && line.back() == '?') return true;
    static constexpr std::string_view kFullWidthQ = "\xEF\xBC\x9F";
    return line.size() >= kFullWidthQ.size() && line.substr(line.size() - kFullWidthQ.size()) == kFullWidthQ;
}

} // namespace nexus::app
