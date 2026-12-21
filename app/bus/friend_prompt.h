#pragma once

#include "presence.h"

namespace nexus::app::bus {

inline bool friend_notes_givable(bool person, std::string_view text, bool running, std::size_t queued) {
    if (running || queued) return false;
    const auto first = text.find_first_not_of(" \t\r\n");
    return !person || first == std::string_view::npos || text[first] != '/';
}

struct FriendPrompt {
    std::string sender, display_body, body;
};

inline constexpr char kFriendHeading[] = "nexus friend status (from nexus itself; no reply is needed)";

inline std::string joined_friend_notes(const std::vector<std::string>& notes) {
    std::string shown;
    for (const auto& line : notes) {
        if (!shown.empty()) shown += "\n\n";
        shown += line;
    }
    return shown;
}

inline FriendPrompt friend_wake_message(const std::vector<std::string>& notes) {
    if (notes.empty()) return {};
    FriendPrompt out{"friends", joined_friend_notes(notes), kFriendHeading};
    out.body += "\n\n" + out.display_body;
    return out;
}

inline FriendPrompt friend_turn_prompt(const std::string& text, const std::vector<std::string>& notes) {
    FriendPrompt out{{}, text, text};
    if (!notes.empty()) {
        out.body += "\n\n";
        out.body += kFriendHeading;
        out.body += ":\n\n" + joined_friend_notes(notes);
    }
    return out;
}

// The sink runs outside the bus lock. If the batch changed while it ran,
// leave the newer notices ready instead of clearing unseen changes.
inline void finish_friend_notes(FriendNotes& pending, const std::string& recipient, std::uint64_t at,
                                const std::vector<std::string>& sent, bool accepted) {
    if (accepted && !sent.empty() && pending.ready(recipient, at) == sent) pending.given(recipient, at);
}

} // namespace nexus::app::bus
