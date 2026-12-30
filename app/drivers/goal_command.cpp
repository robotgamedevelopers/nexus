// The person's /goal (v1.0.80 src/sync/hub.cpp Hub::applyMessage, serveGoals and blankSession; docs/goals.md, "Per
// harness"). What the forms are and what is said of them is the game's (scripts/policy/goal.star).
//
//   - Claude, Codex and Grok hold goals themselves: the goal goes as the harness's own command, on its own, and is shown
//     once the harness says it holds it (session_goal.cpp). Claude takes it into the turn that runs, since a goal is one
//     long turn there, and Grok as its next prompt; Codex as a request on its thread, at once, outside any turn. The turns
//     Codex then starts by itself are its adapter's to take up.
//   - Any other harness is given the text as the person's prompt, and again on a clock while the goal stands: at most once
//     each time it is due, never while it waits already, while the person has stopped the AI, or while the driver is down.
//   - The person's stop ends the goal. One the harness holds is cleared there right before the person's next prompt, or
//     nexus's own "go on" (drain_queue_internal), and is owed until the harness has carried the clear out.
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
        // Stopped, or ready after a restart, its goal is ended already, and its clear waits for the person's prompt: this is
        // none, and what other AIs sent goes on waiting for one.
        if (clear && (snap.stopped_by_person || snap.await_person)) return Status::ok();
        const std::string command = clear ? std::string(kGoalClear) : "/goal " + text;
        const bool in_turn = snap.open_turn != 0 && rt.proc && !rt.closing_since_ms && !snap.stopped_by_person &&
                             !turn_stopping(rt);
        if (in_turn && snap.config.harness == Harness::Codex && rt.codex_boot == Runtime::CodexBoot::Ready) {
            rt.prompt_unwritten = false;
            Status ws = Status::ok();
            if (snap.goal_clear_owed && !clear) ws = write_codex_goal(rt, std::string(kGoalClear), true);
            if (ws.is_ok()) ws = write_codex_goal(rt, command, clear);
            if (ws.is_ok() || !rt.prompt_unwritten) return ws;
            // Codex had died: it waits behind the turn, as a prompt does.
        }
        // Not while the open turn's own prompt waits for a turn of Claude's own: it goes after that prompt, once, as what
        // is queued does (take_queue). Nor while a message on its way into the turn waits for its pictures: it goes in
        // after that one (goals_into_turn).
        const bool behind = rt.images_job != 0 && (rt.take.reads_pictures || !snap.pending_steers.empty());
        if (in_turn && snap.config.harness == Harness::Claude && rt.unsent_prompt.empty() && !behind) {
            bool written = false;
            const Status ss = claude_goal_into_turn(rt, command, now_ms, written);
            if (written || store_.failed()) return ss;
            // Not taken there: it waits for the turn's end, as a prompt does.
        }
        rt.sending = {true, clear};
        const Status sent = submit_prompt(session_id, command, nullptr, false, now_ms);
        rt.sending = {};
        return sent;
    }

    const std::string was = snap.goal;
    const auto was_next = snap.goal_next_ms;
    const auto limit = snap.limit;
    // A reminder of the goal that ends here, or is replaced, and waits still is not given.
    std::deque<SessionSnapshot::QueuedPrompt> queue;
    const auto is_reminder = [&](const auto& p) { return p.is_wake && p.text == was; };
    const bool reminded = !was.empty() && std::any_of(snap.queue.begin(), snap.queue.end(), is_reminder);
    if (reminded) {
        queue = snap.queue;
        snap.queue.erase(std::remove_if(snap.queue.begin(), snap.queue.end(), is_reminder), snap.queue.end());
        if (limit.request && limit.waits != SessionSnapshot::Limit::Waits::No && (snap.queue.empty() || !snap.queue.front().unfinished)) snap.limit = {};   // the reminder was its request
    }
    if (text.empty()) {
        if (was.empty()) return Status::ok();
        snap.goal.clear();
        snap.goal_next_ms = 0;
        const Status ps = persist_session(snap);
        if (!ps.is_ok()) {
            snap.limit = limit;
            if (reminded) snap.queue = std::move(queue);
            snap.goal = was;
            snap.goal_next_ms = was_next;
        }
        return ps;
    }
    const auto left = snap.queue.size();
    const auto turn = snap.next_turn;
    snap.goal = text;
    snap.goal_next_ms = now_ms + remind_ms;
    const Status sent = submit_prompt(session_id, std::move(text), nullptr, false, now_ms);
    if (sent.is_ok()) return persist_session(snap);
    // Never shown when the AI was not told.
    snap.goal = was;
    snap.goal_next_ms = was_next;
    if (reminded && snap.queue.size() == left && snap.next_turn == turn) {
        snap.queue = std::move(queue);
        snap.limit = limit;
    }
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
    if (sends) snap.queue.push_back(SessionSnapshot::QueuedPrompt::go_on(snap.goal));
    if (const Status ps = persist_session(snap); !ps.is_ok()) {
        if (sends) snap.queue.pop_back();
        snap.goal_next_ms = was_next;
        return ps;
    }
    return sends ? drain_queue_internal(rt, now_ms) : Status::ok();
}

