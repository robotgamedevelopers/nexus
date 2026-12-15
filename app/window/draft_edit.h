#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::app::window {

namespace draft_edit {

inline bool continuation_byte(char byte) noexcept {
    return (static_cast<unsigned char>(byte) & 0xc0u) == 0x80u;
}

inline std::size_t boundary(std::string_view text, std::size_t offset) noexcept {
    offset = std::min(offset, text.size());
    while (offset > 0 && offset < text.size() && continuation_byte(text[offset])) --offset;
    return offset;
}

inline std::size_t next_boundary(std::string_view text, std::size_t offset) noexcept {
    if (offset == text.size()) return offset;
    do {
        ++offset;
    } while (offset < text.size() && continuation_byte(text[offset]));
    return offset;
}

inline void replace_selection(std::string& text, std::size_t& caret, std::size_t& anchor,
                              std::string_view replacement) {
    const auto range = std::minmax({boundary(text, caret), boundary(text, anchor)});
    text.replace(range.first, range.second - range.first, replacement);
    caret = anchor = range.first + replacement.size();
}

inline void erase(std::string& text, std::size_t& caret, std::size_t& anchor, bool forward) {
    caret = boundary(text, caret);
    anchor = boundary(text, anchor);
    if (caret == anchor) {
        anchor = forward ? next_boundary(text, caret) : boundary(text, caret == 0 ? 0 : caret - 1);
    }
    replace_selection(text, caret, anchor, {});
}

inline void move(std::string_view text, std::size_t& caret, std::size_t& anchor,
                 bool forward, bool extend, bool to_edge) noexcept {
    caret = boundary(text, caret);
    anchor = boundary(text, anchor);
    if (to_edge) {
        caret = forward ? text.size() : 0;
    } else if (!extend && caret != anchor) {
        caret = forward ? std::max(caret, anchor) : std::min(caret, anchor);
    } else {
        caret = forward ? next_boundary(text, caret) : boundary(text, caret == 0 ? 0 : caret - 1);
    }
    if (!extend) anchor = caret;
}

}  // namespace draft_edit
}  // namespace nexus::app::window
