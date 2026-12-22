// /restart: the person's /stop path itself (blank_slate, the call /stop makes), then a fresh driver.
// Glenn: never refused, never waits for an open turn, asks no confirmation. Mid-turn it stops the work and ends
// the driver with its children. Mail from other AIs stays held until the person's next prompt; ending the stop
// does not give that mail to the fresh driver. The fresh driver is ready only once it has been seen alive.
// A driver that has already exited is a named failure and the AI stays stopped. There is no admin restart verb yet.
//
// For every live session of the AI (never another AI's, never a closed tab):
//   1. blank_slate, so whatever /stop clears a restart clears too and the two cannot drift. A failed blank_slate
//      is the answer's failure: that session is not killed and not started;
//   2. the old driver is TERMed and parked on the reap list (the loop does not waitpid). One last non-blocking
//      read discards output still in the pipe. An open turn is cut in the session with the restart named;
//   3. a fresh driver starts on the same vendor session (the context is the one thing kept). A sign-in hold is
//      lifted. The stop ends for every session only after this loop, and only when every fresh driver was seen
//      alive: both stop flags clear and await_person is set, so held mail waits for the person. A partial start,
//      or a fresh driver that dies before that, leaves every session stopped.
//      The AI is told at its next prompt what of its old driver's background work ended, and nothing else.
// Nothing in it refuses or asks. The answer says what it did; a failed start is said there, and the stop stays.
#include "sessions.h"

#include <ctime>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

namespace {

std::string utc_of(std::uint64_t now_ms) {
    const std::time_t secs = static_cast<std::time_t>(now_ms / 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    char buf[64];
    const std::size_t n = std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return std::string(buf, n);
}

int exit_code_of(const ProcessExit& ex) {
    if (ex.status) return *ex.status;
    if (ex.signal) return *ex.signal;
    return 127;
}

} // namespace

bool DriverSessionManager::session_is_live(const std::string& session_id) const {
    if (!live_session_) return true;
    return live_session_(session_id);
}

DriverSessionManager::RestartView DriverSessionManager::restart_view(const std::string& session_id) const {
    RestartView view;
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return view;
    const Runtime& rt = it->second;
    view.has_process = rt.proc != nullptr;
    view.restart_pending = rt.restart_pending;
    view.seen_restart_alive = rt.seen_restart_alive;
    view.boot_step = rt.codex_boot == Runtime::CodexBoot::Ready ? 0
                     : rt.codex_boot == Runtime::CodexBoot::Initialize ? 1 : 2;
    view.stop_discards_steers = rt.snap.open_turn != 0 && rt.discard_steers_for_turn == rt.snap.open_turn;
    view.closing = rt.closing_since_ms.has_value();
    view.boot_reaping = rt.codex_boot_reaping;
    return view;
}

void DriverSessionManager::park_stopped_driver(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.proc) return;
    std::vector<std::string> discard;
    bool eof = false;
    (void)rt.proc->read_lines(0, discard, eof);
    (void)rt.proc->terminate(false);
    reaping_.push_back(ReapingDriver{std::move(rt.proc), now_ms, false});
}

void DriverSessionManager::poll_reaps(std::uint64_t now_ms) {
    std::vector<ReapingDriver> keep;
    keep.reserve(reaping_.size());
    for (auto& row : reaping_) {
        if (!row.proc) continue;
        ProcessExit ex = row.proc->poll_exit();
        if (!ex.exited && !row.killed && now_ms >= row.term_ms && now_ms - row.term_ms >= kTermGraceMs) {
            (void)row.proc->terminate(true);
            row.killed = true;
            ex = row.proc->poll_exit();
        }
        if (!ex.exited) keep.push_back(std::move(row));
    }
    reaping_ = std::move(keep);
}

// AppRestart.tla ReadyTab (Release): the stop ends and the tab waits for the person.
void DriverSessionManager::release_held_for_person(Runtime& rt) {
    rt.snap.stopped_by_person = false;
    rt.snap.await_person = true;
    rt.restart_pending = false;
    rt.seen_restart_alive = true;
}

