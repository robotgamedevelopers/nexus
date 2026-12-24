// How long ago the window last heard its server (v1.0.80 link::Client::Status::heardMsAgo): the decision alone, apart
// from the link, so that it runs in unit tests and in the walk TLC checks against models/AppLinkHeard.tla. Time is an
// argument: milliseconds of any one clock that never goes back.
//
// v1's link was mosh, whose server beats every 3 seconds. v2's server says nothing while nothing changes, so silence
// alone means nothing: the window asks (WindowSync::ask_heard) once it has heard nothing for kAskHeardMs, and it is the
// unanswered question that counts. A window that drew no frame for a while, its Mac asleep or its window hidden, asks
// first and judges after, so it never takes its own sleep for its server's.
#pragma once

#include <cstdint>
#include <optional>

namespace nexus::app::sync {

// Heard nothing for this long, the window asks. As mosh's beat; with as long again for the answer it makes kQuietMs
// (session_cursor.h), after which the link counts as lost.
inline constexpr std::uint64_t kAskHeardMs = 3000;

class LinkHeard {
public:
    // After each reading of the link: whether it has the server's state, and how often it has brought anything
    // (WindowSync::arrivals). True: ask the server now.
    [[nodiscard]] bool observe(bool ready, std::uint64_t arrivals, std::uint64_t now_ms);
    // What link_lost and cursor_from take. Never more than kAskHeardMs with no question open.
    [[nodiscard]] std::uint64_t heard_ms_ago(std::uint64_t now_ms) const;
    // A question is open.
    [[nodiscard]] bool asked() const { return asked_at_.has_value(); }

private:
    bool known_ = false;
    std::uint64_t arrivals_ = 0;
    std::uint64_t heard_at_ = 0;
    std::optional<std::uint64_t> asked_at_;
};

}  // namespace nexus::app::sync
