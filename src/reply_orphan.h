#pragma once

// An AI reply paragraph's greedy wrap should not leave one short word alone on the last line.
// replyOrphanBreak is the byte at which to force a line break so that word joins the last line.
// The space before that word stays on the previous line. std::string_view::npos leaves the greedy breaks.

#include <cstddef>
#include <string_view>
#include <vector>

namespace nexus {
namespace detail {

struct ReplyWord {
    std::size_t begin;
    std::size_t end;
};

inline std::size_t replySegmentStart(std::string_view text) {
    const auto feed = text.rfind('\n');
    return feed == std::string_view::npos ? 0 : feed + 1;
}

inline std::vector<ReplyWord> replyWords(std::string_view text, std::size_t begin, std::size_t end) {
    std::vector<ReplyWord> words;
    for (std::size_t i = begin; i < end;) {
        const char c = text[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            ++i;
            continue;
        }
        std::size_t j = i + 1;
        while (j < end) {
            const char d = text[j];
            if (d == ' ' || d == '\t' || d == '\r' || d == '\n') break;
            ++j;
        }
        words.push_back(ReplyWord{i, j});
        i = j;
    }
    return words;
}

// Lines of [begin, end) as views of `text` (no trailing space). A word wider than `width` stays on its own line.
template <class Measure>
std::vector<std::string_view> replyWrapSegment(std::string_view text, std::size_t begin, std::size_t end, float width,
        Measure& measure) {
    std::vector<std::string_view> lines;
    const auto words = replyWords(text, begin, end);
    std::size_t i = 0;
    while (i < words.size()) {
        std::size_t j = i + 1;
        while (j < words.size()) {
            const auto slice = text.substr(words[i].begin, words[j].end - words[i].begin);
            if (measure(slice) > width) break;
            ++j;
        }
        lines.push_back(text.substr(words[i].begin, words[j - 1].end - words[i].begin));
        i = j;
    }
    return lines;
}

} // namespace detail

// Greedy lines of `text` at `width`. A line feed is a hard break. `measure` is the advance of a slice with no line feed.
template <class Measure>
std::vector<std::string_view> replyGreedyLines(std::string_view text, float width, Measure measure) {
    std::vector<std::string_view> lines;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const auto feed = text.find('\n', begin);
        const std::size_t end = feed == std::string_view::npos ? text.size() : feed;
        auto segment = detail::replyWrapSegment(text, begin, end, width, measure);
        lines.insert(lines.end(), segment.begin(), segment.end());
        if (feed == std::string_view::npos) break;
        begin = feed + 1;
    }
    return lines;
}

// Where to break `text` so its last line is not one short word. npos keeps the greedy wrap.
// The last line must be one word at most half the line wide, the previous line must hold two words, and that
// line's last word plus the orphan must fit with a pixel of spare (advance <= width - 1). A word wider than the line is left for the layout's mid-word split.
// Only the last hard segment (after the last line feed) is adjusted.
template <class Measure>
std::size_t replyOrphanBreak(std::string_view text, float width, Measure measure) {
    if (!(width > 0)) return std::string_view::npos;
    const std::size_t seg = detail::replySegmentStart(text);
    const auto words = detail::replyWords(text, seg, text.size());
    if (words.size() < 3) return std::string_view::npos;
    struct Line {
        std::size_t first;
        std::size_t last;
    };
    std::vector<Line> lines;
    std::size_t i = 0;
    while (i < words.size()) {
        std::size_t j = i + 1;
        while (j < words.size()) {
            const auto slice = text.substr(words[i].begin, words[j].end - words[i].begin);
            if (measure(slice) > width) break;
            ++j;
        }
        // A word wider than the line is split inside the word by the layout, which this greedy count does not do: past
        // it the simulated lines are not the drawn ones, so the paragraph keeps the layout's own breaks.
        if (j == i + 1 && measure(text.substr(words[i].begin, words[i].end - words[i].begin)) > width)
            return std::string_view::npos;
        lines.push_back(Line{i, j});
        i = j;
    }
    if (lines.size() < 2) return std::string_view::npos;
    const Line last = lines.back();
    const Line prev = lines[lines.size() - 2];
    if (last.last - last.first != 1 || prev.last - prev.first < 2) return std::string_view::npos;
    const detail::ReplyWord orphan = words[last.first];
    const auto orphanText = text.substr(orphan.begin, orphan.end - orphan.begin);
    if (measure(orphanText) > width * 0.5f) return std::string_view::npos;
    const detail::ReplyWord pulled = words[prev.last - 1];
    const auto pair = text.substr(pulled.begin, orphan.end - pulled.begin);
    // A pixel of spare: the layout's advance can sit a fraction over this measure and put the word back alone.
    if (measure(pair) > width - 1.f) return std::string_view::npos;
    return pulled.begin;
}

} // namespace nexus
