// /restart: the person's /stop path itself (blank_slate, the call /stop makes), then a fresh driver.
// Glenn: never refused, never waits for an open turn, asks no confirmation. Mid-turn it stops the work and ends
// the driver with its children. It ends in one of two ways (app/bus/models/AppRestart.tla, RestartRule): a fresh
// driver that is ready, or a named failure with the AI stopped.
//
// For every live session of the AI (never another AI's, never a closed tab):
//   1. blank_slate, so whatever /stop clears a restart clears too and the two cannot drift;
//   2. the old driver is ended whatever blank_slate answered: TERMed and parked on the reap list (the loop does not
//      waitpid), KILLed kTermGraceMs later. An open turn is cut in the session with the restart named;
//   3. once the old driver has gone (now, or at the poll that sees it) a fresh one starts on the same vendor session
//      (the context is the one thing kept): two never run on one conversation. A sign-in hold is lifted. The AI is
//      told at its next prompt what of its old driver's background work ended, and nothing else.
// The restart is then pending: every session still stopped, until each fresh driver has been seen alive (one
// that boots with its session open, any other by its first line of output: observe_pending_restart). Then both stop flags end
// and await_person is set: mail from other AIs stays held until the person's next prompt. A start that fails, a
// fresh driver that exits first, or one that says nothing for kCodexBootStepTimeoutMs fails the restart, and every
// session stays stopped. The person's prompt, /stop or another /restart meanwhile takes the pending restart's place.
// The answer says that the driver is starting; the session says when it is ready, or why it failed.
// There is no admin restart verb yet.
#include "sessions.h"

#include "json.h"

#include <algorithm>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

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

bool DriverSessionManager::session_is_live(const std::string& session_id) const {
    if (const auto it = sessions_.find(session_id); it != sessions_.end() && it->second.snap.closed) return false;
    if (!live_session_) return true;
    return live_session_(session_id);
}

void DriverSessionManager::park_stopped_driver(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.proc) return;
    std::vector<std::string> discard;
    bool eof = false;
    (void)rt.proc->read_lines(0, discard, eof);
    (void)rt.proc->terminate(false);
    reaping_.push_back(ReapingDriver{rt.snap.config.session_id, std::move(rt.proc), now_ms});
}

bool DriverSessionManager::old_driver_ending(const std::string& session_id) const {
    for (const auto& row : reaping_) {
        if (row.session_id == session_id) return true;
    }
    return false;
}

void DriverSessionManager::kill_old_drivers(const std::string& session_id) {
    for (auto& row : reaping_) {
        if (row.session_id == session_id) (void)row.proc->terminate(true);
    }
}

void DriverSessionManager::poll_reaps(std::uint64_t now_ms) {
    std::vector<ReapingDriver> keep;
    keep.reserve(reaping_.size());
    for (auto& row : reaping_) {
        const bool exited = row.proc->poll_exit().exited;
        row.term_ms = std::min(row.term_ms, now_ms);  // a clock that stepped back keeps no driver alive longer
        // The root has gone, or its time is up: the group is KILLed, so a child that ignored the TERM ends too.
        if (exited || now_ms - row.term_ms >= kTermGraceMs) (void)row.proc->terminate(true);
        if (!exited && !row.proc->poll_exit().exited) keep.push_back(std::move(row));
    }
    reaping_ = std::move(keep);
}

void DriverSessionManager::end_driver_by_person(Runtime& rt, std::uint64_t now_ms, const std::string& cut_line) {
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
    park_stopped_driver(rt, now_ms);
    rt.started_key.clear();
    reset_dead_driver(rt);
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
    if (ended.empty()) return;
    std::string text = "nexus: notice ended-work-" + std::to_string(rt.snap.next_turn) +
                       ", what became of your previous driver's background work. nexus started none of it again "
                       "for you, and reading this starts nothing; start again only what you still need, after "
                       "checking that it is not still running:";
    for (const auto& l : ended) text += "\n- " + l;
    rt.snap.last_return_notice = scrub_text(text);
    rt.snap.return_owed = 1;
    rt.snap.return_sent_count = 0;
}

Status DriverSessionManager::start_fresh_driver(Runtime& rt, const std::string& session_id, std::uint64_t now_ms) {
    Status ss = start_driver(session_id);
    // One that started and would not take its first line is not left running.
    if (!ss.is_ok() && rt.proc && !rt.codex_boot_reaping) end_driver_by_person(rt, now_ms, "");
    return ss;
}

