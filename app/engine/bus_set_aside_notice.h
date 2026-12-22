#pragma once

// What the person is told when bus records are set aside (row 3.5, AppBus.tla NoticeAside): a commit moved
// messages, timers or board notes into bus.quarantine because this build could not read them (damaged, or
// written by a newer build). The moving commit writes a durable owed mark per record (bus.aside_owed,
// BusEngine::owed_set_aside_notices); the engine, at open and on its bus tick, puts one notice into the transcript
// of the admin AI's sessions, the conversation the person reads, with words from scripts/views/bus_notices.star,
// and only then erases the marks (BusEngine::told_set_aside).

#include "app/bus/types.h"
#include "app/drivers/sessions.h"

#include <functional>
#include <string>
#include <vector>

namespace nexus::app::engine {

// The argument list for bus_notices.star set_aside_notice: [{"corrupt": {kind: n}, "newer": {kind: n}}].
// Counts only: no key, id or byte of a record goes into the notice.
std::string set_aside_notice_args(const std::vector<bus::SetAsideMove>& moves);

// The driver sessions that are told: every session of an admin AI that the bus has not archived; when no
// admin AI has one, every session the bus has not archived. Empty when there is none yet (the notice waits).
std::vector<std::string> set_aside_notice_sessions(const drivers::DriverSessionManager& drivers,
                                                   const bus::BusState& bus_state,
                                                   const std::function<bool(const std::string&)>& is_admin);

}  // namespace nexus::app::engine
