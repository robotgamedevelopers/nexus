// Splits a server command string on spaces and tabs into words, returning false with why if empty.
// Shared by link::serverCommandWords (src/link/bootstrap.cpp) and relay::relayWithServerCommand (src/relay/relay_words.cpp).
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace nexus::sync {

inline bool splitServerCommandWords(const std::string& text, std::vector<std::string>* words, std::string* why) {
    words->clear();
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t start = text.find_first_not_of(" \t", at);
        if (start == std::string::npos) break;
        const std::size_t end = std::min(text.find_first_of(" \t", start), text.size());
        words->push_back(text.substr(start, end - start));
        at = end;
    }
    if (words->empty()) {
        *why = "the server command is empty: give the command to run in place of `nexus-server new`, as "
            "`/usr/bin/env HOME=<home> <nexus-server> new --dir <dir>`";
        return false;
    }
    return true;
}

} // namespace nexus::sync