Status DriverSessionManager::claude_goal_into_turn(Runtime& rt, const std::string& command, std::uint64_t now_ms,
                                                   bool& written) {
    if (rt.snap.goal_clear_owed && command != kGoalClear &&
        !(rt.settings.goal_turn == rt.snap.open_turn && rt.settings.goal_clears)) {
        // The clear is nexus's own: what the person sent is the goal after it.
        const std::string persons = std::exchange(person_give_, {});
        const Status cs = goal_into_turn(rt, std::string(kGoalClear), now_ms, written);
        person_give_ = persons;
        if (!written || !cs.is_ok()) return cs;
    }
    return goal_into_turn(rt, command, now_ms, written);
}

Status DriverSessionManager::goals_into_turn(Runtime& rt, bool only_first, std::uint64_t now_ms) {
    auto& queue = rt.snap.queue;
    while (rt.snap.config.harness == Harness::Claude && rt.snap.open_turn != 0 && rt.proc && !rt.closing_since_ms &&
           !rt.snap.stopped_by_person && !turn_stopping(rt) && rt.unsent_prompt.empty() && rt.images_job == 0 &&
           rt.snap.pending_steers.empty()) {
        const auto goal = std::find_if(queue.begin(), queue.end(), [](const auto& p) { return p.command; });
        if (goal == queue.end() || (only_first && goal != queue.begin())) break;
        const auto place = goal - queue.begin();
        SessionSnapshot::QueuedPrompt taken = std::move(*goal);
        queue.erase(goal);
        bool written = false;
        const Status ss = claude_goal_into_turn(rt, taken.text, now_ms, written);
        if (!written) queue.insert(queue.begin() + place, std::move(taken));     // the turn's end sends it, as a prompt
        if (!written || !ss.is_ok()) return ss;
    }
    return Status::ok();
}

Status DriverSessionManager::goal_into_turn(Runtime& rt, const std::string& command, std::uint64_t now_ms, bool& written) {
    const std::uint64_t steer_id = rt.next_steer_id;
    const bool was_peer = rt.snap.open_turn_is_peer;
    const Status ss = steer_open_turn(rt.snap.config.session_id, command, /*person=*/true, nullptr, now_ms);
    written = rt.adapter->in_flight_steers().count(steer_id) != 0;
    if (!written) return ss;
    note_goal_command(rt, rt.snap.open_turn, command);
    if (command != kGoalClear) show_in_turn(rt, command, was_peer, true);
    rt.take.steered.push_back({steer_id, command});     // given back when the turn fails, and said when its driver goes
    return persist_session(rt.snap);
}

void DriverSessionManager::note_goal_command(Runtime& rt, std::uint64_t turn, std::string_view command) const {
    if (rt.settings.goal_turn != turn) {
        rt.settings.goal_waits = 0;
        rt.settings.goal_clears = false;
    }
    rt.settings.goal_turn = turn;
    ++rt.settings.goal_waits;
    if (command == kGoalClear) rt.settings.goal_clears = true;
}

