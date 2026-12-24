// What a press shows ahead of the server (v1.0.80 src/frame_host.cpp submit, cursorShown; models/PressedLook.tla): a
// prompt sent and not yet in the state the window heard shows the AI at work from the press, over the server's idle, and
// nothing a press does ever shows idle, because grey means "this AI is stopped and waiting for input". One session's.
//
// v1's state said which action it had applied. v2's shows the prompt itself, so a press ends when the state heard holds
// it: one prompt more, of the person's in the transcript or waiting in the server's queue, than there was before it and
// for each press ahead of it; or the server's word that this very press could not be delivered; or its refusal.
#pragma once

#include "session_cursor.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

class PressedPrompts {
public:
    // The person sent a prompt, as the command `id`, on the press.
    void press(std::uint64_t id) { presses_.push_back({id, held_ + presses_.size(), {}}); }
    // The server took the command: `request` is the name its failure would carry (SubmitPromptAck).
    void accepted(std::uint64_t id, std::string request) {
        for (auto& p : presses_)
            if (p.id == id) p.request = std::move(request);
    }
    // The server refused it, or its delivery failed: it is in no state to come.
    void refused(std::uint64_t id) {
        end([id](const Press& p) { return p.id == id; });
    }
    // A state heard: the prompts it holds, and the request whose delivery it says failed (empty: none).
    void hear(std::size_t held, std::string_view failed_request) {
        // Fewer than before: the conversation was cleared or cut since. What is on its way is counted from here.
        const std::size_t fewer = held < held_ ? held_ - held : 0;
        for (auto& p : presses_) p.before = p.before > fewer ? p.before - fewer : 0;
        held_ = held;
        if (!failed_request.empty()) end([&](const Press& p) { return p.request == failed_request; });
        presses_.erase(std::remove_if(presses_.begin(), presses_.end(), [held](const Press& p) { return held > p.before; }),
                       presses_.end());
    }

    // The presses not yet held, oldest first, by their ids.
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
        std::size_t before;     // the prompts a state holds without this one
        std::string request;
    };
    // Presses that will never be held: each one after such a press has one fewer before it.
    template <typename Which>
    void end(Which which) {
        std::size_t gone = 0;
        for (auto it = presses_.begin(); it != presses_.end();) {
            if (which(*it)) {
                it = presses_.erase(it);
                ++gone;
            } else {
                it->before -= std::min(it->before, gone);
                ++it;
            }
        }
    }

    std::size_t held_ = 0;
    std::vector<Press> presses_;
};

}  // namespace nexus::app::window
