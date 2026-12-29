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

// The file a long paste goes as (v1 src/frame_host.cpp).
inline constexpr std::string_view kPastedName = "pasted.txt";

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

// Whether an image or a file goes with the next message. One that is loading or failed does not (v1 src/attachments.cpp
// readyIn).
inline bool has_ready_image(const DraftState& draft) noexcept {
    return std::any_of(draft.quoted_images.begin(), draft.quoted_images.end(), ready_image);
}

// Whether something is held above the prompt: text, or an image that goes with the next message.
inline bool holds(const DraftState& draft) noexcept { return !draft.held_text.empty() || has_ready_image(draft); }

// Whether the prompt has anything of the person's that was not sent.
inline bool unsent(const DraftState& draft) noexcept {
    return !draft.text.empty() || !draft.quoted_text_blocks.empty() || !draft.held_text.empty() || !draft.quoted_images.empty();
}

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

// The place of a message among those of its session, by the command that carries it; and of one that no command carries
// yet, its files still on their way, pressed after the command `last`.
inline std::uint64_t order_of_command(std::uint64_t id) noexcept { return 2 * id; }
inline std::uint64_t pressed_after(std::uint64_t last) noexcept { return 2 * last + 1; }

// A message that was sent and came back (refused, or its upload failed) is held again, and its images wait again: in the
// order the person pressed them, which is not always the order they come back in, and ahead of what was held and quoted
// since.
inline void hold_again(DraftState& draft, std::uint64_t order, std::string text, std::vector<QuotedImageRef> images = {}) {
    if (text.empty() && images.empty()) return;
    std::size_t at = 0, image_at = 0;
    auto place = draft.returned.begin();
    for (; place != draft.returned.end() && place->order <= order; ++place) {
        if (place->bytes != 0) at += place->bytes + kHeldJoin.size();
        image_at += place->images;
    }
    draft.returned.insert(place, ReturnedMessage{order, text.size(), images.size()});
    if (!text.empty()) {
        if (at < draft.held_text.size()) text += kHeldJoin;
        else if (!draft.held_text.empty()) text.insert(0, kHeldJoin);
        draft.held_text.insert(std::min(at, draft.held_text.size()), text);
    }
    // The newest image can have been taken away since: what is left is still in order.
    const auto first = static_cast<std::ptrdiff_t>(std::min(image_at, draft.quoted_images.size()));
    draft.quoted_images.insert(draft.quoted_images.begin() + first, std::make_move_iterator(images.begin()),
                               std::make_move_iterator(images.end()));
}

// A command that came back is in the prompt, when nothing was typed since.
inline void type_again(DraftState& draft, std::string text) {
    if (!draft.text.empty()) return;
    draft.text = std::move(text);
    draft.caret = draft.selection_anchor = draft.text.size();
}

// The messages that came back and are all sent again are forgotten: a prompt with none is written as it was before them.
inline void forget_sent(DraftState& draft) {
    draft.returned.erase(std::remove_if(draft.returned.begin(), draft.returned.end(),
                                        [](const ReturnedMessage& m) { return m.bytes == 0 && m.images == 0; }),
                         draft.returned.end());
}

// The message a send takes: the held text, then the draft. Both are then empty; the images stay for the caller.
inline std::string take(DraftState& draft) {
    (void)hold(draft);
    clear_text(draft);
    for (auto& message : draft.returned) message.bytes = 0;
    forget_sent(draft);
    return std::exchange(draft.held_text, {});
}

// The person takes away the newest image.
inline void remove_newest_image(DraftState& draft) {
    if (draft.quoted_images.empty()) return;
    draft.quoted_images.pop_back();
    std::uint64_t left = draft.quoted_images.size();
    for (auto& message : draft.returned) {
        message.images = std::min(message.images, left);
        left -= message.images;
    }
    forget_sent(draft);
}

// The images `which` picks, out of the draft; the rest stay, in order, each still its message's.
template <class Which>
std::vector<QuotedImageRef> take_images(DraftState& draft, Which which) {
    std::vector<QuotedImageRef> taken, kept;
    std::size_t at = 0;
    const auto sift = [&](std::uint64_t count) {
        const auto before = kept.size();
        for (; count != 0 && at < draft.quoted_images.size(); --count, ++at) {
            auto& image = draft.quoted_images[at];
            (which(image) ? taken : kept).push_back(std::move(image));
        }
        return static_cast<std::uint64_t>(kept.size() - before);
    };
    for (auto& message : draft.returned) message.images = sift(message.images);
    (void)sift(draft.quoted_images.size());
    draft.quoted_images = std::move(kept);
    forget_sent(draft);
    return taken;
}

// The images a send takes with it: the ready ones. What is loading or failed waits (v1 src/attachments.cpp take).
inline std::vector<QuotedImageRef> take_images(DraftState& draft) { return take_images(draft, ready_image); }

// Everything the person has not sent. False when there was nothing to clear.
inline bool clear(DraftState& draft) {
    const bool had = unsent(draft);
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
    std::optional<std::uint64_t> slash_position{};
    bool answered = false;   // the server took it: it is the server's to keep now
    // A message that went with files: the person's own words and his images, which `text` has as the files' places.
    std::string typed{};
    std::vector<QuotedImageRef> images{};
    std::string placed{};    // the text the server was sent, with the files' places in it

    bool with_files() const noexcept { return !images.empty(); }
};

namespace composer {

// A message the server did not take is the person's again, as he wrote it.
inline void take_back(DraftState& draft, SentPrompt sent) {
    if (sent.slash_position) {
        type_again(draft, std::move(sent.text));
    } else if (sent.with_files()) {
        hold_again(draft, order_of_command(sent.id), std::move(sent.typed), std::move(sent.images));
    } else {
        hold_again(draft, order_of_command(sent.id), std::move(sent.text));
    }
}

}  // namespace composer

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
        if (!accepted) {
            SentPrompt out = std::move(*at);
            prompts_.erase(at);
            return out;
        }
        at->typed.clear();      // the server has the files
        at->placed.clear();
        at->images.clear();
        SentPrompt out = *at;
        if (at->slash_position) prompts_.erase(at);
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
