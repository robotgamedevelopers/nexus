// A session's goal as its harness holds it (v1.0.80 src/sync/hub.cpp Hub::goalReported; docs/goals.md, "Per harness").
//
// The harness is asked nothing here and nothing is repeated to it: it says when it holds a goal, and when it no longer
// does (HarnessAdapter: Codex's thread/goal notifications and the thread's goal read when a driver attaches to it,
// Grok's goal_updated, Claude's own answers). What it said last is the session's goal, kept with the session, so a
// restart shows it again. The objective of a goal goes nowhere but the session: the log gives its length alone.
#include "sessions.h"

#include <utility>

namespace nexus::app::drivers {

Status DriverSessionManager::goal_reported(Runtime& rt, const proto::Goal& said) {
    const std::string head = "nexus drivers[" + rt.snap.config.session_id + "]: goal ";
    std::string next;
    if (said.state == "set") {
        next = scrub_text(said.text);
        if (next.empty()) return Status::ok();
    } else if (said.state != "cleared") {
        log_line(head + "command refused by the harness: " + scrub_text(said.text));
        return Status::ok();
    }
    // Stopped by the person, it is cleared before their next prompt: what is said of it until then shows nothing.
    if (!next.empty() && (rt.snap.stopped_by_person || rt.snap.goal_clear_owed)) {
        if (std::exchange(rt.snap.goal_clear_owed, true)) return Status::ok();
        return persist_session(rt.snap);
    }
    if (rt.snap.goal == next && rt.snap.goal_next_ms == 0) return Status::ok();
    const std::size_t length = next.empty() ? rt.snap.goal.size() : next.size();
    std::swap(rt.snap.goal, next);
    const auto was_next = std::exchange(rt.snap.goal_next_ms, 0);      // the harness's own from here on
    if (const Status ps = persist_session(rt.snap); !ps.is_ok()) {
        std::swap(rt.snap.goal, next);
        rt.snap.goal_next_ms = was_next;
        return ps;
    }
    log_line(head + (rt.snap.goal.empty() ? "stopped, " : "set (the harness holds it), ") + std::to_string(length) + " bytes");
    return Status::ok();
}

} // namespace nexus::app::drivers
