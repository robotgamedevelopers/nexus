// A driver's background jobs in the session manager (ended_work.h has the rules, v1.0.80's): following them while the
// driver runs, ending them with it, and keeping for the AI what became of each. v1: src/server/drivers.cpp
// lookAtTrees, endJobs, sweep, releaseEndedWork; src/server/supervisor.cpp exited. Model: models/AppEndedWork.tla.
#include "sessions.h"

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

void DriverSessionManager::look_at_jobs(Runtime& rt) {
    if (!rt.proc || rt.proc->pid() <= 1) return;
    const std::vector<JobRow> table = host_.processes();
    if (!table.empty()) rt.jobs.look(table, rt.proc->pid(), rt.proc->holds_pid());
}

void DriverSessionManager::look_at_all_jobs(std::uint64_t now_ms) {
    // A clock that stepped back looks again now, never later.
    if (jobs_looked_ms_ != 0 && now_ms >= jobs_looked_ms_ && now_ms - jobs_looked_ms_ < kJobRefreshMs) return;
    jobs_looked_ms_ = now_ms;
    const bool any = std::any_of(sessions_.begin(), sessions_.end(),
                                 [](const auto& kv) { return kv.second.proc && kv.second.proc->pid() > 1; });
    if (!any) return;
    const std::vector<JobRow> table = host_.processes();
    if (table.empty()) return;
    for (auto& [sid, rt] : sessions_) {
        if (rt.proc && rt.proc->pid() > 1) rt.jobs.look(table, rt.proc->pid(), rt.proc->holds_pid());
    }
}

std::vector<std::string> DriverSessionManager::end_jobs(const std::string& session_id, ProcessHandle& proc,
                                                        DriverJobs& jobs, std::uint64_t now_ms) {
    const std::int64_t root = proc.pid();
    if (root <= 1) return {};
    const std::vector<JobRow> table = host_.processes();
    if (!table.empty()) jobs.look(table, root, proc.holds_pid());
    EndPlan plan;
    // With no table there is nothing to check the ids against: nothing is signalled, and each job is said to be unknown.
    if (!table.empty()) plan = plan_end(jobs.tracked, root);
    for (const std::int64_t g : plan.groups) host_.signal_job_group(g, false);
    for (const std::int64_t p : plan.pids) host_.signal_job(p, false);
    const std::string at = utc_of(now_ms);
    std::vector<std::string> lines = ended_work_lines(jobs.finished, jobs.tracked, plan, root, at);
    for (auto& line : lines) line = scrub_text(line);
    if (!plan.targets.empty()) {
        log_line("session " + session_id + ": driver " + std::to_string(root) + " ended: " +
                 scrub_text(describe_ended(plan.targets)) + " of its background jobs ended with it (SIGTERM, then SIGKILL "
                 "after " + std::to_string(kJobTermGraceMs) + " ms)");
        job_sweeps_.push_back(JobSweep{session_id, std::move(plan), now_ms + kJobTermGraceMs, at, false});
    }
    jobs.finished.clear();  // `tracked` stays, for what the driver may still start before it goes (end_late_jobs)
    return lines;
}

void DriverSessionManager::end_late_jobs(ReapingDriver& row, const std::vector<JobRow>& table, std::uint64_t now_ms) {
    // A driver told to end has its grace, and may start a job in it, or one it had just started leaves its group then.
    const std::int64_t root = row.proc->pid();
    if (root <= 1 || table.empty()) return;
    row.jobs.look(table, root, row.proc->holds_pid());
    row.jobs.finished.clear();
    EndPlan plan = plan_late(row.jobs.tracked, root, row.known);
    if (plan.targets.empty()) return;
    for (const std::int64_t g : plan.groups) host_.signal_job_group(g, false);
    for (const std::int64_t p : plan.pids) host_.signal_job(p, false);
    const std::string at = utc_of(now_ms);
    std::vector<std::string> lines = ended_work_lines({}, plan.targets, plan, root, at);
    for (auto& line : lines) line = scrub_text(line);
    row.known.insert(row.known.end(), plan.targets.begin(), plan.targets.end());
    job_sweeps_.push_back(JobSweep{row.session_id, std::move(plan), now_ms + kJobTermGraceMs, at, false});
    const auto it = sessions_.find(row.session_id);
    if (it == sessions_.end()) return;
    SessionSnapshot& snap = it->second.snap;
    const EndedWorkNotice before = snap.ended;
    snap.ended.note(std::move(lines), snap.next_turn);
    if (Status ps = persist_session(snap); !ps.is_ok()) {
        snap.ended = before;
        log_line("session " + row.session_id + ": what ended with its driver was not kept: " + ps.message());
    }
}

