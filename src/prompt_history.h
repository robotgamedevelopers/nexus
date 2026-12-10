// The prompt's history: in an AI tab's empty prompt, Up puts the newest thing the person typed and sent in the session
// the tab shows into the prompt, Up again the one before, and Down goes back toward the newest and, past it, to the
// empty prompt (Glenn, 2026-12-04: "In the prompt window, if the prompt is empty, can you plesae make up/down select
// through a list (with repeat) of things I have typed", "eg. history", "no wrap", "(no wrap around past top to bottom in
// history)", "history is per-AI tab, per-session.").
//
// The list is what the window already holds of that session, newest first (promptHistoryOf): the prompts the server
// still queues, the person's entries of its transcript, and commands submitted in this window, in order.
//
// A browse stands while the prompt holds the entry it recalled, unedited, in the same tab and session; a multi-line entry
// also needs the caret where the recall left it, at the end. Anything else ends it (an edit, deleting to empty, a send, a
// caret moved in a multi-line entry, another tab or session, Escape), and Up and Down are the prompt's caret keys again.
// A recall starts only from an empty prompt, so a draft is never overwritten. It stops at the oldest and at the empty
// prompt, never wrapping, and a press that changes nothing says so (no cue).
//
// Pure: no clock, no window. view.cpp routePromptHistory feeds it the keys; models/PromptHistory.tla is its model,
// bound by tests/model/prompt_history_walk.cpp.

#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "model.h"

namespace nexus {

// The person's prompts of a tab's shown session, newest first: the queue (newest last there) and then the transcript's
// person entries, each run of one text once.
inline std::vector<std::string> promptHistoryOf(const Tab& tab) {
    std::vector<std::string> out;
    const auto add = [&](const std::string& text) {
        if (text.empty() || (!out.empty() && out.back() == text)) return;
        out.push_back(text);
    };
    for (auto it = tab.queue.rbegin(); it != tab.queue.rend(); ++it) add(*it);
    for (auto it = tab.transcript.rbegin(); it != tab.transcript.rend(); ++it)
        if (it->kind == EntryKind::Person) add(it->text);
    return out;
}

// A window command can be consumed without a Person entry. Remember only those submissions, at their position
// in the session. Server entry origins stay stable when older transcript pages arrive. Queued and in-flight
// prompts precede the command even when their Person entries arrive after the command ran.
class PromptCommands {
public:
    struct Position {
        std::uint64_t through = 0;
        std::size_t ahead = 0;
    };
    static Position position(const Tab& tab, std::size_t inFlight) {
        Position at{0, tab.queue.size() + inFlight};
        for (const auto& e : tab.transcript) {
            if (e.kind != EntryKind::Person) continue;
            if (e.origin) at.through = e.origin;
            else ++at.ahead;
        }
        return at;
    }
    void add(std::size_t tab, std::uint64_t session, Position at, std::string text, std::string echo = {}) {
        if (!session || text.empty()) return;
        auto& list = commands_[{tab, session}];
        if (!list.empty() && list.back().at.through == at.through && list.back().at.ahead == at.ahead &&
                list.back().text == text) return;
        list.push_back({at, std::move(text), std::move(echo)});
    }
    std::vector<std::string> entries(const Tab& tab, std::uint64_t session) const {
        const auto it = commands_.find({tab.id, session});
        if (it == commands_.end()) return promptHistoryOf(tab);
        std::vector<std::uint64_t> origins;
        std::vector<std::string_view> messages;
        for (const auto& e : tab.transcript) {
            if (e.kind != EntryKind::Person) continue;
            messages.push_back(e.text);
            if (e.origin) origins.push_back(e.origin);
        }
        for (const auto& queued : tab.queue) messages.push_back(queued);
        std::multimap<std::size_t, std::string_view> before;
        for (const auto& command : it->second) {
            const auto seen = std::upper_bound(origins.begin(), origins.end(), command.at.through) - origins.begin();
            const auto index = std::min(messages.size(), std::size_t(seen) + command.at.ahead);
            before.emplace(index, command.text);
            // A goal set appears in the transcript as the goal text alone. Recall what the person actually entered.
            if (!command.echo.empty() && index < messages.size() && messages[index] == command.echo) messages[index] = {};
        }
        std::vector<std::string> out;
        const auto add = [&](std::string_view text) {
            if (!text.empty() && (out.empty() || out.back() != text)) out.emplace_back(text);
        };
        auto cmd = before.rbegin();
        for (auto n = messages.size();; --n) {
            while (cmd != before.rend() && cmd->first == n) add((cmd++)->second);
            if (n == 0) break;
            add(messages[n - 1]);
        }
        return out;
    }

private:
    struct Command { Position at; std::string text, echo; };
    std::map<std::pair<std::size_t, std::uint64_t>, std::vector<Command>> commands_;
};

class PromptHistory {
public:
    enum class Key { Older, Newer };
    // Where the prompt stands: the tab (Tab::id) and the session it shows, its draft, and whether the caret is at the
    // draft's end with nothing selected.
    struct Place {
        std::uint64_t tab = 0;
        std::uint64_t session = 0;
        std::string_view draft;
        bool caretAtEnd = true;
    };
    struct Step {
        bool taken = false;     // the key was the history's: it reaches nothing else
        bool changed = false;   // the prompt's text is `draft` now
        std::string draft;
    };

    // Ends a browse that no longer stands (see above). Called before each key the prompt gets.
    void observe(const Place& at) {
        if (!browsing_) return;
        const bool multiLine = recalled_.find('\n') != std::string::npos;
        if (at.tab != tab_ || at.session != session_ || at.draft != recalled_ || (multiLine && !at.caretAtEnd)) end();
    }

    // Up (Older) or Down (Newer) in the prompt, over the session's list newest first.
    Step key(Key k, const Place& at, const std::vector<std::string>& history) {
        observe(at);
        Step step;
        if (!browsing_) {
            // Only an empty prompt starts a browse, and only Up with something to recall.
            if (!at.draft.empty() || k != Key::Older || history.empty()) return step;
            browsing_ = true;
            tab_ = at.tab;
            session_ = at.session;
            index_ = 0;
            recalled_ = history[0];
            return Step{true, true, recalled_};
        }
        step.taken = true;
        if (index_ >= history.size()) index_ = history.empty() ? 0 : history.size() - 1;   // the list shrank (/clear)
        if (k == Key::Older) {
            if (index_ + 1 >= history.size()) return step;     // the oldest: nothing moves, no wrap
            recalled_ = history[++index_];
            return Step{true, true, recalled_};
        }
        if (index_ == 0) {                                      // past the newest: the empty prompt
            end();
            return Step{true, true, {}};
        }
        recalled_ = history[--index_];
        return Step{true, true, recalled_};
    }

    void end() {
        browsing_ = false;
        index_ = 0;
        recalled_.clear();
    }

    bool browsing() const { return browsing_; }
    std::size_t index() const { return index_; }
    const std::string& recalled() const { return recalled_; }

private:
    bool browsing_ = false;
    std::uint64_t tab_ = 0;
    std::uint64_t session_ = 0;
    std::size_t index_ = 0;
    std::string recalled_;
};

} // namespace nexus
