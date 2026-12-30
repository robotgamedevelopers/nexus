// The person's empty Enter while the AI works with prompts queued: the AI is given every queued prompt as one message.
// Carried from v1.0.80: src/server/supervisor.cpp Supervisor::takeQueue, queueIntoTurn and take; the model is
// models/AppTakeQueue.tla (v1's models/TakeQueue.tla on this manager's one queue), bound by tests/take_queue_walk.cpp.
//
//   - A driver that works and takes a message into its turn, with no other AI's prompt waiting: the queue is written into
//     the turn now, joined, and nothing is stopped.
//   - Otherwise the next prompt of the person's to open a turn is every queued one, joined; and the open turn is stopped,
//     once, unless a child agent runs, since a stop ends those (Glenn, 2026-11-30: "it seemed to shut down all his child
//     agents. That's bad.").
//   - While the open turn's own prompt is not yet written (Claude is still in a turn of its own), nothing is written and
//     nothing is stopped: a stop would drop that prompt. The queue goes joined, as the turn after it.
//   - A turn that is in a nexus tool call the message can end (engine/live_calls.h; none of Claude's) is not stopped: the call is ended
//     and answered with v1's sentence, by which the AI ends its turn, knowing what still runs. When it does not, the next
//     empty Enter stops the turn.
//   - With no turn open, or nothing of the person's queued, nothing changes and nothing is kept for later.
//
// It stops nothing by a way of its own: the stop is stop_open_turn. The join flag is in memory only, as in v1: a crash
// leaves the prompts queued, one a turn.
//
// What was written into a turn and not taken in is the next turn's when that one ends or fails (give_back.h, settle_ended_turn),
// and is cut with it, and said, when the driver goes (say_cut_with_turn): it may have been read, so it is never sent
// again by itself.
#include "sessions.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {

bool is_persons(const SessionSnapshot::QueuedPrompt& p) { return !p.is_peer && !p.is_wake && !p.command; }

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

