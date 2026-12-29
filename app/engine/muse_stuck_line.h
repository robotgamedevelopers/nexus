#pragma once

// A Muse session's stuck line, said (row 2.13, part 2): when the session's host owes it (app/drivers/muse_spawns.h)
// and a turn is open, its words come from scripts/tools/driver_lines.star muse_stuck_line and go into that turn as a
// steer of no person's (DriverSessionManager::say_muse_stuck_line). A line owed with no turn open waits for the next
// turn on the same host. Called once a session at each driver poll (UnifiedServerEngine::tick_bus); it runs no program
// and waits on nothing.

#include "app/drivers/sessions.h"
#include "app/starlark/starlark.h"

#include <cstdint>
#include <string>

namespace nexus::app::engine {

inline constexpr const char* kDriverLinesModule = "scripts/tools/driver_lines.star";

// Returns whether the line was written; Muse's answer says whether it was said. Its words not to be had (no Starlark, or a call that failed) says nothing: the
// line stays owed, and the cause goes to the server's log.
bool say_muse_stuck_line(drivers::DriverSessionManager& drivers, const starlark::StarlarkHost* starlark,
                         const std::string& session_id, std::uint64_t now_ms);

} // namespace nexus::app::engine
