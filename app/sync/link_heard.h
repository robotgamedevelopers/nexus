// How long ago the window last heard its server (v1.0.80 link::Client::Status::heardMsAgo): the decision alone, apart
// from the link, so that it runs in unit tests and in the walk TLC checks against models/AppLinkHeard.tla. Time is an
// argument: milliseconds of any one clock that never goes back.
//
// read() is the one answer to "is the server heard": the pips and the "Disconnected" card go by it. A transport that
// knows how its link stands (ChannelTransport::standing: one to another machine, whose link beats by itself) is believed,
// and asked nothing. For core's own server child nobody knows, and the rest of this file does:
//
// v1's link was mosh, whose server beats every 3 seconds. v2's server says nothing while nothing changes, so silence
// alone means nothing: the window asks (WindowSync::ask_heard) once it has heard nothing for kAskHeardMs, and the server
// is lost when as long again brings no answer. Between two frames at most kFrameGapMs of silence is counted: more is the
// window's own pause (its Mac asleep, its window hidden, core's loop held up), in which the question and its answer may
// have waited too, so the window never takes its own sleep for its server's.
#pragma once

#include "session_cursor.h"
#include "sync.h"

#include <cstdint>
#include <optional>

namespace nexus::app::sync {

// Heard nothing for this long, the window asks. As mosh's beat; with as long again for the answer it makes kQuietMs
// (session_cursor.h), after which the link counts as lost.
inline constexpr std::uint64_t kAskHeardMs = 3000;
// Chosen, not measured: far over any frame's time, and a third of what an answer is given.
inline constexpr std::uint64_t kFrameGapMs = 1000;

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

    // What link_lost and cursor_from take.
    [[nodiscard]] std::uint64_t heard_ms_ago() const { return silent_ms_; }
    // A question is open.
    [[nodiscard]] bool asked() const { return asked_; }

private:
    // Whether the link has the server's state, and how often it has brought anything (WindowSync::arrivals). True: ask.
    [[nodiscard]] bool observe(bool ready, std::uint64_t arrivals, std::uint64_t now_ms);

    bool known_ = false;
    bool asked_ = false;
    std::uint64_t arrivals_ = 0;
    std::uint64_t last_frame_ms_ = 0;
    std::uint64_t silent_ms_ = 0;
};

}  // namespace nexus::app::sync
