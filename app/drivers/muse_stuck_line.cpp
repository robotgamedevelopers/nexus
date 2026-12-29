// A Muse session's stuck line, said (row 2.13, part 2; v1 drivers/rpc/nexus_rpc/backends.py muse_slots and muse_owed,
// main at e83970d9a, #2149). The first spawn on a host that fails with Muse's admission conflict owes the AI one line
// (muse_spawns.h); the engine gives its words (scripts/tools/driver_lines.star, app/engine/muse_stuck_line.cpp) while
// the host owes it and a turn is open, and it goes into that turn as a steer of no person's, the way another AI's
// message steers a turn, once Muse has named the turn (its turn/start answer), so the steer says which turn it is for.
// A line owed while no turn is open, or one a turn refused, waits for the next turn on the same host; a new host has a
// new adapter, and with it nothing owed. Nothing here changes how turns open, queue or hold: it is a steer.
#include "sessions.h"

#include <utility>

namespace nexus::app::drivers {

bool DriverSessionManager::say_muse_stuck_line(const std::string& session_id, std::string text,
                                               std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end() || text.empty()) return false;
    Runtime& rt = it->second;
    if (rt.snap.config.harness != Harness::Muse || !rt.adapter || !rt.adapter->muse_stuck_ready()) return false;
    if (rt.snap.open_turn == 0) return false;
    if (!steer_open_turn(session_id, std::move(text), /*person=*/false, nullptr, now_ms).is_ok()) return false;
    // Written. Muse's answer to it says whether the turn took it (adapters.cpp muse_stuck_answer).
    rt.adapter->muse_stuck_sent();
    sync_steer_tracking(rt);
    return true;
}

} // namespace nexus::app::drivers
