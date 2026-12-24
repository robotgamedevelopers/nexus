// The prompt's own words before the server has them, one session's at a time: the draft being typed, the text held above
// it, and the prompts sent that the server's state does not show yet. Carried from v1.0.80: src/model.cpp hold_draft,
// restore_held and clear_composer, src/view.h OutgoingBubble, src/frame_host.cpp deliver, showCut and completeUpload. What
// a key does with them is the game's (scripts/views/window_prompt.star); nothing here decides it.
//
// Nothing the person wrote is lost: it is in the draft, held, on its way, or with the server, in one of them and never in
// two, until his send or his clear (docs/ui-spec/05-prompt-entry.md 5.1, R060). The model is models/AppComposer.tla,
// bound to this code by tests/composer_walk.cpp.
#pragma once

#include "transcript.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window {

// Between two texts held together, and so between them in what is sent: a blank line (v1 src/model.h kHeldJoin).
inline constexpr std::string_view kHeldJoin = "\n\n";
// The most a message holds, the held text and the draft together (v1 src/view.h kPromptBytes).
inline constexpr std::size_t kPromptBytes = 32u * 1024u;

namespace composer {

inline bool blank(std::string_view text) noexcept { return text.find_first_not_of(" \t\n\r\f\v") == text.npos; }

// A text as a Markdown quote in the draft after `before`: `> ` lines and a blank line, after a blank line (v1
// src/chat_selection.cpp quoteForPrompt).
inline std::string quote_for_prompt(std::string_view text, std::string_view before) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    while (!text.empty() && (text.front() == '\n' || text.front() == '\r')) text.remove_prefix(1);
    if (text.empty()) return {};
    const bool ends_blank = before.size() >= 2 && before.substr(before.size() - 2) == "\n\n";
    std::string out = before.empty() || ends_blank ? "" : before.back() == '\n' ? "\n" : "\n\n";
    for (;;) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out += line.empty() ? ">" : "> ";
        out += line;
        out += '\n';
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return out + "\n";
}

// What the draft says: its quoted texts ahead of what was typed.
inline std::string body(const DraftState& draft) {
    std::string out;
    for (const auto& block : draft.quoted_text_blocks) out += quote_for_prompt(block, out);
    return out + draft.text;
}

// Whether something is held above the prompt: text, or an image that goes with the next message.
inline bool holds(const DraftState& draft) noexcept { return !draft.held_text.empty() || !draft.quoted_images.empty(); }

inline void clear_text(DraftState& draft) {
    draft.text.clear();
    draft.quoted_text_blocks.clear();
    draft.caret = draft.selection_anchor = 0;
}

// Whether the draft and the held text together are too long to be one message.
inline bool over_limit(const DraftState& draft) {
    const auto text = body(draft);
    if (blank(text)) return draft.held_text.size() > kPromptBytes;
    return draft.held_text.size() + (draft.held_text.empty() ? 0 : kHeldJoin.size()) + text.size() > kPromptBytes;
}

// The draft goes after the held text. False for a blank draft, which stays as it is.
inline bool hold(DraftState& draft) {
    const auto text = body(draft);
    if (blank(text)) return false;
    if (!draft.held_text.empty()) draft.held_text += kHeldJoin;
    draft.held_text += text;
    clear_text(draft);
    return true;
}

// Text that was sent and came back (refused, or its upload failed) is held again, before what was held since.
inline void hold_again(DraftState& draft, std::string text) {
    if (text.empty()) return;
    if (!draft.held_text.empty()) text += std::string(kHeldJoin) + draft.held_text;
    draft.held_text = std::move(text);
}

// The message a send takes: the held text, then the draft. Both are then empty; the images stay for the caller.
inline std::string take(DraftState& draft) {
    (void)hold(draft);
    clear_text(draft);
    return std::exchange(draft.held_text, {});
}

// Everything the person has not sent. False when there was nothing to clear.
inline bool clear(DraftState& draft) {
    const bool had = !draft.text.empty() || !draft.quoted_text_blocks.empty() || holds(draft);
    draft = DraftState{};
    return had;
}

}  // namespace composer

// One prompt or command this window sent, by the number of its sync command.
struct SentPrompt {
    std::uint64_t id = 0;
    std::uint64_t session = 0;
    std::string text;
    // A slash command, which shows no bubble: where it was typed, for the prompt's history.
    std::optional<std::size_t> slash_position;
    bool answered = false;   // the server took it: it is the server's to keep now
};

// What this window sent, oldest first, over all its sessions.
class SentPrompts {
public:
    void sent(SentPrompt prompt) { prompts_.push_back(std::move(prompt)); }

    // The server's answer to `id`. Refused: the prompt, taken out, for the caller to hold again. Taken: a copy of it, its
    // bubble standing until settle(). Nothing for an id that is not on its way.
    std::optional<SentPrompt> answered(std::uint64_t id, bool accepted) {
        const auto at = std::find_if(prompts_.begin(), prompts_.end(),
                                     [id](const SentPrompt& p) { return p.id == id && !p.answered; });
        if (at == prompts_.end()) return std::nullopt;
        at->answered = true;
        SentPrompt out = *at;
        if (!accepted || at->slash_position) prompts_.erase(at);
        return out;
    }

    // `on_the_way`: the session's prompts that the state heard does not show yet (PressedPrompts::outgoing). The others
    // go: an entry of the transcript or of the server's queue stands for each, from this same state on.
    void settle(std::uint64_t session, const std::vector<std::uint64_t>& on_the_way) {
        prompts_.erase(std::remove_if(prompts_.begin(), prompts_.end(),
                                      [&](const SentPrompt& p) {
                                          return p.session == session && p.answered &&
                                                 std::find(on_the_way.begin(), on_the_way.end(), p.id) == on_the_way.end();
                                      }),
                       prompts_.end());
    }

    const std::vector<SentPrompt>& all() const noexcept { return prompts_; }
    // Those the server has not answered: what a window that starts again must still know of.
    std::vector<SentPrompt> unanswered() const {
        std::vector<SentPrompt> out;
        std::copy_if(prompts_.begin(), prompts_.end(), std::back_inserter(out),
                     [](const SentPrompt& p) { return !p.answered; });
        return out;
    }
    // The session's sending bubbles, oldest first.
    std::vector<std::string> bubbles(std::uint64_t session) const {
        std::vector<std::string> out;
        for (const auto& p : prompts_)
            if (p.session == session && !p.slash_position) out.push_back(p.text);
        return out;
    }
    void clear() noexcept { prompts_.clear(); }

private:
    std::vector<SentPrompt> prompts_;
};

}  // namespace nexus::app::window
