// /restart: the person's restart of one AI, on the server (v1 #2018, rowan/restart-on-1903; Glenn, 2026-12-11:
// "Restart should restart. It takes priority." / "Just. Restart." / "you should probably implicitly /stop before you
// restart"; 2026-12-12: "restart is only meant to restart that AI that is driving the session", "blank slate").
//
// One function, three steps, in this order:
//   1. the stop path: stop_open_turn, the very call /stop makes, so whatever /stop clears a restart clears too and
//      the two cannot drift;
//   2. the old driver ends (hard), and its turn state is dropped as for any ended driver (reset_dead_driver);
//   3. a fresh driver starts on the same vendor session (the context is the one thing kept), unless a sign-in hold
//      stands: only a sign-in lifts that, so the AI is left stopped and down, waiting for it.
// Nothing in it refuses or asks. A failed start is the start's own status, returned after steps 1 and 2 are done.
// A restart cuts the turn because the person asked; it owes the AI no RETURNED notice (that is for a crash).
#include "sessions.h"

namespace nexus::app::drivers {

Status DriverSessionManager::restart_driver(const std::string& session_id, std::uint64_t now_ms,
                                            std::vector<int> preserve_fds, std::optional<int> dial_fd) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms != 0) last_now_ms_ = now_ms;

    // 1. The stop path. A driver that cannot take the stop line (gone, or stdin closed) is ended below anyway.
    (void)stop_open_turn(session_id);

    // 2. The old driver ends.
    Runtime& rt = it->second;
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    rt.started_key.clear();
    rt.eof_since_ms.reset();
    rt.eof_polls = 0;
    reset_dead_driver(rt);
    rt.snap.durable_live = false;
    rt.snap.driver_down = false;
    rt.snap.return_carried = false;

    // 3. A fresh driver, unless a sign-in hold stands.
    if (rt.snap.sign_in_held) {
        rt.snap.driver_down = true;
        return persist_session(rt.snap);
    }
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    return start_driver(session_id, std::move(preserve_fds), dial_fd);
}

} // namespace nexus::app::drivers
