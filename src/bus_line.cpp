#include "bus_line.h"

#include <cstdio>

namespace nexus {

std::string byteSize(std::size_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    char text[32];
    if (bytes < 1024 * 1024) std::snprintf(text, sizeof text, "%.1f KB", double(bytes) / 1024);
    else std::snprintf(text, sizeof text, "%.1f MB", double(bytes) / (1024.0 * 1024));
    return text;
}

BusLine busLine(std::string_view text) {
    BusLine line;
    const auto separator = text.find('\n');
    if (separator == text.npos) {
        line.body = text;
    } else {
        line.sender = text.substr(0, separator);
        line.body = text.substr(separator + 1);
    }
    std::string_view rest = line.body;
    std::string_view first;
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        first = rest.substr(0, end);
        while (!first.empty() && (first.front() == ' ' || first.front() == '\t' || first.front() == '#' ||
                                  first.front() == '>')) first.remove_prefix(1);
        while (!first.empty() && (first.back() == ' ' || first.back() == '\t' || first.back() == '\r')) first.remove_suffix(1);
        for (const std::string_view mark : {"**", "__", "*", "_", "`"})
            if (first.size() >= 2 * mark.size() && first.starts_with(mark) && first.ends_with(mark)) {
                first.remove_prefix(mark.size());
                first.remove_suffix(mark.size());
            }
        if (!first.empty() || end == rest.npos) break;
        rest.remove_prefix(end + 1);
    }
    if (first.size() > kSubjectBytes) {
        std::size_t n = kSubjectBytes;
        while (n > 0 && (static_cast<unsigned char>(first[n]) & 0xC0) == 0x80) --n;
        line.subject = std::string(first.substr(0, n)) + "…";
    } else {
        line.subject = first;
    }
    line.size = byteSize(line.body.size());
    return line;
}

} // namespace nexus
