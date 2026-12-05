// Undo close for terminal tabs (Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its good ideas";
// Rex's Undo Close, docs/terminals.md "Undo close"): Command-W on a terminal's tab takes the tab away at once, as
// before, but its shell keeps running, out of every tab, for a while (the window answer's terminal_undo_close_seconds,
// 600 as shipped); Command-Shift-T brings the newest one back in its place with its shell and scrollback as they were.
// Once its time is past, or its shell ends, the shell ends as a close ended it before.
//
// ClosedTerminals is the list of those terminals, newest last, and what decides when each ends. It is pure: no shell,
// no clock. Time is the caller's argument (View::time, the frame's), so a test moves it as it likes.

#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace nexus {

// A terminal whose tab was closed and whose shell is kept: its tab's id (the shells are keyed by it), the group its tab
// stood in and its place among that group's tabs (0 the first), and when it was closed, in the caller's seconds.
struct ClosedTerminal {
    std::size_t id = 0;
    std::string group;
    std::size_t slot = 0;
    double closedAt = 0;
};

class ClosedTerminals {
public:
    // The most kept at once: a close past it ends the oldest kept shell (the server runs at most 16 terminals,
    // sync::kMaxTerminals; a desktop keeps no more).
    static constexpr std::size_t kMost = 16;

    // Keeps `c` as the newest. Returns the ids of the shells to end now: the oldest, while more than kMost are kept.
    std::vector<std::size_t> keep(ClosedTerminal c) {
        std::vector<std::size_t> ends;
        kept_.push_back(std::move(c));
        while (kept_.size() > kMost) {
            ends.push_back(kept_.front().id);
            kept_.pop_front();
        }
        return ends;
    }

    // The newest kept, no longer kept; none when nothing is.
    std::optional<ClosedTerminal> takeNewest() {
        if (kept_.empty()) return std::nullopt;
        ClosedTerminal c = std::move(kept_.back());
        kept_.pop_back();
        return c;
    }

    // The ids of the shells whose time is past at `now` (kept `grace` seconds or longer: a grace of 0 or less ends
    // every one), no longer kept, oldest first.
    std::vector<std::size_t> expire(double now, double grace) {
        std::vector<std::size_t> ends;
        while (!kept_.empty() && (grace <= 0 || now - kept_.front().closedAt >= grace)) {
            ends.push_back(kept_.front().id);
            kept_.pop_front();
        }
        // Kept in the order closed, so the oldest go first; a clock that went back (a test, a host) ends none early.
        return ends;
    }

    // `id` no longer kept (its shell ended on its own); false if it was not.
    bool remove(std::size_t id) {
        for (auto it = kept_.begin(); it != kept_.end(); ++it) {
            if (it->id == id) {
                kept_.erase(it);
                return true;
            }
        }
        return false;
    }

    // Every id kept, oldest first; and the shells to end at exit.
    std::vector<std::size_t> ids() const {
        std::vector<std::size_t> out;
        for (const auto& c : kept_) out.push_back(c.id);
        return out;
    }
    bool empty() const { return kept_.empty(); }
    std::size_t size() const { return kept_.size(); }

private:
    std::deque<ClosedTerminal> kept_;   // oldest first
};

} // namespace nexus
