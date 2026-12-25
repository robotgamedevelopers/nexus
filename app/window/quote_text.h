// The text a double-clicked paragraph puts into a draft (v1.0.80 src/chat_selection.cpp quoteForPrompt, carried by piece
// W2): a blank line first when text stands before the place, then each line behind "> " (">" alone for an empty line),
// then two line feeds, so that the caret after it starts the reply. `before` is the draft up to the place. Pure.
#pragma once

#include <string>
#include <string_view>

namespace nexus::app::window {

inline std::string quoteForPrompt(std::string_view selected, std::string_view before) {
    const auto last = selected.find_last_not_of("\n\r \t");
    if (last == selected.npos) return {};
    selected = selected.substr(0, last + 1);
    selected.remove_prefix(selected.find_first_not_of("\n\r"));
    const auto ends = [&](std::string_view tail) {
        return before.size() >= tail.size() && before.substr(before.size() - tail.size()) == tail;
    };
    std::string out = before.empty() || ends("\n\n") ? "" : ends("\n") ? "\n" : "\n\n";
    for (;;) {
        const auto end = selected.find('\n');
        auto line = selected.substr(0, end);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out += line.empty() ? ">" : "> ";
        out += line;
        out += '\n';
        if (end == selected.npos) break;
        selected.remove_prefix(end + 1);
    }
    return out + "\n";
}

}  // namespace nexus::app::window
