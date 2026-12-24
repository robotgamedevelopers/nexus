// The person's empty Enter while the AI works with prompts queued: the AI is given every queued prompt as one message.
// Carried from v1.0.80: src/server/supervisor.cpp Supervisor::takeQueue, queueIntoTurn and take; the model is
// models/AppTakeQueue.tla (v1's models/TakeQueue.tla on this manager's one queue), bound by tests/take_queue_walk.cpp.
//
//   - A driver that works and takes a message into its turn, with no other AI's prompt waiting: the queue is written into
//     the turn now, joined, and nothing is stopped.
//   - Otherwise the next prompt of the person's to open a turn is every queued one, joined; and the open turn is stopped,
//     once, unless a child agent runs, since a stop ends those (Glenn, 2026-11-30: "it seemed to shut down all his child
//     agents. That's bad.").
//   - With no turn open, or nothing of the person's queued, nothing changes and nothing is kept for later.
//
// It stops nothing by a way of its own: the stop is stop_open_turn. The join flag is in memory only, as in v1: a crash
// leaves the prompts queued, one a turn.
#include "sessions.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {

bool is_persons(const SessionSnapshot::QueuedPrompt& p) { return !p.is_peer && !p.is_wake; }

// Whether a steer the harness did not take in comes back at the turn's end (HarnessAdapter::take_untaken_steers). Only
// Claude's does today; to another harness the queue goes as the next turn, so that no prompt of the person's can be
// lost in a turn that ended first. Roadmap row 2.10 gives the others' back; this widens with it.
bool untaken_steer_comes_back(Harness h) {
    switch (h) {
        case Harness::Claude: return true;
        case Harness::Codex:
        case Harness::Grok:
        case Harness::Antigravity:
        case Harness::Muse:
        case Harness::Mock:
            return false;
    }
    return false;
}

} // namespace

bool DriverSessionManager::turn_stopping(const Runtime& rt) const {
    return rt.snap.open_turn != 0 &&
           (rt.take.stopped_turn == rt.snap.open_turn || rt.discard_steers_for_turn == rt.snap.open_turn);
}

bool DriverSessionManager::joins_next_take(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && it->second.take.join_next;
}

std::size_t DriverSessionManager::join_persons_prompts(const Runtime& rt, std::string_view join, std::string& out) const {
    // Oldest first, as many as fit one line to this harness; the rest go the same way after them.
    std::size_t parts = 0;
    out.clear();
    for (const auto& p : rt.snap.queue) {
        if (!is_persons(p)) continue;
        std::string next = out;
        if (parts != 0) next += join;
        next += p.text;
        if (parts != 0 && !queued_prompt_fits(rt, next, false)) break;
        out = std::move(next);
        ++parts;
    }
    return parts;
}

Status DriverSessionManager::take_queue(const std::string& session_id, std::string_view join, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.open_turn == 0 || !rt.proc || rt.closing_since_ms) return Status::ok();
    const bool any = std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(), is_persons);
    if (!any) return Status::ok();
    // Another AI's prompt, or one the last turn gave back, goes before the rest: then nothing is written into this turn.
    const bool nothing_first =
        rt.take.returned.empty() && std::all_of(rt.snap.queue.begin(), rt.snap.queue.end(), is_persons);
    const bool stopping = turn_stopping(rt);

    if (!stopping && nothing_first && untaken_steer_comes_back(rt.snap.config.harness)) {
        bool written = false;
        Status ws = queue_into_turn(rt, session_id, join, now_ms, written);
        if (written) {
            // What did not fit goes joined at the next turn.
            rt.take.join_next = !rt.snap.queue.empty();
            rt.take.join = std::string(join);
            return ws;
        }
        // Not written (the line would not fit, or the driver would not take it): the queue is as it was.
    }
    rt.take.join_next = true;
    rt.take.join = std::string(join);
    if (stopping || rt.snap.child_count != 0) return Status::ok();
    Status ss = stop_open_turn(session_id);
    if (ss.is_ok()) rt.take.stopped_turn = rt.snap.open_turn;
    return ss;
}

Status DriverSessionManager::queue_into_turn(Runtime& rt, const std::string& session_id, std::string_view join,
                                             std::uint64_t now_ms, bool& written) {
    written = false;
    std::string text;
    const std::size_t parts = join_persons_prompts(rt, join, text);
    auto previous = rt.snap.queue;
    // Out of the queue first, so that steer_open_turn's one write of the record holds it nowhere twice.
    rt.snap.queue.erase(rt.snap.queue.begin(), rt.snap.queue.begin() + static_cast<std::ptrdiff_t>(parts));
    const std::uint64_t steer_id = rt.next_steer_id;
    const std::uint64_t turn = rt.snap.open_turn;
    const bool was_peer = rt.snap.open_turn_is_peer;
    Status ss = steer_open_turn(session_id, text, /*person=*/true, nullptr, now_ms);
    // A failure after the line went out (the record would not store) has still given the prompts to the harness.
    written = rt.adapter->in_flight_steers().count(steer_id) != 0;
    if (!written) {
        rt.snap.queue = std::move(previous);
        const Status ps = persist_session(rt.snap);
        return ps.is_ok() ? ss : ps;
    }
    // The person's entry goes after every word of the reply so far. A turn another AI's message opened was cut there
    // already, as the steer went out (push_pending_steers).
    if (!was_peer) {
        const auto before = rt.snap.transcript.size();
        seal_growing_internal(rt, true);
        if (rt.turn_redactor && rt.turn_redactor->mark_cut()) {
            rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != before, {}, false});
        }
    }
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, turn,
                                                                 scrub_text(text), false});
    rt.take.steered.push_back({steer_id, std::move(text)});
    const Status ps = persist_session(rt.snap);
    return ss.is_ok() ? ps : ss;
}

void DriverSessionManager::before_queued_open(Runtime& rt) {
    auto& take = rt.take;
    auto& queue = rt.snap.queue;
    // The turn that was written into has ended. What the harness did not take in is first in the queue again, and its
    // entry is in the transcript already.
    for (auto& s : take.steered) {
        const bool back = rt.adapter->refused_steers().count(s.steer_id) != 0 &&
                          std::any_of(queue.begin(), queue.end(),
                                      [&](const auto& p) { return is_persons(p) && p.text == s.text; });
        if (back) take.returned.push_back(std::move(s.text));
    }
    take.steered.clear();
    take.entry_shown = false;
    if (queue.empty() || !is_persons(queue.front())) return;
    if (!take.returned.empty() && take.returned.front() == queue.front().text) {
        take.entry_shown = true;    // opens alone, before the joined ones
        return;
    }
    if (!take.join_next) return;
    std::string text;
    std::size_t left = join_persons_prompts(rt, take.join, text);
    std::deque<SessionSnapshot::QueuedPrompt> rest;
    rest.push_back(SessionSnapshot::QueuedPrompt{std::move(text), false, false});
    for (auto& p : queue) {
        if (left != 0 && is_persons(p)) {
            --left;
        } else {
            rest.push_back(std::move(p));
        }
    }
    queue = std::move(rest);
}

void DriverSessionManager::after_queued_open(Runtime& rt, bool opened) {
    if (rt.take.entry_shown && opened && !rt.take.returned.empty()) rt.take.returned.pop_front();
    rt.take.entry_shown = false;
    if (opened && rt.take.join_next) {
        rt.take.join_next = std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(), is_persons);
    }
}

} // namespace nexus::app::drivers