Status DriverSessionManager::start_owed_work(Runtime& rt, const std::string& session_id, std::uint64_t now_ms) {
    if (!rt.work_owed || waits_to_start(rt)) return Status::ok();  // a start that waits goes on by itself (start_gate.cpp)
    // The first poll only says that the old driver is gone: the bus settles what it had given to it (on_driver_exit)
    // before a fresh one runs in its place.
    if (!std::exchange(rt.polled_since_open, true)) return Status::ok();
    // A stopped AI stays stopped: the person's prompt goes first there and what is left follows it. After the last failed
    // start the next prompt tries again.
    if (rt.snap.queue.empty() || rt.snap.open_turn != 0 || rt.snap.starts_held ||
        (rt.snap.stopped_by_person && !faults_.owed_starts_stopped) || !session_is_live(session_id)) {
        rt.work_owed = false;
        return Status::ok();
    }
    // The stop is the AI's (v1 Supervisor::stoppedNow): a server that ended while it was being given to each tab left
    // one that does not know of it.
    if (ai_stopped_ && ai_stopped_(rt.snap.config.ai_name)) return Status::ok();
    // Still owed, and started once this ends: a sign-in, the person's prompt after a /restart, or a credits hold. That
    // one keeps the person's queued prompts too, as v1's held start does (supervisor.cpp:201-215, 2173): only a prompt
    // they give now is the check.
    const bool persons = std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(),
                                     [](const SessionSnapshot::QueuedPrompt& q) { return !q.is_peer && !q.is_wake; });
    // An account signed out by another session's refusal holds what is not the person's, as at any drain (sign_in.cpp).
    if (rt.snap.sign_in_held || (!persons && (rt.snap.await_person || held_for_sign_in(rt))) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    // Down because the server went, not because this driver failed: a start that fails is counted, and tried again by the
    // next poll until kMaxFailedStarts.
    const bool was_down = std::exchange(rt.snap.driver_down, false);
    if (faults_.owed_starts_stopped) rt.snap.stopped_by_person = false;
    const Status ds = drain_queue_internal(rt, now_ms);
    if (store_.failed()) rt.snap.driver_down = was_down;  // memory stays as stored
    if (ds.is_ok() || rt.proc || store_.failed()) return ds;
    if (ds.code() == Status::Code::Refused) {
        // Something the start needs is missing: that is no failure to try three times. It is said, and waits for the next
        // prompt, or until the login lands (start_gate.cpp).
        rt.work_owed = false;
        rt.snap.driver_down = true;
        return Status::ok();
    }
    // No driver: the session is down, not at work, and the last failed start says that no more is tried.
    if (faults_.starts_never_held) rt.snap.starts_held = false;
    rt.snap.driver_down = true;
    if (rt.snap.starts_held) say_starts_held(rt, ds);
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    return ds;
}

void DriverSessionManager::say_starts_held(Runtime& rt, const Status& last) {
    std::string why = scrub_text(last.message());
    while (!why.empty() && why.back() == '.') why.pop_back();
    rt.snap.last_turn_errored = true;
    rt.snap.last_error_code = "start_failed";
    rt.snap.last_error_message = why;
    // v1's words (supervisor.cpp:1915-1924).
    std::string text = "nexus stopped starting " + rt.snap.config.ai_name + "'s driver after " +
                       std::to_string(rt.snap.failed_starts) + " failed starts in a row. The last: " + why +
                       ". Your next prompt to " + rt.snap.config.ai_name + " tries again.";
    if (!rt.snap.transcript.empty() && rt.snap.transcript.back().text == text) return;  // said already, for this start
    rt.snap.transcript.push_back(
        SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::Notice, 0, std::move(text)});
}

bool DriverSessionManager::start_after_old_driver(Runtime& rt, const std::string& session_id, std::uint64_t now_ms) {
    if (rt.start_owed && rt.proc) rt.start_owed = false;  // started
    if ((rt.start_owed || rt.restart) && !session_is_live(session_id)) {
        rt.start_owed = false;  // a tab closed meanwhile: it is owed nothing and has no part in the AI's restart
        rt.restart.reset();
    }
    if (!rt.start_owed) return false;
    if (!rt.start_owed_since_ms) rt.start_owed_since_ms = now_ms;
    std::string why;
    if (old_driver_ending(session_id)) {
        // KILLed at the end of its grace; one the kernel will not let go fails the start, never a second one beside it.
        if (now_ms < *rt.start_owed_since_ms + kCodexBootStepTimeoutMs) return true;
        why = "the old driver did not end";
    } else if (Status ss = start_fresh_driver(rt, session_id, now_ms); !ss.is_ok()) {
        why = ss.message();
    }
    rt.start_owed = false;
    if (why.empty()) return true;
    if (rt.restart) {
        fail_pending_restart(rt.snap.config.ai_name, why);
    } else {
        rt.snap.last_turn_errored = true;
        rt.snap.last_error_code = "start_failed";
        rt.snap.last_error_message = scrub_text(why);
        (void)persist_session(rt.snap);
    }
    return true;
}

