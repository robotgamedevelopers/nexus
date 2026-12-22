// Swap row 3.1, part 3: the rules are in prune.h.
#include "prune.h"

#include "addressing.h"
#include "scheduler.h"

#include <algorithm>
#include <set>
#include <string>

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

bool session_archived(const BusState& state, std::uint64_t id) {
    const auto* s = find_session(state, id);
    return s != nullptr && s->archived;
}

} // namespace

bool message_prunable(const BusState& state, const BusMessage& m) {
    if (!finished_stage(m.stage)) return false;
    if (!session_archived(state, m.to_session)) return false;
    return m.from_session == 0 || find_session(state, m.from_session) == nullptr ||
           session_archived(state, m.from_session);
}

std::size_t prune_finished_messages(BusState& state, bool take_live) {
    const auto before = state.messages.size();
    state.messages.erase(std::remove_if(state.messages.begin(), state.messages.end(),
                                        [&](const BusMessage& m) {
                                            if (take_live && session_archived(state, m.to_session)) return true;
                                            return message_prunable(state, m);
                                        }),
                         state.messages.end());
    return before - state.messages.size();
}

std::size_t prune_spent_occurrences(BusState& state, bool take_current) {
    std::set<std::string> current;
    if (!take_current) {
        for (const auto& w : state.wakes) current.insert(wake_occurrence_id(w));
    }
    std::size_t n = 0;
    for (auto it = state.fired_occurrences.begin(); it != state.fired_occurrences.end();) {
        if (current.count(*it) == 0) {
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
    c.fired = prune_spent_occurrences(state, fault == BusFault::PruneCurrent);
    return c;
}

} // namespace nexus::app::bus