// AppRestart.tla FailGroup.
void DriverSessionManager::fail_pending_restart_group(const std::string& ai_name, const std::string& why) {
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != ai_name) continue;
        if (!session_is_live(sid)) continue;
        rt.restart_pending = false;
        rt.seen_restart_alive = false;
        rt.snap.stopped_by_person = true;
        rt.snap.await_person = false;
        rt.snap.last_turn_errored = true;
        rt.snap.last_error_code = "start_failed";
        rt.snap.last_error_message = why;
        (void)persist_session(rt.snap);
    }
}

// AppRestart.tla Seen (the fresh driver seen alive) and, for a fresh driver that exited, DoExit's pending branch.
void DriverSessionManager::observe_pending_restart(Runtime& rt, std::uint64_t now_ms, bool saw_output) {
    if (!rt.restart_pending) return;
    const bool exited = !rt.proc || rt.proc->poll_exit().exited;
    const bool died_during_boot = exited && rt.codex_boot != Runtime::CodexBoot::Ready;
    const bool died_before_output = exited && !saw_output && !rt.seen_restart_alive;
    if (died_during_boot || died_before_output) {
        const std::string ai = rt.snap.config.ai_name;
        if (rt.proc) park_stopped_driver(rt, now_ms);
        reset_dead_driver(rt);
        rt.snap.stopped_by_person = true;
        rt.snap.await_person = false;
        fail_pending_restart_group(ai, "the fresh driver exited before it was ready");
        return;
    }
    /* Codex stays unready until its boot is Ready. Any other harness is alive on first
       output, and Mock is Ready with none. */
    const bool codex_booting =
        rt.snap.config.harness == Harness::Codex && rt.codex_boot != Runtime::CodexBoot::Ready;
    if (!exited && !codex_booting && (saw_output || rt.codex_boot == Runtime::CodexBoot::Ready))
        rt.seen_restart_alive = true;
    if (!rt.seen_restart_alive) return;
    std::vector<std::string> ids;
    for (const auto& [sid, other] : sessions_) {
        if (other.snap.config.ai_name != rt.snap.config.ai_name) continue;
        if (!session_is_live(sid)) continue;
        if (!other.restart_pending) continue;
        ids.push_back(sid);
    }
    for (const auto& sid : ids) {
        if (!sessions_.find(sid)->second.seen_restart_alive) return;
    }
    if (ids.empty()) return;
    for (const auto& sid : ids) {
        Runtime& one = sessions_.find(sid)->second;
        const bool was_stopped = one.snap.stopped_by_person;
        const bool was_await = one.snap.await_person;
        const bool was_pending = one.restart_pending;
        release_held_for_person(one);
        if (Status ps = persist_session(one.snap); !ps.is_ok()) {
            one.snap.stopped_by_person = was_stopped;
            one.snap.await_person = was_await;
            one.restart_pending = was_pending;
            one.snap.last_error_code = "start_failed";
            one.snap.last_error_message = ps.message();
            return;
        }
    }
}

// AppRestart.tla DoRestart, "starting": whether the fresh driver counts as ready the moment it is started.
DriverSessionManager::FreshSeen DriverSessionManager::classify_fresh(Runtime& rt, std::string* why) {
    if (!rt.proc) {
        if (why) *why = "the fresh driver did not start";
        return FreshSeen::Dead;
    }
    std::vector<std::string> lines;
    bool eof = false;
    (void)rt.proc->read_lines(0, lines, eof);
    if (rt.snap.config.harness == Harness::Codex) {
        for (const auto& ln : lines) {
            Status bs = advance_codex_boot(rt, ln, last_now_ms_);
            if (!bs.is_ok()) {
                rt.snap.stopped_by_person = true;
                rt.snap.await_person = false;
                if (why) *why = bs.message();
                return FreshSeen::Dead;
            }
            if (!rt.proc) break;
        }
    }
    if (!rt.proc) {
        if (why && why->empty()) *why = "the fresh driver did not start";
        return FreshSeen::Dead;
    }
    const ProcessExit ex = rt.proc->poll_exit();
    if (ex.exited) {
        if (why) {
            *why = "the fresh driver exited before it was ready (status " + std::to_string(exit_code_of(ex)) + ")";
        }
        park_stopped_driver(rt, last_now_ms_);
        reset_dead_driver(rt);
        rt.snap.stopped_by_person = true;
        rt.snap.await_person = false;
        return FreshSeen::Dead;
    }
    // Ready only once the process is alive and has produced output, or (Mock, and Codex after boot) the boot
    // state is Ready. A process that has already exited is not ready, even if the boot enum was preset Ready.
    /* Codex stays starting until its boot reaches Ready. Any other harness is ready on first output,
       or immediately when its boot state is already Ready (Mock). */
    if (rt.snap.config.harness == Harness::Codex && rt.codex_boot != Runtime::CodexBoot::Ready)
        return FreshSeen::Starting;
    if (!lines.empty() || rt.codex_boot == Runtime::CodexBoot::Ready) return FreshSeen::Ready;
    return FreshSeen::Starting;
}

