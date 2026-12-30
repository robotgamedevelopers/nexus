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
    if (!said.request.empty() && said.request == rt.settings.codex_request) {
        rt.settings.codex_asked = false;
        rt.settings.codex_command_answered = true;
        if (said.state == "refused" || rt.settings.codex_command == kGoalClear) rt.settings.codex_command.clear();
    }
    if (said.state == "answered") return Status::ok();
    std::string next;
    if (said.state == "set") {
        next = scrub_text(said.text);
        if (next.empty()) return Status::ok();
    } else if (said.state != "cleared") {
        // Claude answers its other commands in the same way: only one it was given for a goal is an answer to it.
        if (said.state == "said" && (rt.settings.goal_waits == 0 || rt.settings.goal_turn != rt.snap.open_turn)) return Status::ok();
        if (rt.settings.goal_waits != 0) --rt.settings.goal_waits;
        // Redacted whole, then cut, between characters: a secret cut in two would pass for none.
        std::string why = said.text.empty() ? std::string("it gave no reason") : scrub_text(said.text);
        if (constexpr std::size_t kMost = 400; why.size() > kMost) {
            std::size_t end = kMost;
            while (end > 0 && (static_cast<unsigned char>(why[end]) & 0xC0) == 0x80) --end;
            why.resize(end);
        }
        goal_refused(rt, why);
        return persist_session(rt.snap);
    }
    if (rt.settings.goal_waits != 0) --rt.settings.goal_waits;
    if (next.empty()) {
        rt.settings.goal_clears = false;
        if (rt.settings.codex_command_answered) rt.settings.codex_command.clear();  // not one set since and not answered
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
