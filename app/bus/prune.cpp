// Swap row 3.1, part 3: the rules are in prune.h.
#include "prune.h"

#include "addressing.h"
#include "scheduler.h"

#include <algorithm>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>

namespace nexus::app::bus {

namespace {

bool finished_stage(MessageStage st) {
    switch (st) {
        case MessageStage::Delivered:
        case MessageStage::Refused:
            return true;
        case MessageStage::Queued:
        case MessageStage::Held:
        case MessageStage::TakenPending:
        case MessageStage::WakeFailed:
        case MessageStage::Unknown:
        case MessageStage::Returned:
            return false;
    }
    return false;
}

// The sessions, read once per prune: every tick asks about every message.
struct SessionSets {
    std::unordered_set<std::uint64_t> archived;
    std::unordered_set<std::uint64_t> open;
    explicit SessionSets(const BusState& state) {
        for (const auto& s : state.sessions) (s.archived ? archived : open).insert(s.id);
    }
};

bool prunable(const SessionSets& sessions, const BusMessage& m) {
    // A sender that is no session of this bus (0: nexus or a bridge) has no conversation to be open.
    return finished_stage(m.stage) && sessions.archived.count(m.to_session) != 0 &&
           sessions.open.count(m.from_session) == 0;
}

} // namespace

bool message_prunable(const BusState& state, const BusMessage& m) { return prunable(SessionSets(state), m); }

std::size_t prune_finished_messages(BusState& state, bool take_live) {
    const auto before = state.messages.size();
    const SessionSets sessions(state);
    state.messages.erase(std::remove_if(state.messages.begin(), state.messages.end(),
                                        [&](const BusMessage& m) {
                                            if (take_live && sessions.archived.count(m.to_session) != 0) return true;
                                            return prunable(sessions, m);
                                        }),
                         state.messages.end());
    return before - state.messages.size();
}

std::size_t prune_spent_occurrences(BusState& state, bool take_current, bool take_aside) {
    std::set<std::string> current;
    std::set<std::string, std::less<>> aside;  // ids of wakes set aside
    if (!take_current) {
        for (const auto& w : state.wakes) current.insert(wake_occurrence_id(w));
    }
    if (!take_aside) {
        for (const auto& q : state.quarantined) {
            if (q.kind == "wake") aside.insert(q.key);
        }
    }
    // A mark is "<wake id>@<due>" (wake_occurrence_id).
    const auto of_one_aside = [&](const std::string& mark) {
        return aside.count(std::string_view(mark).substr(0, mark.rfind('@'))) != 0;
    };
    std::size_t n = 0;
    for (auto it = state.fired_occurrences.begin(); it != state.fired_occurrences.end();) {
        if (current.count(*it) == 0 && !of_one_aside(*it)) {
            it = state.fired_occurrences.erase(it);
            ++n;
        } else {
            ++it;
        }
    }
    return n;
}

PruneCounts prune_bus(BusState& state, BusFault fault) {
    PruneCounts c;
    c.messages = prune_finished_messages(state, fault == BusFault::PruneLive);
    c.fired = prune_spent_occurrences(state, fault == BusFault::PruneCurrent, fault == BusFault::PruneAsideMark);
    return c;
}

} // namespace nexus::app::bus
