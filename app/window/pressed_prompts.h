// What a press shows ahead of the server (v1.0.80 src/frame_host.cpp submit, cursorShown; models/PressedLook.tla): a
// prompt sent and not yet in the state the window heard shows the AI at work from the press, over the server's idle, and
// nothing a press does ever shows idle, because grey means "this AI is stopped and waiting for input". One session's.
//
// A press ends when the state heard says the server has applied it (sync::read_prompts_applied, v1's nextAction): what
// came of it, taken, queued or failed, is in that state. Or when the server refused the command, or answered it with no
// place to wait for (a server of another version, or a command that was no prompt); or when a file of it did not arrive.
#pragma once

#include "session_cursor.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace nexus::app::window {

class PressedPrompts {
public:
    // The id of a prompt pressed whose files are still on their way to the server: no command carries it yet (v1's
    // action 0, FrameHost::deliver and completeUpload). A session has one at most.
    static constexpr std::uint64_t kUnsent = 0;

    // The person sent a prompt, as the command `id`, or kUnsent, on the press.
    void press(std::uint64_t id) { presses_.push_back({id, 0}); }
    // The files arrived, and the command `id` carries it. False when no press waited for its files.
    bool sent(std::uint64_t id) {
        for (auto& p : presses_) {
            if (p.id != kUnsent) continue;
            p.id = id;
            return true;
        }
        return false;
    }
    // The server's answer to a command: its place in the outbox (SubmitPromptAck::enqueue_seq), or the end of the press.
    void answered(const sync::CommandResult& result) {
        sync::SubmitPromptAck ack;
        if (!result.accepted || !sync::decode_submit_prompt_ack(result.payload, ack)) return drop(result.cmd_seq);
        for (auto& p : presses_)
            if (p.id == result.cmd_seq) p.place = ack.enqueue_seq;
    }
    // The press came to nothing.
    void drop(std::uint64_t id) {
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
