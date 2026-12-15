#pragma once

#include "grapheme.h"
#include "widget_renderer.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::window {

// Consume one UTF-8 scalar per fallback bitmap cell. A malformed byte takes
// one cell so the following valid bytes remain visible and addressable.
inline std::uint32_t take_bitmap_scalar(std::string_view& text) noexcept {
    const auto lead = static_cast<unsigned char>(text.front());
    text.remove_prefix(1);
    if (lead < 0x80u) return lead;
    if (lead < 0xC2u || lead > 0xF4u) return 0xFFFDu;
    const unsigned tails = lead < 0xE0u ? 1u : lead < 0xF0u ? 2u : 3u;
    if (text.size() < tails) return 0xFFFDu;
    std::uint32_t scalar = lead & (0x3Fu >> tails);
    for (unsigned i = 0; i < tails; ++i) {
        const auto next = static_cast<unsigned char>(text[i]);
        if ((next & 0xC0u) != 0x80u) return 0xFFFDu;
        scalar = (scalar << 6u) | (next & 0x3Fu);
    }
    if ((tails == 2u && scalar < 0x800u) || (tails == 3u && scalar < 0x10000u) ||
        (scalar >= 0xD800u && scalar <= 0xDFFFu) || scalar > 0x10FFFFu) return 0xFFFDu;
    text.remove_prefix(tails);
    return scalar;
}

// A rescue-font cell corresponds to one editable cluster. Use the leading
// scalar as its bitmap glyph and keep the whole cluster as its byte range.
inline std::size_t prompt_cell_end(std::string_view text, std::size_t start) noexcept {
    const std::size_t next = start + 1;
    if (static_cast<unsigned char>(text[start]) < 0x80u &&
        (next == text.size() || (static_cast<unsigned char>(text[next]) < 0x80u &&
                                 (text[start] != '\r' || text[next] != '\n')))) {
        return next;
    }
    return draft_edit::grapheme::after_cluster(text, start);
}

inline std::uint32_t take_prompt_bitmap_cell(std::string_view& text) noexcept {
    const auto end = prompt_cell_end(text, 0);
    std::string_view cell = text.substr(0, end);
    text.remove_prefix(end);
    return take_bitmap_scalar(cell);
}

struct PromptLine {
    std::size_t start;
    std::size_t end;   // End of drawable text.
    std::size_t next;  // Includes any explicit line terminator.
    bool last;
};

class PromptLayout {
public:
    PromptLayout(const WidgetNode& node, Rect bounds, float zoom) noexcept
        : text(node.text.empty() ? node.label : node.text),
          caret(draft_edit::grapheme::floor(node.text, node.caret_offset)),
          anchor(draft_edit::grapheme::floor(node.text, node.selection_anchor)),
          clip(inset(bounds, node.style.padding)),
          advance(8.0f * std::max(0.25f, zoom)),
          line_height(advance * 2.0f),
          columns(std::max<std::size_t>(1, static_cast<std::size_t>(clip.w / advance))),
          visible_rows(std::max<std::size_t>(1, static_cast<std::size_t>(clip.h / line_height))),
          text_is_label(node.text.empty()) {
        // Earlier hard lines cannot appear in this viewport. Skip them before
        // measuring soft wraps, especially when a large paste has many lines.
        first = first_candidate();
        PromptLine line = line_at(first);
        std::size_t row = 0;
        while (!owns_caret(line)) {
            line = line_at(line.next);
            ++row;
        }
        // Show the beginning while it fits, then scroll just enough to include the caret.
        for (; row >= visible_rows; --row) first = line_at(first).next;
    }

    PromptLine line_at(std::size_t start) const noexcept {
        std::size_t end = start;
        std::size_t word_end = start;
        for (std::size_t col = 0; col < columns && end < text.size(); ++col) {
            const char first_byte = text[end];
            if (first_byte == '\n' || first_byte == '\r') break;
            end = prompt_cell_end(text, end);
            if (first_byte == ' ' || first_byte == '\t') word_end = end;
        }
        if (end == text.size()) return {start, end, end, true};
        if (text[end] == '\r' || text[end] == '\n') {
            return {start, end, prompt_cell_end(text, end), false};
        }
        if (word_end > start && text[end] != ' ' && text[end] != '\t') end = word_end;
        return {start, end, end, false};
    }

    bool owns_caret(PromptLine line) const noexcept {
        // Soft-wrap boundaries belong to the following row. Offsets inside
        // hard breaks have already snapped to the start of the terminator.
        return caret >= line.start && (line.last || caret < line.next);
    }

    Rect row_rect(std::size_t row) const noexcept {
        const float dy = static_cast<float>(row) * line_height;
        return {clip.x, clip.y + dy, clip.w, std::min(line_height, clip.h - dy)};
    }

    float x_at(PromptLine line, std::size_t offset) const noexcept {
        float x = clip.x;
        for (std::size_t current = line.start; current < std::min(offset, line.end);) {
            current = prompt_cell_end(text, current);
            if (current > offset) break;
            x += advance;
        }
        return std::min(x, clip.x + clip.w);
    }

    std::size_t offset_at(float x, float y) const noexcept {
        if (placeholder()) return 0;
        const auto row = static_cast<std::size_t>(std::clamp(
            std::floor((y - clip.y) / line_height), 0.0f, static_cast<float>(visible_rows - 1)));
        PromptLine line = line_at(first);
        for (std::size_t i = 0; i < row && !line.last; ++i) line = line_at(line.next);
        const auto col = static_cast<std::size_t>(
            std::clamp(std::round((x - clip.x) / advance), 0.0f, static_cast<float>(columns)));
        std::size_t offset = line.start;
        for (std::size_t i = 0; i < col && offset < line.end; ++i) offset = prompt_cell_end(text, offset);
        return offset;
    }

    const std::string_view text;
    const std::size_t caret;
    const std::size_t anchor;
    const Rect clip;
    const float advance;
    const float line_height;
    const std::size_t columns;
    const std::size_t visible_rows;
    std::size_t first = 0;

private:
    static Rect inset(Rect bounds, float pad) noexcept {
        const float px = std::clamp(pad, 0.0f, bounds.w / 2.0f);
        const float py = std::clamp(pad, 0.0f, bounds.h / 2.0f);
        return {bounds.x + px, bounds.y + py, bounds.w - 2 * px, bounds.h - 2 * py};
    }

    std::size_t first_candidate() const noexcept {
        std::size_t before = caret;
        for (std::size_t row = 0; row < visible_rows && before > 0; ++row) {
            const auto delimiter = text.find_last_of("\r\n", before - 1);
            if (delimiter == std::string_view::npos) break;
            if (row + 1 == visible_rows) return delimiter + 1;
            before = delimiter;
            if (text[delimiter] == '\n' && before > 0 && text[before - 1] == '\r') --before;
        }
        return 0;
    }

    bool placeholder() const noexcept { return text_is_label; }
    const bool text_is_label;
};

} // namespace nexus::app::window
