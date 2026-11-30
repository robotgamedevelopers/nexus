#include "bus_line.h"

#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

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

namespace {

bool isHash(std::string_view w) {
    while (!w.empty() && !std::isalnum(static_cast<unsigned char>(w.back()))) w.remove_suffix(1);
    if (w.size() < 7 || w.size() > 40) return false;
    bool digit = false, letter = false;
    for (const char c : w) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        (std::isdigit(static_cast<unsigned char>(c)) ? digit : letter) = true;
    }
    return digit && letter;
}

bool isReference(std::string_view w) {
    while (!w.empty() && !std::isalnum(static_cast<unsigned char>(w.back()))) w.remove_suffix(1);
    if (w.size() < 2 || w.front() != '#') return false;
    for (const char c : w.substr(1)) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

bool isConnector(std::string_view w) {
    for (const std::string_view c : {"for", "in", "on", "of", "to", "and", "the", "at", "with", "from", "by", "a", "an",
                                     "-", "--", "·", "—", "–", "/"})
        if (w == c) return true;
    return false;
}

} // namespace

std::string busSummary(std::string_view subject) {
    std::vector<std::string> kept;
    std::size_t words = 0, dropped = 0;
    std::size_t at = 0;
    while (at < subject.size()) {
        while (at < subject.size() && subject[at] == ' ') ++at;
        const std::size_t end = subject.find(' ', at);
        const std::string_view w = subject.substr(at, end == subject.npos ? end : end - at);
        at = end == subject.npos ? subject.size() : end;
        if (w.empty()) continue;
        ++words;
        if (w.find('/') != w.npos || w.find("::") != w.npos || w.find('_') != w.npos ||
            w.find('{') != w.npos || w.find('(') != w.npos || w.find('=') != w.npos) return {};     // a path or code
        if (isHash(w) || isReference(w)) {
            ++dropped;
            // "17e83f7:" leaves its colon on the word before nothing; the previous word keeps its own punctuation
            if (!kept.empty() && !kept.back().empty() && std::ispunct(static_cast<unsigned char>(w.back())) &&
                !std::ispunct(static_cast<unsigned char>(kept.back().back()))) {
                kept.back() += w.back();
            }
            continue;
        }
        kept.emplace_back(w);
    }
    while (!kept.empty()) {
        std::string last = kept.back();
        while (!last.empty() && std::ispunct(static_cast<unsigned char>(last.back()))) last.pop_back();
        if (!isConnector(last) && !last.empty()) break;
        kept.pop_back();
        ++dropped;
    }
    if (kept.empty() || dropped * 2 > words) return {};
    std::string out;
    for (const std::string& w : kept) out += (out.empty() ? "" : " ") + w;
    while (!out.empty() && (out.back() == ':' || out.back() == ',' || out.back() == ';' || out.back() == '-')) out.pop_back();
    if (out.size() < 8 || out.size() > kSummaryBytes || subject.find("…") != subject.npos) return {};
    return out;
}

} // namespace nexus