bool DriverSessionManager::line_says_up(Harness harness, std::string_view line) {
    if (harness != Harness::Claude) return true;
    // Claude's warnings are no protocol, and it may answer nexus's initialize with an error and exit.
    JsonValue doc;
    if (!parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok()) return false;
    const auto type = doc.get_str("type");
    if (!type) return false;
    if (*type != "control_response") return true;
    const JsonValue* response = doc.get("response");
    return response && response->get_str("subtype") == std::string("success");
}

void DriverSessionManager::clear_pending_restart(const std::string& ai_name) {
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name == ai_name) rt.restart.reset();
    }
}

void DriverSessionManager::fail_pending_restart(const std::string& ai_name, const std::string& why) {
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != ai_name) continue;
        if (!session_is_live(sid)) {
            rt.restart.reset();  // a tab closed meanwhile has no part in it
            continue;
        }
        end_start_wait(rt);  // a tab still waiting to start is stopped with the rest,
        rt.start_owed = false;  // and one whose old driver has not gone yet
        if (rt.restart && !rt.restart->ready_line.empty()) {
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Notice, 0,
                scrub_text(rt.restart->failed_head + why + ".")});
        }
        rt.restart.reset();
        rt.snap.stopped_by_person = true;
        rt.snap.await_person = false;
        rt.snap.last_turn_errored = true;
        rt.snap.last_error_code = "start_failed";
        rt.snap.last_error_message = scrub_text(why);
        (void)persist_session(rt.snap);
    }
}

bool DriverSessionManager::observe_pending_restart(Runtime& rt, const std::string& session_id, std::uint64_t now_ms,
                                                   bool saw_output, const ProcessExit& ex) {
    if (rt.restart && !session_is_live(session_id)) rt.restart.reset();  // closed meanwhile: no part in it
    if (!rt.restart) return false;
    const std::string ai = rt.snap.config.ai_name;
    if (!rt.restart->since_ms) rt.restart->since_ms = now_ms;
    const bool closing_too_long = rt.closing_since_ms && now_ms >= *rt.closing_since_ms + kEofReapGraceMs;
    if (ex.exited || closing_too_long) {
        // It was not ready before it went, seen or not: the restart has failed.
        if (ex.exited) rt.snap.last_exit_status = ex.status;
        drain_stderr(rt, session_id, true);
        std::string why = "the fresh driver exited before it was ready";
        if (ex.signal) why += " (signal " + std::to_string(*ex.signal) + ")";
        else if (ex.status) why += " (status " + std::to_string(*ex.status) + ")";
        why += stderr_ends(rt);
        park_stopped_driver(rt, now_ms);
        reset_dead_driver(rt);
        fail_pending_restart(ai, why);
        return true;
    }
    if (rt.closing_since_ms) return true;
    // One whose session opens before its first prompt is ready when its boot is; any other at its first line.
    const bool boots = boots_before_prompt(rt.snap.config.harness);
    if (rt.codex_boot == Runtime::CodexBoot::Ready && (boots || saw_output)) rt.restart->seen = true;
    if (!rt.restart->seen) {
        // A boot has its own budgets (poll_session, fail_codex_boot); any other harness has one for its first line.
        if (boots || now_ms < *rt.restart->since_ms || now_ms - *rt.restart->since_ms < kCodexBootStepTimeoutMs) return true;
        // Every tab's silent driver ends with it, whichever is polled first.
        for (auto& [sid, other] : sessions_) {
            if (other.snap.config.ai_name != ai || !other.restart || other.restart->seen || !other.proc ||
                boots_before_prompt(other.snap.config.harness)) {
                continue;
            }
            park_stopped_driver(other, now_ms);
            reset_dead_driver(other);
            other.snap.driver_down = true;
            count_failed_start(other);
        }
        fail_pending_restart(ai, "the fresh driver said nothing for " +
                                     std::to_string(kCodexBootStepTimeoutMs / 1000) + " s");
        return true;
    }
    std::vector<Runtime*> group;
    for (auto& [sid, other] : sessions_) {
        if (other.snap.config.ai_name != ai || !other.restart) continue;
        if (!session_is_live(sid)) {
            other.restart.reset();
            continue;
        }
        if (!other.restart->seen) return true;
        group.push_back(&other);
    }
    // Every fresh driver of the AI has been seen alive: the stop ends, and mail waits for the person's prompt.
    for (Runtime* one : group) {
        const std::size_t items = one->snap.transcript.size();
        one->snap.stopped_by_person = false;
        one->snap.await_person = true;
        if (!one->restart->ready_line.empty()) {
            one->snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Notice, 0, scrub_text(one->restart->ready_line)});
        }
        if (Status ps = persist_session(one->snap); !ps.is_ok()) {
            // Not recorded, so not ready: this session and the ones after it stay pending, tried again at the next poll.
            one->snap.transcript.resize(items);
            one->snap.stopped_by_person = true;
            one->snap.await_person = false;
            log_line("restart of " + ai + ": the ready driver could not be recorded: " + ps.message());
            return rt.restart.has_value();
        }
        one->restart.reset();
    }
    return false;
}

