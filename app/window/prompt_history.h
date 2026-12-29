// The prompt's history (v1.0.80 src/prompt_history.h, carried): in an AI tab's empty prompt, Up puts the newest thing the
// person sent in the session the tab shows into the prompt, Up again the one before, and Down goes back toward the newest
// and, past it, to the empty prompt. It never wraps, and it is each session's own.
//
// A browse stands while the prompt holds the entry it recalled, unedited, in the same tab and session; an entry of more
// than one line also needs the caret where the recall left it, at the end. Anything else ends it (an edit, a send, a caret
// moved in such an entry, another tab or session, Escape), and Up and Down are the prompt's caret keys again. A recall
// starts only from an empty prompt, so a draft is never overwritten.
//
// Pure: no clock, no window. WindowShell::route_prompt_history feeds it the keys and the list; models/PromptHistory.tla is
// its model, bound by tests/prompt_history_walk.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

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

}  // namespace nexus::app::window