// AppRestart.tla DoRestart (app/bus/models): the model's action for /restart, bound to this code by the trace walk
// app/tests/restart_walk.cpp through AppRestartTrace.tla. The engine's part is dispatch_window_prompts.
Status DriverSessionManager::restart_driver(const std::string& session_id, std::uint64_t now_ms,
                                            std::string* answer_out) {
    if (answer_out) answer_out->clear();
    const auto me = sessions_.find(session_id);
    if (me == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms != 0) last_now_ms_ = now_ms;
    const std::uint64_t now = last_now_ms_;
    poll_reaps(now);
    const std::string name = me->second.snap.config.ai_name;

    std::vector<std::string> sids;
    bool alive = false;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != name) continue;
        if (!session_is_live(sid)) continue;
        sids.push_back(sid);
        alive = alive || (rt.snap.driver_alive && rt.proc != nullptr);
    }
    if (sids.empty()) {
        if (answer_out) *answer_out = scrub_text("Restarting " + name + "'s driver: no live session to restart.");
        return Status::ok();
    }

    struct Started {
        FreshSeen seen = FreshSeen::Dead;
        std::string why;
    };
    std::vector<Started> started;
    started.reserve(sids.size());
    bool saw_open_turn = false;
    std::vector<std::string> failed;
    for (const std::string& sid : sids) {
        Runtime& rt = sessions_.find(sid)->second;
        Started one;
        if (Status bs = blank_slate(sid); !bs.is_ok()) {
            one.why = bs.message();
            one.seen = FreshSeen::Dead;
            failed.push_back((sids.size() > 1 ? "in session " + sid + ", " : std::string()) + one.why);
            started.push_back(std::move(one));
            continue;
        }
        const bool open_live = rt.snap.open_turn != 0 && rt.proc != nullptr && rt.snap.driver_alive;
        std::string cut;
        if (open_live) {
            saw_open_turn = true;
            const bool already_exited = rt.proc->poll_exit().exited;
            cut = already_exited
                      ? "This turn was ended by the restart: its driver exited before the turn's end."
                      : "This turn was ended by the restart: its driver was ended with its child agents before the turn's end.";
        }
        if (rt.snap.sign_in_held) {
            rt.snap.sign_in_held = false;
            rt.snap.driver_down = false;
        }
        restart_end_and_start(rt, sid, now, cut, &one.why, &one.seen);
        if (!one.why.empty()) {
            failed.push_back((sids.size() > 1 ? "in session " + sid + ", " : std::string()) + one.why);
        }
        started.push_back(std::move(one));
    }

    bool any_dead = !failed.empty();
    bool any_starting = false;
    for (const auto& one : started) {
        if (one.seen == FreshSeen::Dead && !one.why.empty()) any_dead = true;
        if (one.seen == FreshSeen::Starting) any_starting = true;
    }

    std::string end_err;
    if (any_dead) {
        for (const std::string& sid : sids) {
            Runtime& rt = sessions_.find(sid)->second;
            rt.restart_pending = false;
            rt.seen_restart_alive = false;
            rt.snap.stopped_by_person = true;
            rt.snap.await_person = false;
            (void)persist_session(rt.snap);
        }
    } else if (any_starting) {
        std::size_t n = 0;
        for (const std::string& sid : sids) {
            Runtime& rt = sessions_.find(sid)->second;
            rt.restart_pending = true;
            rt.seen_restart_alive = n < started.size() && started[n].seen == FreshSeen::Ready;
            rt.snap.stopped_by_person = true;
            rt.snap.await_person = false;
            (void)persist_session(rt.snap);
            ++n;
        }
    } else {
        for (const std::string& sid : sids) {
            Runtime& rt = sessions_.find(sid)->second;
            const bool was_stopped = rt.snap.stopped_by_person;
            release_held_for_person(rt);
            if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
                rt.snap.stopped_by_person = was_stopped;
                rt.snap.await_person = false;
                rt.restart_pending = false;
                if (end_err.empty()) end_err = ps.message();
            }
        }
    }
    poll_reaps(now);

    std::string line = "Restarting " + name + (sids.size() > 1 ? "'s " + std::to_string(sids.size()) + " drivers"
                                                                  : std::string("'s driver"));
    if (!failed.empty()) {
        line += saw_open_turn ? ": what ran was stopped, but the start failed: " : ": the start failed: ";
        for (std::size_t i = 0; i < failed.size(); ++i) line += (i ? "; " : "") + failed[i];
        line += ".";
    } else if (saw_open_turn) {
        line += ": the work that ran is stopped and its driver ends with its child agents, then it starts again";
        line += " on the drivers file and its launcher's files as they are now, resuming this conversation.";
    } else {
        line += alive ? ": it ends now and starts again" : ": it starts now";
        line += " on the drivers file and its launcher's files as they are now, resuming this conversation.";
    }
    if (failed.empty() && any_starting) {
        line += " The fresh driver has not been seen alive yet, so it is not ready for your next prompt.";
    } else if (failed.empty() && !end_err.empty()) {
        line += " The fresh driver is up, but the stop could not be ended: " + end_err + ".";
    } else if (failed.empty()) {
        line += " As /stop does, everything else goes: what was queued, the wakes and timers it set, its declarations.";
        line += " It is ready for your next prompt.";
    }
    if (answer_out) *answer_out = scrub_text(line);
    return Status::ok();
}