Status DriverSessionManager::restart_driver(const std::string& session_id, std::uint64_t now_ms,
                                            std::string* answer_out) {
    if (answer_out) answer_out->clear();
    const auto me = sessions_.find(session_id);
    if (me == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms != 0) last_now_ms_ = now_ms;
    const std::uint64_t now = last_now_ms_;
    const std::string name = me->second.snap.config.ai_name;

    std::vector<std::string> sids;
    bool alive = false;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != name || rt.snap.closed || !session_is_live(sid)) continue;
        sids.push_back(sid);
        alive = alive || (rt.snap.driver_alive && rt.proc != nullptr);
    }
    if (sids.empty()) {
        if (answer_out) *answer_out = scrub_text("Restarting " + name + "'s driver: no live session to restart.");
        return Status::ok();
    }
    clear_pending_restart(name);

    bool saw_open_turn = false;
    std::vector<std::string> failed;
    const auto say_failed = [&](const std::string& sid, const std::string& why) {
        failed.push_back((sids.size() > 1 ? "in session " + sid + ", " : std::string()) + why);
    };
    for (const std::string& sid : sids) {
        Runtime& rt = sessions_.find(sid)->second;
        std::string cut;
        if (rt.snap.open_turn != 0 && rt.proc != nullptr && rt.snap.driver_alive) {
            saw_open_turn = true;
            cut = rt.proc->poll_exit().exited
                      ? "This turn was ended by the restart: its driver exited before the turn's end."
                      : "This turn was ended by the restart: its driver was ended with its child agents before the turn's end.";
        }
        const Status slate = blank_slate(sid);
        // blank_slate ends a driver that would not take its stop line, and says so in the session.
        if (rt.proc == nullptr) cut.clear();
        end_driver_by_person(rt, now, cut);
        // An account chosen and waiting for the old driver is the fresh one's.
        rt.start_owed = false;
        if (Status as = apply_next_account(rt, now); !as.is_ok()) {
            say_failed(sid, as.message());
            continue;
        }
        rt.snap.stopped_by_person = true;
        rt.snap.await_person = false;
        rt.snap.sign_in_held = false;
        rt.snap.driver_down = false;
        rt.snap.failed_starts = 0;
        rt.snap.starts_held = false;
        if (!slate.is_ok()) {
            say_failed(sid, slate.message());
            continue;
        }
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            say_failed(sid, ps.message());
            continue;
        }
        // The account chosen while the turn ran is the fresh driver's (session_account.cpp).
        rt.start_owed = false;
        if (Status as = apply_next_account(rt, now); !as.is_ok()) {
            say_failed(sid, as.message());
            continue;
        }
        poll_reaps(now);
        if (old_driver_ending(sid)) {
            rt.start_owed = true;  // started by the poll that sees it gone (start_after_old_driver)
            rt.start_owed_since_ms.reset();
        } else if (Status ss = start_fresh_driver(rt, sid, now); !ss.is_ok()) {
            say_failed(sid, ss.message());
        }
    }

    const std::string who = "Restarting " + name + (sids.size() > 1 ? "'s " + std::to_string(sids.size()) + " drivers"
                                                                    : std::string("'s driver"));
    const std::string failed_head = who + (saw_open_turn ? ": what ran was stopped, but the start failed: "
                                                         : ": the start failed: ");
    std::string line;
    if (!failed.empty()) {
        std::string why;
        for (std::size_t i = 0; i < failed.size(); ++i) why += (i ? "; " : "") + failed[i];
        fail_pending_restart(name, why);
        line = failed_head + why + ".";
    } else {
        std::string ready = who;
        ready += saw_open_turn ? ": the work that ran is stopped and its driver ends with its child agents, then it starts again"
                 : alive       ? ": it ends now and starts again"
                               : ": it starts now";
        ready += " on the drivers file and its launcher's files as they are now, resuming this conversation."
                 " As /stop does, everything else goes: what was queued, the wakes and timers it set, its declarations."
                 " It is ready for your next prompt.";
        for (const std::string& sid : sids) {
            Runtime& rt = sessions_.find(sid)->second;
            rt.restart = Runtime::PendingRestart{};
            if (sid != session_id) continue;
            rt.restart->ready_line = ready;
            rt.restart->failed_head = failed_head;
        }
        line = who + (saw_open_turn ? ": the work that ran is stopped, and " : ": ") +
               (sids.size() > 1 ? "fresh drivers are starting." : "a fresh driver is starting.") +
               " It has not been seen alive yet; this tab says when it is ready, or why it failed.";
    }
    if (answer_out) *answer_out = scrub_text(line);
    return Status::ok();
}

} // namespace nexus::app::drivers
