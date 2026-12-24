// Row 2.10 (t-sp-exactly-once): what a turn's end gives back of the steers written into it.
//
// As v1's Supervisor::giveBack (src/server/supervisor.cpp:1684-1730): what was written into the turn and not taken in
// by the harness, then what was accepted and never written, goes back to the front of the session's queue, in that
// order, each as whose words it is (the person's prompt, or another AI's message). At the end of a turn the person's
// stop stopped, only another AI's message is kept (stop_rule::keptByStop): it waits while the AI is stopped and goes
// after the person's next prompt (blank_slate and submit_prompt). The person's own words given back are dropped, as
// the stop drops the person's queue.
#pragma once

#include "adapters.h"
#include "common/stop_rule.h"
#include "sessions.h"

#include <deque>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

// Returns how many were given back.
inline std::size_t give_back_steers(SessionSnapshot& snap, bool stopped_turn,
                                    std::vector<HarnessAdapter::UntakenSteer> untaken,
                                    std::deque<SessionSnapshot::PendingSteer> unwritten) {
    std::deque<SessionSnapshot::QueuedPrompt> back;
    for (auto& u : untaken) {
        if (stopped_turn && !stop_rule::keptByStop(!u.person)) continue;
        back.push_back(SessionSnapshot::QueuedPrompt{std::move(u.text), !u.person, false});
    }
    for (auto& p : unwritten) {
        if (stopped_turn && !stop_rule::keptByStop(!p.person)) continue;
        back.push_back(SessionSnapshot::QueuedPrompt{std::move(p.text), !p.person, false});
    }
    // The person who prompted after the stop, before the stopped turn closed, still goes first.
    auto at = snap.queue.begin();
    while (stopped_turn && at != snap.queue.end() && !at->is_peer && !at->is_wake) ++at;
    snap.queue.insert(at, std::make_move_iterator(back.begin()), std::make_move_iterator(back.end()));
    return back.size();
}

}  // namespace nexus::app::drivers
