// The facts of a driver session that a window shows beside its transcript (swap row t-sp-window-data):
// its usage (v1.0.80 src/sync/sessions.h SessionUsage, which the hub keeps by Hub::setSessionUsage and
// the /usage card reads) and its child agents (v1.0.80 SessionView::activeAgents, the working bar's pips,
// with each child's label, model and effort that /agents names). Facts only: counts, names and numbers.
// How they look and what they are called is the window's Starlark.
#pragma once

#include "app/drivers/sessions.h"
#include "app/sync/session_cursor.h"
#include "app/sync/session_info.h"
#include "app/store/store.h"

#include <cstdint>
#include <optional>

namespace nexus::app::engine {

// The session's usage as the window's meter record carries it; nullopt while the driver has reported none
// (v1: an empty SessionUsage is erased, never shown).
std::optional<sync::SessionMeter> session_meter_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid);

// The session's agents at work: the parent's harness, model and effort, the children's count and each
// child's label, model and effort, in the order the harness started them.
sync::SessionAgentsRecord session_agents_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid);

// What the session is: its AI, harness, account, model and effort (v1 SessionInfo).
sync::SessionInfoRecord session_info_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid);

// Whether the session's AI is out of credits, when they come back and on which account (v1 Credits).
sync::SessionCreditsRecord session_credits_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid);

// The goal its harness holds (v1 SessionInfo::goal).
sync::SessionGoalRecord session_goal_facts(const drivers::SessionSnapshot& snap, std::uint64_t sid);

// Writes the info, credits and goal records when they differ from the stored one (no goal: no record), and the meter and agents records when they differ from what it holds: a tick that changed
// nothing writes nothing. With no usage known the meter record is erased, and with no agents at work the
// agents record is.
store::Status publish_session_facts(store::Store& store, sync::SessionCursorEngine& cursor,
                                    const drivers::SessionSnapshot& snap, std::uint64_t sid);

}  // namespace nexus::app::engine
