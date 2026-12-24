// How long ago the window last heard its server (v1.0.80 link::Client::Status::heardMsAgo): the decision alone, apart
// from the link, so that it runs in unit tests and in the walk TLC checks against models/AppLinkHeard.tla. Time is an
// argument: milliseconds of any one clock that never goes back.
//
// read() is the one answer to "is the server heard": the pips, the "Disconnected" card and window_state's link all go by
// it. A transport that knows how its link stands (ChannelTransport::standing: one to another machine, whose link beats by
// itself) is believed, and asked nothing. For core's own server child nobody knows, and the rest of this file does:
//
// v1's link was mosh, whose server beats every 3 seconds. v2's server says nothing while nothing changes, so silence
// alone means nothing: the window asks (WindowSync::ask_heard) once it has heard nothing for kAskHeardMs, and it is the
// unanswered question that counts. A window that drew no frame for a while, its Mac asleep or its window hidden, asks
// first and judges after, so it never takes its own sleep for its server's.
#pragma once

#include "session_cursor.h"
#include "sync.h"

#include <cstdint>
#include <optional>

namespace nexus::app::sync {

// Heard nothing for this long, the window asks. As mosh's beat; with as long again for the answer it makes kQuietMs
// (session_cursor.h), after which the link counts as lost.
inline constexpr std::uint64_t kAskHeardMs = 3000;

class LinkHeard {
public:
    struct Reading {
        LinkPhase phase = LinkPhase::Connecting;
        std::uint64_t heard_ms_ago = 0;
        bool ask = false;       // WindowSync::ask_heard now
        [[nodiscard]] bool lost() const { return link_lost(phase, heard_ms_ago); }
    };
    // Each frame, after the link was read.
    [[nodiscard]] Reading read(const std::optional<ChannelTransport::Standing>& standing, bool ready,
                               std::uint64_t arrivals, std::uint64_t now_ms);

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