void DriverSessionManager::settle_goal_turn(Runtime& rt, std::uint64_t turn, bool carried_out, std::size_t given_back) const {
    if (rt.settings.codex_command_answered) rt.settings.codex_command.clear();  // the thread holds it, and goes on with it after a turn
    if (rt.settings.goal_turn != turn) return;
    const bool cut = rt.discard_steers_for_turn == turn || rt.take.stopped_turn == turn;
    if (rt.snap.config.harness == Harness::Claude && !cut && !rt.settings.goal_clears && rt.settings.goal_waits > given_back)
        goal_refused(rt, "Claude ended the turn without running its /goal command");
    // A clear whose turn ended is carried out, whatever the harness said of it; one the stop cut may not be.
    if (carried_out && rt.settings.goal_clears && rt.settings.command_turn == turn && !cut)
        rt.snap.goal_clear_owed = false;
    rt.settings.goal_turn = 0;
    rt.settings.goal_waits = 0;
}

void DriverSessionManager::goal_refused(Runtime& rt, const std::string& why) const {
    // Nothing is shown and nothing said in the conversation: the AI is told before its next prompt (v1 Hub::goalReported).
    log_line("nexus drivers[" + rt.snap.config.session_id + "]: goal command refused by the harness: " + why);
    rt.snap.note_owed += "[nexus: Your harness did not take the goal command: " + why + ". No goal is set.]\n\n";
}

void DriverSessionManager::end_goal_on_stop(Runtime& rt) const {
    // One the harness was given and has not answered may stand there all the same.
    auto& snap = rt.snap;
    const bool held = !snap.goal.empty() && snap.goal_next_ms == 0;
    const bool asked = snap.open_turn != 0 && rt.settings.goal_turn == snap.open_turn && rt.settings.goal_waits != 0;
    if ((held || asked || rt.settings.codex_asked) && harness_holds_goals(snap.config.harness)) snap.goal_clear_owed = true;
    snap.goal.clear();
    snap.goal_next_ms = 0;
    rt.goal_clear_tried = false;
    rt.settings.codex_command.clear();
}

void DriverSessionManager::put_back_goal(Runtime& rt, std::uint64_t failed_turn) const {
    std::string command = std::exchange(rt.settings.codex_command, {});
    // A clear that nexus owes goes by itself before the next prompt.
    if (command.empty() || (command == kGoalClear && rt.snap.goal_clear_owed)) return;
    auto& queue = rt.snap.queue;
    // One typed since waits already, for a driver that had died: the thread holds one goal, the last one set.
    if (std::any_of(queue.begin(), queue.end(), [](const auto& p) { return p.command; })) return;
    SessionSnapshot::QueuedPrompt again{std::move(command), false, false, true};
    again.command = true;
    const bool behind = failed_turn != 0 && rt.settings.codex_command_turn == failed_turn && !queue.empty();
    queue.insert(queue.begin() + (behind ? 1 : 0), std::move(again));
}

Status DriverSessionManager::write_codex_goal(Runtime& rt, const std::string& command, bool shown) {
    const std::string line = rt.adapter->encode_goal_command(command);
    if (line.empty()) return Status::refused("not a goal command");
    const auto entries = rt.snap.transcript.size();
    const bool was_tried = rt.goal_clear_tried;
    const bool was_asked = rt.settings.codex_asked;
    if (command == kGoalClear) {
        rt.goal_clear_tried = true;
    } else {
        rt.settings.codex_asked = true;
    }
    if (!shown && rt.snap.open_turn != 0) {
        show_in_turn(rt, command, rt.snap.open_turn_is_peer, true);
    } else if (!shown) {
        rt.snap.transcript.push_back(
            SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, 0, command, false});
    }
    // Written first, stored as gone from the queue after: a server that dies in between gives it again to a fresh Codex,
    // whose thread holds one goal, the last one set. The other way round it would be lost.
    if (const Status ws = rt.proc->write_line(line); !ws.is_ok()) {
        // Codex was asked nothing: a prompt that waits for the next driver, as any other whose driver had died.
        rt.snap.transcript.resize(entries);
        rt.goal_clear_tried = was_tried;
        rt.settings.codex_asked = was_asked;
        rt.prompt_unwritten = true;
        return ws;
    }
    rt.settings.codex_command = command;
    rt.settings.codex_command_turn = rt.snap.open_turn;
    rt.settings.codex_command_answered = false;
    rt.settings.codex_request = rt.adapter->last_goal_request();
    const Status ps = command == kGoalClear ? persist_session(rt.snap) : persist_session_given(rt.snap, BusGivenAs::Sending);
    if (!ps.is_ok()) rt.snap.transcript.resize(entries);
    return ps;
}

} // namespace nexus::app::drivers
