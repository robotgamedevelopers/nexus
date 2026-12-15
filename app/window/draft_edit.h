#pragma once

#include "grapheme.h"
#include "word_break.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::app::window {

namespace draft_edit {

inline std::size_t boundary(std::string_view text, std::size_t offset) noexcept {
    return grapheme::floor(text, offset);
}

inline std::size_t next_boundary(std::string_view text, std::size_t offset) noexcept {
    return grapheme::after_cluster(text, boundary(text, offset));
}

inline void replace_selection(std::string& text, std::size_t& caret, std::size_t& anchor,
                              std::string_view replacement) {
    const auto range = std::minmax({boundary(text, caret), boundary(text, anchor)});
    text.replace(range.first, range.second - range.first, replacement);
    // An edit can join characters across the splice (for example CR and LF).
    const std::size_t end = range.first + replacement.size();
    const std::size_t before = boundary(text, end);
    caret = anchor = before == end ? end : grapheme::after_cluster(text, before);
}

inline void erase(std::string& text, std::size_t& caret, std::size_t& anchor, bool forward) {
    const std::size_t normalized = boundary(text, caret);
    anchor = caret == anchor ? normalized : boundary(text, anchor);
    caret = normalized;
    if (caret == anchor) {
        anchor = forward ? grapheme::after_cluster(text, caret) : boundary(text, caret == 0 ? 0 : caret - 1);
    }
    replace_selection(text, caret, anchor, {});
}

inline void move(std::string_view text, std::size_t& caret, std::size_t& anchor,
                 bool forward, bool extend, bool to_edge) noexcept {
    const std::size_t normalized = boundary(text, caret);
    anchor = caret == anchor ? normalized : boundary(text, anchor);
    caret = normalized;
    if (to_edge) {
        caret = forward ? text.size() : 0;
    } else if (!extend && caret != anchor) {
        caret = forward ? std::max(caret, anchor) : std::min(caret, anchor);
    } else {
        caret = forward ? grapheme::after_cluster(text, caret) : boundary(text, caret == 0 ? 0 : caret - 1);
    }
    if (!extend) anchor = caret;
}

inline void edit_word(std::string& text, std::size_t& caret, std::size_t& anchor,
                      bool forward, bool extend, bool remove) {
    caret = boundary(text, caret);
    anchor = boundary(text, anchor);
    if (remove) {
        if (anchor == caret) anchor = word_break::destination(text, caret, forward);
        replace_selection(text, caret, anchor, {});
        return;
    }
    caret = word_break::destination(text, caret, forward);
    if (!extend) anchor = caret;
}

}  // namespace draft_edit
}  // namespace nexus::app::window