void DriverSessionManager::driver_ends(Runtime& rt, std::uint64_t now_ms, bool by_nexus) {
    by_nexus = by_nexus || rt.ended_by_nexus;
    std::vector<std::string> lines = child_lines(rt.snap.child_labels, rt.snap.child_count, by_nexus, utc_of(now_ms));
    for (auto& line : lines) line = scrub_text(line);
    if (rt.proc) {
        for (auto& line : end_jobs(rt.snap.config.session_id, *rt.proc, rt.jobs, now_ms)) {
            lines.push_back(std::move(line));
        }
    }
    rt.snap.ended.note(std::move(lines), rt.snap.next_turn);
    if (rt.snap.ended.turn != 0) rt.snap.ended.resend(2);
}

void DriverSessionManager::end_driver_now(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.proc) return;
    driver_ends(rt, now_ms, true);
    (void)rt.proc->terminate(true);
}

void DriverSessionManager::kill_and_reap(Runtime& rt) {
    if (!rt.proc) return;
    look_at_jobs(rt);
    rt.ended_by_nexus = true;
    (void)rt.proc->terminate(true);
}

void DriverSessionManager::take_back_ended_notice(Runtime& rt) {
    if (rt.snap.open_turn != 0 && rt.snap.ended.turn == rt.snap.open_turn) rt.snap.ended.turn = 0;
    if (rt.snap.open_turn != 0 && rt.snap.told_turn == rt.snap.open_turn) rt.snap.told_turn = rt.snap.note_carried = 0;
}

void DriverSessionManager::sweep_jobs(std::uint64_t now_ms, bool all) {
    if (job_sweeps_.empty()) return;
    std::vector<JobRow> table;
    bool read = false;
    std::vector<JobSweep> keep;
    // What the read shows, stored once every kill is out: a commit waits on the disk, and a kill must not rest on a
    // table that has grown old meanwhile.
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> seen;
    for (JobSweep& s : job_sweeps_) {
        // Bounded by the grace from now, so a clock that stepped back leaves nothing running longer.
        s.deadline_ms = std::min(s.deadline_ms, now_ms + kJobTermGraceMs);
        if (!all && now_ms < s.deadline_ms) {
            keep.push_back(std::move(s));
            continue;
        }
        if (!read) table = host_.processes();
        read = true;
        if (table.empty()) {
            // No evidence: nothing is killed on it, and what the AI was told stays "outcome unknown".
            log_line("session " + s.session_id + ": " + scrub_text(describe_ended(s.plan.targets)) +
                     ": the process table could not be read; their outcome is unknown");
            continue;
        }
        const Tracked left = still_running(s.plan.targets, table);
        const std::string at = utc_of(now_ms);
        std::vector<std::pair<std::string, std::string>> evidence;
        for (const JobRow& r : s.plan.targets) {
            const bool running = std::any_of(left.begin(), left.end(), [&](const JobRow& x) { return x.pid == r.pid; });
            const std::string key = scrub_text(job_key(r));
            if (!running) {
                evidence.emplace_back(key, gone_line(key, s.asked, at));
            } else if (s.killed) {
                evidence.emplace_back(key, stuck_line(key, s.asked, at));
            }
        }
        if (!all && !evidence.empty()) seen.emplace_back(s.session_id, std::move(evidence));
        if (left.empty()) continue;
        if (s.killed) {
            log_line("session " + s.session_id + ": " + scrub_text(describe_ended(left)) +
                     " still running after SIGKILL: their outcome is unknown");
            continue;
        }
        // A group only while a member the end hit still runs in it: the ids may be another program's by now.
        for (const std::int64_t g : s.plan.groups) {
            if (std::any_of(left.begin(), left.end(), [&](const JobRow& r) { return r.pgid == g; })) {
                host_.signal_job_group(g, true);
            }
        }
        for (const std::int64_t p : s.plan.pids) {
            if (std::any_of(left.begin(), left.end(), [&](const JobRow& r) { return r.pid == p; })) {
                host_.signal_job(p, true);
            }
        }
        log_line("session " + s.session_id + ": " + scrub_text(describe_ended(left)) +
                 " still running after the grace: SIGKILL");
        if (all) continue;
        s.plan.targets = left;
        s.killed = true;
        s.deadline_ms = now_ms + kKillLookMs;
        keep.push_back(std::move(s));
    }
    job_sweeps_ = std::move(keep);
    for (auto& [sid, evidence] : seen) {
        const auto it = sessions_.find(sid);
        if (it == sessions_.end()) continue;
        SessionSnapshot& snap = it->second.snap;
        const EndedWorkNotice before = snap.ended;
        snap.ended.seen(std::move(evidence), snap.next_turn);
        if (Status ps = persist_session(snap); !ps.is_ok()) {
            snap.ended = before;  // as the store has it
            log_line("session " + sid + ": what ended with its driver was not kept: " + ps.message());
        }
    }
}