void DriverSessionManager::restart_end_and_start(Runtime& rt, const std::string& session_id, std::uint64_t now_ms,
                                                 const std::string& cut_line, std::string* why_out,
                                                 FreshSeen* seen_out) {
    if (why_out) why_out->clear();
    if (!cut_line.empty()) {
        seal_growing_internal(rt, true);
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(cut_line)});
    }
    std::vector<std::string> ended;
    if (rt.proc != nullptr && rt.snap.child_count != 0) {
        const std::string fate = "nexus ended its driver at " + utc_of(now_ms) + "; outcome unknown";
        for (const auto& label : rt.snap.child_labels)
            ended.push_back("sub-agent or task \"" + label + "\" of your harness: " + fate);
        if (rt.snap.child_count > rt.snap.child_labels.size()) {
            const std::size_t unnamed = rt.snap.child_count - rt.snap.child_labels.size();
            ended.push_back(std::to_string(unnamed) +
                            (unnamed == 1 ? " unnamed sub-agent or task" : " unnamed sub-agents or tasks") +
                            " of your harness: " + fate);
        }
    }
    if (rt.proc) park_stopped_driver(rt, now_ms);
    rt.started_key.clear();
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    rt.restart_pending = false;
    rt.seen_restart_alive = false;
    reset_dead_driver(rt);
    rt.snap.stopped_by_person = true;
    rt.snap.await_person = false;
    rt.snap.durable_live = false;
    rt.snap.driver_down = false;
    rt.snap.return_carried = false;
    if (!ended.empty()) {
        std::string text = "nexus: notice ended-work-" + std::to_string(rt.snap.next_turn) +
                           ", what became of your previous driver's background work. nexus started none of it again "
                           "for you, and reading this starts nothing; start again only what you still need, after "
                           "checking that it is not still running:";
        for (const auto& l : ended) text += "\n- " + l;
        rt.snap.last_return_notice = scrub_text(text);
        rt.snap.return_owed = 1;
        rt.snap.return_sent_count = 0;
    }
    if (rt.snap.sign_in_held) {
        rt.snap.driver_down = true;
        (void)persist_session(rt.snap);
        if (seen_out) *seen_out = FreshSeen::Starting;
        return;
    }
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
        if (why_out) *why_out = ps.message();
        if (seen_out) *seen_out = FreshSeen::Dead;
        return;
    }
    if (Status ss = start_driver(session_id); !ss.is_ok()) {
        if (why_out) *why_out = ss.message();
        if (seen_out) *seen_out = FreshSeen::Dead;
        return;
    }
    std::string why;
    const FreshSeen seen = classify_fresh(rt, &why);
    if (seen == FreshSeen::Dead && why_out) *why_out = why;
    if (seen_out) *seen_out = seen;
}

} // namespace nexus::app::drivers
