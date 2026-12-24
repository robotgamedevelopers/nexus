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
        // Nothing is shown and nothing said in the conversation: the AI is told before its next prompt, which shows it to
        // nobody (v1 Hub::goalReported).
        const std::string why = said.text.empty() ? std::string("it gave no reason") : scrub_text(said.text);
        log_line(head + "command refused by the harness: " + why);
        rt.snap.summary_owed += "[nexus: Your harness did not take the goal command: " + why + ". No goal is set.]\n\n";
        return persist_session(rt.snap);
    }
    if (rt.settings.goal_waits != 0) --rt.settings.goal_waits;
    if (next.empty()) {
        rt.settings.goal_clears = false;
        // The harness holds none: nothing is owed there any more.
        if (std::exchange(rt.snap.goal_clear_owed, false) && rt.snap.goal.empty()) return persist_session(rt.snap);
    } else if (rt.snap.stopped_by_person ||
               (rt.snap.open_turn != 0 && rt.discard_steers_for_turn == rt.snap.open_turn) ||
               (rt.snap.goal_clear_owed && (rt.settings.goal_turn == 0 || rt.settings.goal_clears))) {
        // Ended by the person's stop: what is said of it until its clear shows nothing.
        if (std::exchange(rt.snap.goal_clear_owed, true)) return Status::ok();
        return persist_session(rt.snap);
    } else {
        rt.snap.goal_clear_owed = false;    // the goal they set since stands in the other's place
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
