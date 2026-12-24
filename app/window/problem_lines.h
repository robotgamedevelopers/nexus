// The window's own sentence under a conversation: why a prompt was not sent, that an attachment is still on its way, what
// the window could not do. v1.0.80's View::problem and sync/problem_lines.h: one for each conversation, never drawn in
// another's, the newest in place of the one before it, and gone at the person's next key there, before the key is
// handled, so that what the key itself has to say still shows (src/frame_host.cpp:3015-3024).
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace nexus::app::window {

class ProblemLines {
public:
    void say(std::uint64_t session, std::string text) {
        if (text.empty()) lines_.erase(session);
        else lines_[session] = std::move(text);
    }
    // One more thing of the same moment, a line of its own.
    void say_too(std::uint64_t session, const std::string& text) {
        auto& line = lines_[session];
        line = line.empty() ? text : line + "\n" + text;
    }
    void person_acted(std::uint64_t session) { lines_.erase(session); }
    std::string of(std::uint64_t session) const {
        const auto at = lines_.find(session);
        return at == lines_.end() ? std::string() : at->second;
    }

private:
    std::map<std::uint64_t, std::string> lines_;
};

}  // namespace nexus::app::window
