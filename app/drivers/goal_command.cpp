// The person's /goal (v1.0.80 src/sync/hub.cpp Hub::applyMessage, serveGoals and blankSession; docs/goals.md, "Per
// harness"). What the forms are and what is said of them is the game's (scripts/policy/goal.star).
//
//   - Claude, Codex and Grok hold goals themselves: the goal goes as the harness's own command, on its own, in its place
//     among the prompts, and is shown once the harness says it holds it (session_goal.cpp). Claude and Grok take it as a
//     prompt that is nothing else; Codex as a request on its thread, outside any turn, and starts turns for it itself.
//   - Any other harness is given the text as the person's prompt, and again on a clock while the goal stands: at most once
//     each time it is due, never while it waits already, while the person has stopped the AI, or while the driver is down.
//   - The person's stop ends the goal. One the harness holds is cleared there before the person's next prompt.
#include "sessions.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

bool harness_holds_goals(Harness h) noexcept {
    switch (h) {
        case Harness::Claude:
        case Harness::Codex:
        case Harness::Grok: return true;
        case Harness::Antigravity:
        case Harness::Muse:
        case Harness::Mock: return false;
    }
    return false;
}

Status DriverSessionManager::set_goal(const std::string& session_id, std::string text, std::uint64_t remind_ms,
                                      std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& snap = rt.snap;
    text = scrub_text(text);

    if (harness_holds_goals(snap.config.harness)) {
        const bool clear = text.empty();
        // Stopped, its goal is ended already, and its clear waits for the person's prompt.
        if (clear && snap.stopped_by_person) return Status::ok();
        rt.sending = {true, clear};
        const Status sent = submit_prompt(session_id, clear ? "/goal clear" : "/goal " + text, nullptr, false, now_ms);
        rt.sending = {};
        return sent;
    }

    const std::string was = snap.goal;
    const auto was_next = snap.goal_next_ms;
    if (text.empty()) {
        if (was.empty()) return Status::ok();
        auto queue = snap.queue;
        snap.queue.erase(std::remove_if(snap.queue.begin(), snap.queue.end(),
                                        [&](const auto& p) { return p.is_wake && p.text == was; }),
                         snap.queue.end());
        snap.goal.clear();
        snap.goal_next_ms = 0;
        const Status ps = persist_session(snap);
        if (!ps.is_ok()) {
            snap.queue = std::move(queue);
            snap.goal = was;
            snap.goal_next_ms = was_next;
        }
        return ps;
    }
    snap.goal = text;
    snap.goal_next_ms = now_ms + remind_ms;
    const Status sent = submit_prompt(session_id, std::move(text), nullptr, false, now_ms);
    if (sent.is_ok()) return persist_session(snap);
    // Never shown when the AI was not told.
    snap.goal = was;
    snap.goal_next_ms = was_next;
    return sent;
}

Status DriverSessionManager::submit_opening(const std::string& session_id, std::string text, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    it->second.sending = {false, true};
    const Status sent = submit_prompt(session_id, std::move(text), nullptr, false, now_ms);
    it->second.sending = {};
    return sent;
}

Status DriverSessionManager::remind_goal(const std::string& session_id, std::uint64_t remind_ms, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& snap = rt.snap;
    if (snap.goal_next_ms == 0 || snap.goal.empty() || now_ms < snap.goal_next_ms || snap.closed) return Status::ok();
    const auto was_next = std::exchange(snap.goal_next_ms, now_ms + remind_ms);
    const bool waits = std::any_of(snap.queue.begin(), snap.queue.end(), [&](const auto& p) { return p.text == snap.goal; });
    const bool sends = !waits && !snap.stopped_by_person && !snap.driver_down && !snap.sign_in_held && !snap.credits.out();
    if (sends) snap.queue.push_back(SessionSnapshot::QueuedPrompt{snap.goal, false, true});
    if (const Status ps = persist_session(snap); !ps.is_ok()) {
        if (sends) snap.queue.pop_back();
        snap.goal_next_ms = was_next;
        return ps;
    }
    return sends ? drain_queue_internal(rt, now_ms) : Status::ok();
}

void DriverSessionManager::end_goal_on_stop(Runtime& rt,
                                            const std::deque<SessionSnapshot::QueuedPrompt>& dropped) const {
    // One the harness has and has not answered may stand there all the same; and a command dropped from the queue was the
    // clear an earlier stop left owed, or a goal that would have taken the place of the one it ended.
    auto& snap = rt.snap;
    const bool held = !snap.goal.empty() && snap.goal_next_ms == 0;
    const bool asked = snap.open_turn != 0 && rt.command_turn == snap.open_turn;
    const bool waited = std::any_of(dropped.begin(), dropped.end(), [](const auto& p) { return p.command; });
    if ((held || asked || waited) && harness_holds_goals(snap.config.harness)) snap.goal_clear_owed = true;
    snap.goal.clear();
    snap.goal_next_ms = 0;
}

Status DriverSessionManager::write_codex_goal(Runtime& rt, const std::string& command, bool shown) {
    const std::string line = rt.adapter->encode_goal_command(command);
    if (line.empty()) return Status::refused("not a goal command");
    const auto entries = rt.snap.transcript.size();
    if (!shown) {
        rt.snap.transcript.push_back(
            SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, 0, command, false});
    }
    // Stored first, as gone from the queue: a goal set twice by a crash in between would start Codex on it twice.
    if (const Status ps = persist_session(rt.snap); !ps.is_ok()) {
        rt.snap.transcript.resize(entries);
        return ps;
    }
    if (const Status ws = rt.proc->write_line(line); !ws.is_ok()) {
        rt.snap.transcript.resize(entries);
        return ws;
    }
    return Status::ok();
}

} // namespace nexus::app::drivers
