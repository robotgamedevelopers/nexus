// The config sign-in command's wait. Its one-line stdout result remains the same. An unclaimed offer can
// predate the desktop by hours. Once a window has started the flow, a lost link must not extend its budget.
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "sync/signin.h"

namespace nexus::server {

class SignInWait {
public:
    enum class Poll { WaitingForWindow, Pending, TimedOut };

    Poll poll(std::string_view reply, std::uint64_t now, std::uint64_t budget) {
        if (!started_ && reply == sync::kSignInWaiting) {
            if (announced_) return Poll::Pending;
            announced_ = true;
            return Poll::WaitingForWindow;
        }
        if (!started_) started_ = now;
        return now - *started_ >= budget ? Poll::TimedOut : Poll::Pending;
    }

private:
    std::optional<std::uint64_t> started_;
    bool announced_ = false;
};

} // namespace nexus::server