std::size_t DriverSessionManager::join_persons_prompts(const Runtime& rt, std::string_view join, std::string& out,
                                                       std::string* entry) const {
    // Oldest first, as many as fit one line to this harness; the rest go the same way after them.
    std::size_t parts = 0;
    out.clear();
    for (const auto& p : rt.snap.queue) {
        // A ranked replay separates an earlier prompt from later work.
        if (p.replay_order != 0) break;
        // What was sent after a goal stays behind it, when the goal waits for what goes into the turn.
        if (p.command && rt.take.reads_pictures) break;
        if (p.unfinished) continue;     // it opens by itself, first
        if (!is_persons(p)) continue;
        if (entry == nullptr && p.shown) break;
        std::string next = out;
        if (parts != 0) next += join;
        next += p.text;
        if (parts != 0 && !queued_prompt_fits(rt, next, false)) break;
        out = std::move(next);
        ++parts;
        if (entry == nullptr || p.shown) continue;
        if (!entry->empty()) *entry += join;
        *entry += p.text;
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
    if (!rt.unsent_prompt.empty()) {
        if (end_calls_) (void)end_calls_(session_id);
        rt.take.join_next = true;
        rt.take.join = std::string(join);
        return Status::ok();
    }
    // Another AI's prompt, or one the last turn gave back, goes before the rest: then nothing is written into this turn. A
    // goal that waits behind pictures does not. `behind`: a message on its way into the turn waits for its own, one
    // prompt's at a time, and this goes in after it.
    const bool behind = rt.images_job != 0 && !rt.snap.pending_steers.empty();
    const bool reading = rt.take.reads_pictures || behind;
    const bool nothing_first =
        rt.take.returned.empty() && (behind || is_persons(rt.snap.queue.front())) &&
        std::all_of(rt.snap.queue.begin(), rt.snap.queue.end(),
                    [&](const auto& p) { return is_persons(p) || (reading && p.command); });
    const bool stopping = turn_stopping(rt);

    if (!stopping && nothing_first && untaken_steer_comes_back(rt.snap.config.harness)) {
        std::string joined, entry;
        if (behind || (join_persons_prompts(rt, join, joined, &entry) != 0 && !images_ready(rt, joined))) {
            // Its own pictures are read first, and then it is taken (images_read). Should the turn end before that, it is the
            // next turn's, joined.
            rt.take.join_next = rt.take.reads_pictures = true;
            rt.take.join = std::string(join);
            return Status::ok();
        }
        bool written = false;
        Status ws = queue_into_turn(rt, session_id, join, now_ms, written);
        rt.take.reads_pictures = false;
        if (written) {
            // What did not fit goes joined at the next turn.
            rt.take.join_next = !rt.snap.queue.empty();
            rt.take.join = std::string(join);
            return ws;
        }
        if (store_.failed()) return ws;     // fail-stop: nothing more after a failed commit
        // Not written (the line would not fit, or the driver would not take it): the queue is as it was.
    }
    rt.take.join_next = true;
    rt.take.join = std::string(join);
    if (stopping) return Status::ok();
    if (end_calls_ && end_calls_(session_id)) return Status::ok();
    if (rt.snap.child_count != 0) return Status::ok();

    // The interrupt can reach the driver before the server sees its answer.
    // Remember the person's intent before that write, without a blank slate.
    const auto previous_stopped_turn = rt.snap.take_queue_stopped_turn;
    rt.snap.take_queue_stopped_turn = rt.snap.open_turn;
    if (Status saved = persist_session(rt.snap); !saved.is_ok()) {
        rt.snap.take_queue_stopped_turn = previous_stopped_turn;
        return saved;
    }
    const ProcessWriteResult stopped = stop_open_turn(rt);
    if (!stopped.definitely_unwritten) {
        // An ambiguous write can still have interrupted the old turn.
        rt.take.stopped_turn = rt.snap.open_turn;
    } else {
        const auto stopped_turn = rt.snap.take_queue_stopped_turn;
        rt.snap.take_queue_stopped_turn = previous_stopped_turn;
        if (Status saved = persist_session(rt.snap); !saved.is_ok()) {
            rt.snap.take_queue_stopped_turn = stopped_turn;
            return saved;
        }
    }
    return stopped.status;
}

void DriverSessionManager::show_in_turn(Runtime& rt, const std::string& text, bool was_peer, bool goal_command) {
    if (!was_peer) {
        const auto before = rt.snap.transcript.size();
        seal_growing_internal(rt, true);
        if (rt.turn_redactor && rt.turn_redactor->mark_cut()) {
            rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != before, {}, false});
        }
    }
    if (text.empty()) return;       // all of it is shown already
    SessionSnapshot::TranscriptItem shown{SessionSnapshot::TranscriptItem::Kind::UserPrompt, rt.snap.open_turn,
                                          scrub_text(text), false};
    shown.goal_command = goal_command;
    rt.snap.transcript.push_back(std::move(shown));
}

