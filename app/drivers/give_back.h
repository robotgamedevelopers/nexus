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

#include <algorithm>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

// What a steer shows when it becomes a prompt: nothing more, if its entry was made when it was steered.
inline std::optional<std::vector<std::string>> shown_already(const SessionSnapshot::PendingSteer& steer) {
    if (!steer.bus_shown) return std::nullopt;
    return std::vector<std::string>{};
}

// Returns how many were given back. `goals`: the harness holds goals, and a command of the person's for one goes back as
// a command, its entry shown already when it was written (goal_command.cpp); `goals_back` counts those.
inline std::size_t give_back_steers(SessionSnapshot& snap, bool stopped_turn,
                                    std::vector<HarnessAdapter::UntakenSteer> untaken,
                                    std::deque<SessionSnapshot::PendingSteer> unwritten, bool goals = false,
                                    std::size_t* goals_back = nullptr) {
    std::deque<SessionSnapshot::QueuedPrompt> back;
    const auto give = [&](std::string text, bool person, std::optional<std::vector<std::string>> shown, std::uint64_t bus_give,
                          bool was_written) {
        const bool command = person && goals && text.rfind("/goal ", 0) == 0;
        if (command && goals_back != nullptr) ++*goals_back;
        const bool text_is_clear = text == kGoalClear;      // nexus's own word, which nothing shows
        SessionSnapshot::QueuedPrompt again{std::move(text), !person, false, command && (was_written || text_is_clear), std::move(shown)};
        again.command = command;
        again.give = bus_give;
        back.push_back(std::move(again));
    };
    for (auto& u : untaken) {
        if (stopped_turn && !stop_rule::keptByStop(!u.person)) continue;
        std::optional<std::vector<std::string>> shown;
        std::uint64_t bus_give = 0;
        if (!u.person) {
            const auto sent = std::find_if(snap.peer_steers_sent.begin(), snap.peer_steers_sent.end(),
                                           [&](const auto& s) { return s.steer_id == u.steer_id; });
            if (sent != snap.peer_steers_sent.end()) {
                shown = shown_already(*sent);
                bus_give = sent->give;
            }
        }
        give(std::move(u.text), u.person, std::move(shown), bus_give, true);
    }
    for (auto& p : unwritten) {
        if (stopped_turn && !stop_rule::keptByStop(!p.person)) continue;
        auto shown = shown_already(p);
        give(std::move(p.text), p.person, std::move(shown), p.give, false);
    }
    // The person who prompted after the stop, before the stopped turn closed, still goes first.
    auto at = snap.queue.begin();
    while (stopped_turn && at != snap.queue.end() && !at->is_peer && !at->is_wake) ++at;
    snap.queue.insert(at, std::make_move_iterator(back.begin()), std::make_move_iterator(back.end()));
    return back.size();
}

}  // namespace nexus::app::drivers
