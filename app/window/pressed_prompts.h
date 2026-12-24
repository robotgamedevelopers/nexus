// What a press shows ahead of the server (v1.0.80 src/frame_host.cpp submit, cursorShown; models/PressedLook.tla): a
// prompt sent and not yet in the state the window heard shows the AI at work from the press, over the server's idle, and
// nothing a press does ever shows idle, because grey means "this AI is stopped and waiting for input". One session's.
//
// A press ends when the state heard says the server has applied it (sync::read_prompts_applied, v1's nextAction): what
// came of it, taken, queued or failed, is in that state. Or when the server refused the command.
#pragma once

#include "session_cursor.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace nexus::app::window {

class PressedPrompts {
public:
    // The person sent a prompt, as the command `id`, on the press.
    void press(std::uint64_t id) { presses_.push_back({id, 0}); }
    // The server took the command, at `place` in its outbox (SubmitPromptAck::enqueue_seq).
    void accepted(std::uint64_t id, std::uint64_t place) {
        for (auto& p : presses_)
            if (p.id == id) p.place = place;
    }
    void refused(std::uint64_t id) {
        end([id](const Press& p) { return p.id == id; });
    }
    // A state heard, which has applied the session's prompts up to `applied`.
    void hear(std::uint64_t applied) {
        end([applied](const Press& p) { return p.place != 0 && p.place <= applied; });
    }

    bool empty() const noexcept { return presses_.empty(); }
    // The presses not yet applied, oldest first, by their ids.
    std::vector<std::uint64_t> outgoing() const {
        std::vector<std::uint64_t> ids;
        for (const auto& p : presses_) ids.push_back(p.id);
        return ids;
    }
    // The cursor to show for the server's: at work over its idle while a press is on its way.
    sync::CursorState shown(sync::CursorState served) const {
        return served == sync::CursorState::Idle && !presses_.empty() ? sync::CursorState::Busy : served;
    }

private:
    struct Press {
        std::uint64_t id;
        std::uint64_t place;    // 0: the server has not answered yet
    };
    template <typename Which>
    void end(Which which) {
        presses_.erase(std::remove_if(presses_.begin(), presses_.end(), which), presses_.end());
    }

    std::vector<Press> presses_;
};

}  // namespace nexus::app::window
