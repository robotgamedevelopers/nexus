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

#include "driver_ending.h"
#include "json.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

bool DriverSessionManager::session_is_live(const std::string& session_id) const {
    if (const auto it = sessions_.find(session_id); it != sessions_.end() && it->second.snap.closed) return false;
    if (!live_session_) return true;
    return live_session_(session_id);
}

void DriverSessionManager::park_stopped_driver(Runtime& rt, std::uint64_t now_ms, bool graceful) {
    if (!rt.proc) return;
    driver_ends(rt, now_ms, rt.proc->holds_pid());  // one whose exit was collected already ended by itself
    DriverJobs jobs = std::exchange(rt.jobs, DriverJobs{});
    Tracked known = plan_end(jobs.tracked, rt.proc->pid()).targets;  // what driver_ends just asked to stop
    std::vector<std::string> discard;
    bool eof = false;
    (void)rt.proc->read_lines(0, discard, eof);
    if (graceful) (void)rt.proc->close_stdin();
    else (void)rt.proc->terminate(false);
    reaping_.push_back(ReapingDriver{rt.snap.config.session_id, std::move(rt.proc), now_ms, std::move(jobs),
                                      std::move(known), now_ms, std::nullopt, false, false, {}, {}});
    if (graceful) reaping_.back().ending.emplace(now_ms);
}

bool DriverSessionManager::old_driver_ending(const std::string& session_id) const {
    for (const auto& row : reaping_) {
        if (row.session_id == session_id && row.left_account.empty()) return true;
    }
    return false;
}

bool DriverSessionManager::account_driver_ends(const Runtime& rt) const {
    const SessionConfig& c = rt.snap.config;
    return std::any_of(reaping_.begin(), reaping_.end(), [&](const ReapingDriver& row) {
        return !row.left_account.empty() && row.left_account == c.account && row.left_ai == c.ai_name;
    });
}

void DriverSessionManager::kill_old_drivers(const std::string& session_id) {
    for (auto& row : reaping_) {
        // One left for another account has its own seconds: it may be storing the login it renewed. So has one whose input was
        // closed: it may be writing the conversation the next one goes on in (v1 Supervisor::endQuietly waits it out).
        if (row.session_id == session_id && row.left_account.empty() && !row.ending) (void)row.proc->terminate(true);
    }
}

void DriverSessionManager::end_drivers() {
    end_drivers([] { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch()).count()); },
                [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); });
}

void DriverSessionManager::end_drivers(const std::function<std::uint64_t()>& now_ms, const std::function<void(int)>& wait_ms) {
    if (closed_) return;
    // Keep each handle with the jobs the driver started. The same shutdown record is needed whether the
    // driver accepts EOF, needs a signal or was already stopping when the server was asked to end.
    for (auto& kv : sessions_) park_at_shutdown(kv.second, true);
    const std::uint64_t begun = now_ms(), origin = last_now_ms_;
    // Job notices use the session clock. Advance it by elapsed time, never by the steady clock's epoch.
    // Finish detached jobs before the engine joins its workers: a worker can block until core's deadline.
    const auto waiting = [&] { return !job_sweeps_.empty() || !reaping_.empty(); };
    while (waiting()) {
        last_now_ms_ = origin + (now_ms() - begun);
        poll_reaps(last_now_ms_, /*ending_server=*/true);
        sweep_jobs(last_now_ms_);
        if (waiting()) wait_ms(10);
    }
}

void DriverSessionManager::poll_reaps(std::uint64_t now_ms, bool ending_server) {
    std::vector<ReapingDriver> keep;
    keep.reserve(reaping_.size());
    // A look at each tick of a grace, one for all of them, before any exit is collected: what a driver started is found
    // by its pid until then.
    const auto needs_look = [&](const auto& row) {
        return row.looked_ms != now_ms || (ending_server && !row.ending);
    };
    std::vector<JobRow> table;
    if (std::any_of(reaping_.begin(), reaping_.end(), needs_look)) table = host_.processes();
    for (auto& row : reaping_) {
        if (needs_look(row)) end_late_jobs(row, table, now_ms);
        row.looked_ms = now_ms;
        if (row.ending) {
            std::vector<std::string> unread;
            bool eof = false;
            (void)row.proc->read_lines(0, unread, eof);  // a full pipe can keep a driver from ending
            const bool exited = row.proc->poll_exit().exited;
            const auto act = row.ending->step(now_ms, exited, ending_server);
            // A successful force stop can still be waiting to be reaped. Only a failed request needs
            // to leave the live mark behind for recovery when the shutdown grace is spent.
            if (exited || (act == DriverEnding::Act::done && row.force_stop_accepted)) {
                // A session that went to another account left this one behind: what it stores now is of the next one's.
                const auto it = row.left_account.empty() ? sessions_.find(row.session_id) : sessions_.end();
                if (it != sessions_.end()) store_driver_end(it->second, *row.proc);
            }
            if (act == DriverEnding::Act::terminate) (void)row.proc->terminate(false);
            if (act == DriverEnding::Act::kill) row.force_stop_accepted = row.proc->terminate(true).is_ok();
            if (act != DriverEnding::Act::done) keep.push_back(std::move(row));
            continue;
        }
        // POSIX poll_exit ends the group before reaping its leader. Never signal a collected number.
        bool exited = row.proc->poll_exit().exited;
        row.term_ms = std::min(row.term_ms, now_ms);  // a clock that stepped back keeps no driver alive longer
        const bool grace_spent = now_ms - row.term_ms >= kTermGraceMs;
        if (!exited && grace_spent) row.force_stop_accepted = row.proc->terminate(true).is_ok();
        if (!exited) exited = row.proc->poll_exit().exited;
        if (row.immediate_shutdown && (exited || row.force_stop_accepted)) {
            const auto it = sessions_.find(row.session_id);
            if (it != sessions_.end()) store_driver_end(it->second, *row.proc);
        }
        // A final server stop has no replacement waiting on this handle. Release it after the force attempt
        // and finish any detached job sweeps before joining workers, even if the process has not yet reaped.
        if (!exited && !(ending_server && grace_spent)) keep.push_back(std::move(row));
    }
    reaping_ = std::move(keep);
}