Status DriverSessionManager::queue_into_turn(Runtime& rt, const std::string& session_id, std::string_view join,
                                             std::uint64_t now_ms, bool& written) {
    std::string text;
    std::string entry;
    const std::size_t parts = join_persons_prompts(rt, join, text, &entry);
    const std::uint64_t steer_id = rt.next_steer_id;
    const bool was_peer = rt.snap.open_turn_is_peer;
    if (parts == 0) return Status::refused(std::string(kSteerLineTooLarge));
    const auto entry_index = rt.snap.transcript.size();
    SteerFailure failure = SteerFailure::Other;
    const Status ss = steer_open_turn(session_id, text, /*person=*/true, nullptr, now_ms, std::nullopt,
                                      &failure, parts, scrub_text(entry));
    const bool uncertain = failure == SteerFailure::Uncertain;
    // Ownership leaves the queue with write intent. An ambiguous write cannot restore the originals.
    written = uncertain || rt.adapter->in_flight_steers().count(steer_id) != 0;
    if (!written) return ss;
    if (!was_peer) {
        const auto before = rt.snap.transcript.size();
        seal_growing_internal(rt, true);
        if (rt.turn_redactor && rt.turn_redactor->mark_cut()) {
            rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != before, {}, false});
        }
    }
    // The intent already kept this entry. Put any output sealed by the steer before it in the final transcript.
    if (!entry.empty()) {
        if (rt.snap.transcript.size() > entry_index + 1) {
            const auto at = rt.snap.transcript.begin() + static_cast<std::ptrdiff_t>(entry_index);
            auto shown = *at;
            rt.snap.transcript.erase(at);
            rt.snap.transcript.push_back(std::move(shown));
        }
        // Cuts made while the entry was staged still belong on its earlier side.
        for (auto& cut : rt.notice_cuts) {
            if (cut.notice_index > entry_index) --cut.notice_index;
        }
    }
    if (!uncertain) rt.take.steered.push_back({steer_id, std::move(text)});
    return persist_session(rt.snap);
}

std::vector<std::string> DriverSessionManager::untaken_of_turn(Runtime& rt) const {
    std::vector<std::string> out;
    const auto& delivered = rt.adapter->delivered_steers();
    for (auto& s : rt.take.steered) {
        if (std::find(delivered.begin(), delivered.end(), s.steer_id) == delivered.end()) out.push_back(std::move(s.text));
    }
    rt.take.steered.clear();
    return out;
}

void DriverSessionManager::say_cut_with_turn(Runtime& rt) {
    if (rt.snap.open_turn == 0) return;
    const std::size_t lost = untaken_of_turn(rt).size();
    if (lost == 0) return;
    // v1's words (src/server/supervisor.cpp cutWritten).
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
        SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn,
        std::to_string(lost) + (lost == 1 ? " message" : " messages") + " written into the turn may not have reached " +
            rt.snap.config.ai_name + "; send again what you still want it to have."});
}

void DriverSessionManager::settle_take(Runtime& rt) {
    if (std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(), is_persons)) return;
    rt.take.join_next = rt.take.reads_pictures = false;
    rt.take.returned.clear();
}

void DriverSessionManager::settle_ended_turn(Runtime& rt) {
    rt.settings.turn_changed.reset();
    // What the harness did not take in is first in the queue again (give_back_steers put it there), its entry shown already. What it
    // did is done with: a later turn's failure is not this one's.
    const auto& refused = rt.adapter->refused_steers();
    for (auto& s : rt.take.steered) {
        const bool back = refused.count(s.steer_id) != 0 &&
                          std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(),
                                      [&](const auto& p) { return is_persons(p) && p.text == s.text; });
        if (back) rt.take.returned.push_back(std::move(s.text));
    }
    rt.take.steered.clear();
}

void DriverSessionManager::before_queued_open(Runtime& rt) {
    auto& take = rt.take;
    auto& queue = rt.snap.queue;
    take.entry_shown = false;
    if (queue.empty() || !is_persons(queue.front())) return;
    if (!take.returned.empty() && take.returned.front() == queue.front().text) {
        take.entry_shown = true;    // opens alone, before the joined ones
        return;
    }
    if (!take.join_next || queue.front().shown) return;     // one shown already opens alone, with no second entry
    std::string text;
    std::size_t left = join_persons_prompts(rt, take.join, text);
    std::deque<SessionSnapshot::QueuedPrompt> rest;
    rest.push_back(SessionSnapshot::QueuedPrompt{std::move(text), false, false});
    for (auto& p : queue) {
        if (left != 0 && is_persons(p)) {
            rest.front().resumes_stopped_session = rest.front().resumes_stopped_session || p.resumes_stopped_session;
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
    if (opened) settle_take(rt);
}

} // namespace nexus::app::drivers