void DriverSessionManager::settle_jobs_at_close() {
    // The jobs told to stop get their grace here, since no poll comes after; most go at once, and then so does this.
    // Two bounded waits: to SIGKILL, and to the look after it.
    constexpr std::uint64_t kPauseMs = 10;
    for (std::uint64_t waited = 0; !job_sweeps_.empty() && waited < kJobTermGraceMs + 2 * kKillLookMs; waited += kPauseMs) {
        const std::vector<JobRow> table = host_.processes();
        if (table.empty()) break;
        for (JobSweep& s : job_sweeps_) {
            if (still_running(s.plan.targets, table).empty()) s.deadline_ms = 0;  // gone: said so now
        }
        sweep_jobs(last_now_ms_ + waited);
        if (!job_sweeps_.empty()) host_.pause_at_close();
    }
    sweep_jobs(last_now_ms_, true);
}

DriverSessionManager::JobsView DriverSessionManager::jobs_view(const std::string& session_id) const {
    JobsView out;
    if (const auto it = sessions_.find(session_id); it != sessions_.end()) {
        for (const JobRow& r : it->second.jobs.tracked) out.tracked.push_back(r.pid);
        for (const JobRow& r : it->second.jobs.finished) out.finished.push_back(r.pid);
    }
    for (const JobSweep& s : job_sweeps_) {
        if (s.session_id != session_id) continue;
        for (const JobRow& r : s.plan.targets) (s.killed ? out.killed : out.asked).push_back(r.pid);
    }
    return out;
}

std::vector<std::string> DriverSessionManager::ended_work_list(const std::string& ai_name) const {
    std::vector<std::string> out;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != ai_name) continue;
        for (auto& line : rt.snap.ended.listed(sid)) out.push_back(std::move(line));
    }
    return out;
}

bool DriverSessionManager::release_ended_work(const std::string& ai_name, const std::string& number,
                                              std::string& answer, std::string& why) {
    answer.clear();
    why.clear();
    const std::uint64_t notice = EndedWorkNotice::number_of(number);
    // Every conversation of the AI whose notice has that id, in one commit: the answer carries what the store let go.
    std::vector<std::pair<Runtime*, EndedWorkNotice>> released;
    std::string text;
    for (auto& [sid, rt] : sessions_) {
        if (notice == 0 || rt.snap.config.ai_name != ai_name) continue;
        EndedWorkNotice before = rt.snap.ended;
        std::vector<std::string> carried;
        if (!rt.snap.ended.release(notice, carried, rt.snap.next_turn)) continue;
        released.emplace_back(&rt, std::move(before));
        text += (text.empty() ? "" : "\n") + EndedWorkNotice::released(number, sid, carried);
    }
    if (released.empty()) {
        why = EndedWorkNotice::none_waits(number);
        return false;
    }
    const Status ps = store_.transact([&](store::Transaction& tx) {
        for (const auto& [rt, before] : released) {
            Status s = tx.put(std::string(kSessionKind), rt->snap.config.session_id, encode_session_record(rt->snap),
                              store::SchemaVersion{1, 1, 1});
            if (!s.is_ok()) return s;
        }
        return Status::ok();
    });
    if (!ps.is_ok()) {
        for (auto& [rt, before] : released) rt->snap.ended = std::move(before);
        why = "It was not released: " + ps.message();
        return false;
    }
    answer = std::move(text);
    return true;
}

}  // namespace nexus::app::drivers