void DriverSessionManager::end_driver_by_person(Runtime& rt, std::uint64_t now_ms, const std::string& cut_line) {
    if (!cut_line.empty()) {
        seal_growing_internal(rt, true);
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(cut_line)});
    }
    park_stopped_driver(rt, now_ms);
    rt.started_key.clear();
    reset_dead_driver(rt);
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
}

Status DriverSessionManager::end_stopped_driver(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.end_after_stop || !rt.proc || rt.closing_since_ms || rt.snap.open_turn != 0 ||
        rt.codex_boot != Runtime::CodexBoot::Ready)
        return Status::ok();
    note_driver_end(rt, std::string(kEndedAfterStop));
    park_stopped_driver(rt, now_ms, /*graceful=*/true);
    rt.started_key.clear();
    reset_dead_driver(rt);
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
    return persist_session(rt.snap);
}

Status DriverSessionManager::start_fresh_driver(Runtime& rt, const std::string& session_id, std::uint64_t now_ms) {
    Status ss = start_driver(session_id);
    // One that started and would not take its first line is not left running.
    if (!ss.is_ok() && rt.proc && !rt.codex_boot_reaping) end_driver_by_person(rt, now_ms, "");
    // Refused for want of a login: held at once, so that the sign-in is offered before any other prompt.
    if (!ss.is_ok() && !rt.proc && !store_.failed()) hold_if_no_login(rt, ss);
    return ss;
}

Status DriverSessionManager::start_owed_work(Runtime& rt, const std::string& session_id, std::uint64_t now_ms) {
    // A start that waits goes on by itself, and one that was refused waits for what it lacks (start_gate.cpp).
    if (!rt.work_owed || waits_to_start(rt) || rt.start_refused) return Status::ok();
    // The first poll only says that the old driver is gone: the bus settles what it had given to it (on_driver_exit)
    // before a fresh one runs in its place.
    if (!std::exchange(rt.polled_since_open, true)) return Status::ok();
    if (old_driver_ending(session_id)) return Status::ok();  // never two on one conversation; KILLed after its grace
    // A stopped AI stays stopped: the person's prompt goes first there and what is left follows it. After the last failed
    // start the next prompt tries again.
    if (rt.snap.queue.empty() || rt.snap.open_turn != 0 || rt.snap.starts_held ||
        (rt.snap.stopped_by_person && !faults_.owed_starts_stopped)) {
        rt.work_owed = false;
        return Status::ok();
    }
    // Still owed, and started once this ends: a sign-in, the person's prompt after a /restart, or a credits hold. That
    // one keeps the person's queued prompts too, as v1's held start does (supervisor.cpp:201-215, 2173): only a prompt
    // they give now is the check.
    const bool persons = std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(),
                                     [](const SessionSnapshot::QueuedPrompt& q) { return !q.is_peer && !q.is_wake; });
    // An account signed out by another session's refusal holds what is not the person's, as at any drain (sign_in.cpp).
    if (rt.snap.sign_in_held || (rt.snap.limit.waits != SessionSnapshot::Limit::Waits::No && !rt.snap.next_account) || (!persons && (rt.snap.await_person || held_for_sign_in(rt))) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    // The bus's answers, asked last: a closed tab is owed nothing, and the stop is the AI's (v1 Supervisor::stoppedNow),
    // so a server that ended while it was being given to each tab left one that does not know of it.
    if (!session_is_live(session_id)) {
        rt.work_owed = false;
        return Status::ok();
    }
    if (ai_stopped_ && ai_stopped_(rt.snap.config.ai_name)) return Status::ok();
    // Down because the server went, not because this driver failed: a start that fails is counted, and tried again by the
    // next poll until kMaxFailedStarts.
    const bool was_down = std::exchange(rt.snap.driver_down, false);
    if (faults_.owed_starts_stopped) rt.snap.stopped_by_person = false;
    const Status ds = drain_or_down(rt, now_ms);
    if (store_.failed()) rt.snap.driver_down = was_down;  // memory stays as stored
    if (!ds.is_ok() && rt.start_refused) {
        // Something the start needs is missing: said, and it waits (start_gate.cpp).
        rt.work_owed = false;
        return Status::ok();
    }
    return ds;
}

bool DriverSessionManager::start_after_old_driver(Runtime& rt, const std::string& session_id, std::uint64_t now_ms) {
    if (rt.old_driver_wait && !account_driver_ends(rt)) {
        rt.old_driver_wait = false;
        if (!rt.start_owed) {
            (void)start_arrived(rt, now_ms);
            return true;
        }
    }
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
        // Said, and what waits still goes once the old one has gone (start_owed_work).
        if (old_driver_ending(session_id)) start_what_waits(rt);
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
            count_failed_start(other, "it said nothing for " + std::to_string(kCodexBootStepTimeoutMs / 1000) + " s");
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
        const Status slate = blank_slate_internal(sid, nullptr, /*restarting=*/true);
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
        rt.go_on_owed = false;  // a blank slate: nothing goes on by itself
        rt.reach = {};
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
