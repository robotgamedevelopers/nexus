// Roadmap row 3.8 (t-sp-after-commit), area `jobs`: in-memory side effects apply only after their commit succeeds.
// Sweep of row 3.8 (its pull request lists every site): JOBS-1, JOBS-2, JOBS-10 to JOBS-13. Each check injects one failed
// durable write with a knob the tree already has (a JobStore, EndedWorkStore or AuditSink double; a blocked temp path
// under core::platform::durable_replace) and asserts the right outcome, so it fails on v2 at a172a85b1 and passes once
// the sweep's fix lands.
// No real time (ManualClock), no sockets, no network, no sleeps; every wait is bounded. State lives only under
// v1_parity_work_dir("after-commit-jobs"). Every name below is made up.

#include "tests/behaviour/v1-parity/after-commit/check.h"
#include "tests/behaviour/v1-parity/common/work_dir.h"

#include "app/bus/traits.h"
#include "app/migration/handover.h"
#include "app/migration/v1_parsers.h"
#include "jobs/jobs.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
namespace jobs = nexus::app::jobs;
namespace mig = nexus::app::migration;

namespace {

const char* const kChildFlag = "after-commit-jobs-child";

std::string g_self;

// =====================================================================================================================
// JOBS-2 setup (copied from app/jobs/tests/jobs_test.cpp:425-472 submit_writes_starting_row_before_spawn and the
// FaultStore pattern at jobs_test.cpp:757-762).

class UnwalledCaps final : public jobs::CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        return principal == "ops-unit-7" && capability == "jobs.unwalled";
    }
};

// A MemoryJobStore whose upsert is refused while `fail` is set: the failed terminal job-row write. `refused` counts the
// refusals, so a check can require that its fault fired.
struct FailingJobStore final : jobs::MemoryJobStore {
    bool fail = false;
    int refused = 0;
    jobs::Status upsert(const jobs::JobRecord& record) override {
        if (fail) {
            ++refused;
            return jobs::Status{jobs::Code::os, 0, "after-commit: synthetic job row write failure"};
        }
        return jobs::MemoryJobStore::upsert(record);
    }
};

// JOBS-2: app/jobs/runner.cpp:807-820 (a172a85b1) JobManager::poll.
// Applied early: on the child's exit, poll sets state=exited and the exit status in memory and calls
// held_.retire(held_id) BEFORE store_->upsert(); when the upsert fails, the only held exit is gone and memory says
// exited while the store row says running (after a restart adopt_swap marks the job lost).
// Right outcome: after the failed terminal write the held exit is still held (not retired) and memory and the store
// agree on the job's state, so the write can be retried.
// Model: AppJobs.tla FailStop("row") changes nothing but the store's health; reversed witness `retireafterfail`
// (the exit applied and retired after the refused write) is refused by ExitHeldUntilStored.
void check_jobs2_poll_keeps_exit_until_terminal_write() {
    jobs::ManualClock clock{1700000500};
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    after_commit::require(held.open().ok(), "JOBS-2", "held Manager::open failed");
    nexus::core::held::Epoch ep = 0;
    after_commit::require(held.begin_app(ep).ok(), "JOBS-2", "held Manager::begin_app failed");

    FailingJobStore store;
    UnwalledCaps caps;
    jobs::JobManager mgr(held, clock, audit, &store, &caps, nullptr, nullptr);

    jobs::JobSpec spec;
    spec.principal = "ops-unit-7";
    spec.name = "after-commit-exit-job";
    spec.argv = {g_self, kChildFlag};
    spec.wall.admin_unwalled = true;
    jobs::JobRecord rec;
    after_commit::require(mgr.submit(spec, rec).ok(), "JOBS-2", "JobManager::submit failed");
    after_commit::require(rec.state == jobs::JobState::running && rec.held_id != 0, "JOBS-2",
                          "the submitted child is not running (it must block on stdin until told to go)");

    // The child blocks reading stdin; from here on every terminal job-row write is refused.
    store.fail = true;
    const auto lent = mgr.lent_handles(rec.id);
    after_commit::require(!lent.empty() && lent[0] != nullptr && lent[0]->valid(), "JOBS-2",
                          "no lent stdin handle for the child");
    after_commit::require(nexus::core::platform::write_all(*lent[0], "go\n", 3).ok(), "JOBS-2",
                          "could not write to the child's stdin");

    // Bounded wait, as app/jobs/tests/jobs_test.cpp:155-180 ended_on_its_own does: a blocking read, bounded in time, for
    // end of file on the child's stdout (its exit closes it), then poll, bounded in rounds, until the exit is seen (the
    // terminal write is then refused). No sleeps.
    const auto outs = mgr.output_handles(rec.id);
    after_commit::require(!outs.empty() && outs[0].handle != nullptr && outs[0].handle->valid(), "JOBS-2",
                          "no output handle for the child");
    bool eof = false;
    for (int reads = 0; reads < 64 && !eof; ++reads) {
        char buf[256];
        std::size_t got = 0;
        const auto rs = nexus::core::platform::read_some_timeout(*outs[0].handle, buf, sizeof buf, 10000, got);
        if (!rs.ok()) break;
        eof = got == 0;
    }
    after_commit::require(eof, "JOBS-2", "the child's stdout did not reach end of file within the bound");
    jobs::Status ps{};
    jobs::JobRecord seen = rec;
    for (int i = 0; i < 1000000; ++i) {
        ps = mgr.poll(rec.id, seen);
        if (!ps.ok() || seen.state != jobs::JobState::running) break;
        std::this_thread::yield();
    }
    after_commit::require(!ps.ok(), "JOBS-2",
                          "poll never reached the refused terminal write (child did not exit within the bound)");
    store.fail = false;

    nexus::core::held::HeldInfo hi;
    const bool held_found = held.get(rec.held_id, hi).ok();
    const bool exit_still_held = held_found && hi.record.state == nexus::core::held::State::exited;

    jobs::JobRecord mem;
    const bool mem_found = mgr.get(rec.id, mem).ok();
    std::uint64_t next_id = 0;
    std::vector<jobs::JobRecord> rows;
    after_commit::require(store.load(next_id, rows).ok(), "JOBS-2", "MemoryJobStore::load failed");
    bool row_found = false;
    jobs::JobState row_state = jobs::JobState::lost;
    for (const jobs::JobRecord& r : rows) {
        if (r.id == rec.id) {
            row_found = true;
            row_state = r.state;
        }
    }
    const bool agree = mem_found && row_found && mem.state == row_state;

    const std::string got =
        std::string("held state=") +
        (held_found ? nexus::core::held::state_name(hi.record.state) : "not found") +
        ", memory state=" + (mem_found ? jobs::job_state_name(mem.state) : "not found") +
        ", store row state=" + (row_found ? jobs::job_state_name(row_state) : "not found");
    after_commit::check("JOBS-2 app/jobs/runner.cpp:807-820", exit_still_held && agree,
                        "after the refused terminal write the held exit is still held (exited, not retired) and "
                        "memory and the store row agree on the job's state",
                        got);
    (void)held.shutdown();
}

// =====================================================================================================================
// JOBS-10 to JOBS-13: the same rig. A job is this test program in child mode, blocked on its stdin until told to go.

// A MemoryEndedWorkStore whose upsert is refused while `fail` is set: a failed ended-work session write.
struct FailingEndedStore final : jobs::MemoryEndedWorkStore {
    bool fail = false;
    int refused = 0;
    jobs::Status upsert(const jobs::EndedSessionState& state) override {
        if (fail) {
            ++refused;
            return jobs::Status{jobs::Code::os, 0, "after-commit: synthetic ended-work write failure"};
        }
        return jobs::MemoryEndedWorkStore::upsert(state);
    }
};

// A MemoryAuditSink that refuses the record of a job's spawn (job_spawn, outcome "ok") while `fail` is set.
struct FailingSpawnAuditSink final : jobs::MemoryAuditSink {
    bool fail = false;
    int refused = 0;
    jobs::Status append(const jobs::AuditRecord& record) override {
        if (fail && record.kind == jobs::AuditKind::job_spawn && record.outcome == "ok") {
            ++refused;
            return jobs::Status{jobs::Code::os, 0, "after-commit: synthetic audit write failure"};
        }
        return jobs::MemoryAuditSink::append(record);
    }
};

jobs::JobSpec blocked_child_spec(const char* name, const std::string& session) {
    jobs::JobSpec spec;
    spec.principal = "ops-unit-7";
    spec.name = name;
    spec.session_id = session;
    spec.argv = {g_self, kChildFlag};
    spec.wall.admin_unwalled = true;
    return spec;
}

// The store's row for `id`, and whether there is one.
bool store_row(jobs::MemoryJobStore& store, std::uint64_t id, jobs::JobRecord& out, const char* site) {
    std::uint64_t next_id = 0;
    std::vector<jobs::JobRecord> rows;
    after_commit::require(store.load(next_id, rows).ok(), site, "MemoryJobStore::load failed");
    for (const jobs::JobRecord& r : rows) {
        if (r.id == id) {
            out = r;
            return true;
        }
    }
    return false;
}

// The store's session row for `session`, and whether there is one.
bool stored_session(jobs::MemoryEndedWorkStore& store, const std::string& session, jobs::EndedSessionState& out,
                    const char* site) {
    std::vector<jobs::EndedSessionState> rows;
    after_commit::require(store.load_all(rows).ok(), site, "MemoryEndedWorkStore::load_all failed");
    for (const jobs::EndedSessionState& r : rows) {
        if (r.session_id == session) {
            out = r;
            return true;
        }
    }
    return false;
}

std::size_t audit_count(const jobs::AuditSink& sink, jobs::AuditKind kind, std::uint64_t job_id) {
    std::size_t n = 0;
    for (const jobs::AuditRecord& r : sink.all()) {
        if (r.kind == kind && r.subject == "job-" + std::to_string(job_id)) ++n;
    }
    return n;
}

std::string held_state(nexus::core::held::Manager& held, std::uint64_t held_id, bool& exit_still_held) {
    nexus::core::held::HeldInfo hi;
    const bool found = held.get(held_id, hi).ok();
    exit_still_held = found && hi.record.state == nexus::core::held::State::exited;
    return found ? nexus::core::held::state_name(hi.record.state) : "not found";
}

// Tells the child to go and waits, bounded, for end of file on its stdout (its exit closes it). As JOBS-2 does.
void release_child(jobs::JobManager& mgr, std::uint64_t id, const char* site) {
    const auto lent = mgr.lent_handles(id);
    after_commit::require(!lent.empty() && lent[0] != nullptr && lent[0]->valid(), site, "no lent stdin handle");
    after_commit::require(nexus::core::platform::write_all(*lent[0], "go\n", 3).ok(), site,
                          "could not write to the child's stdin");
    const auto outs = mgr.output_handles(id);
    after_commit::require(!outs.empty() && outs[0].handle != nullptr && outs[0].handle->valid(), site,
                          "no output handle for the child");
    bool eof = false;
    for (int reads = 0; reads < 64 && !eof; ++reads) {
        char buf[256];
        std::size_t got = 0;
        const auto rs = nexus::core::platform::read_some_timeout(*outs[0].handle, buf, sizeof buf, 10000, got);
        if (!rs.ok()) break;
        eof = got == 0;
    }
    after_commit::require(eof, site, "the child's stdout did not reach end of file within the bound");
}

// JOBS-10: app/jobs/runner.cpp:312-320 and :667 (a172a85b1). note_session_ended adds the ended line to the tracker's memory
// before its persist, and record_end_line discards the result: when the session write fails, poll answers ok, memory holds
// a line the store has not, and nothing retries it.
// Right outcome: the refused ended-work write reaches poll's caller as a failure, and the tracker's memory agrees with its
// store (no line in memory that the store lacks).
// Model: AppJobs.tla JobExit gave the ended line in the same step as the exit; reversed witness `lineafterfail`.
void check_jobs10_ended_line_is_committed_before_memory() {
    const char* site = "JOBS-10";
    jobs::ManualClock clock{1700000600};
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    after_commit::require(held.open().ok(), site, "held Manager::open failed");
    nexus::core::held::Epoch ep = 0;
    after_commit::require(held.begin_app(ep).ok(), site, "held Manager::begin_app failed");
    FailingJobStore store;
    FailingEndedStore ended_store;
    jobs::EndedWorkTracker ended(clock, audit, &ended_store);
    UnwalledCaps caps;
    jobs::JobManager mgr(held, clock, audit, &store, &caps, nullptr, &ended);

    const std::string session = "sess-ten";
    jobs::JobRecord rec;
    after_commit::require(mgr.submit(blocked_child_spec("after-commit-ten", session), rec).ok(), site,
                          "JobManager::submit failed");
    after_commit::require(rec.state == jobs::JobState::running, site, "the submitted child is not running");

    ended_store.fail = true;
    release_child(mgr, rec.id, site);
    jobs::Status ps{};
    jobs::JobRecord seen = rec;
    for (int i = 0; i < 1000000; ++i) {
        ps = mgr.poll(rec.id, seen);
        if (!ps.ok() || seen.state != jobs::JobState::running) break;
        std::this_thread::yield();
    }
    after_commit::require(seen.state != jobs::JobState::running || !ps.ok(), site,
                          "poll never saw the child's exit within the bound");
    after_commit::require(ended_store.refused > 0, site, "the ended-work write was never attempted (fault did not fire)");
    ended_store.fail = false;

    jobs::EndedSessionState mem;
    const std::size_t mem_lines = ended.inspect(session, mem) ? mem.pending_lines.size() : 0;
    jobs::EndedSessionState dur;
    const std::size_t dur_lines = stored_session(ended_store, session, dur, site) ? dur.pending_lines.size() : 0;
    const bool told = !ps.ok();
    const bool agree = mem_lines == dur_lines;
    const std::string got = std::string("poll answered ") + (ps.ok() ? "ok" : "a failure") +
                            ", ended lines in memory=" + std::to_string(mem_lines) +
                            ", in the store=" + std::to_string(dur_lines);
    after_commit::check("JOBS-10 app/jobs/runner.cpp:312-320, :667", told && agree,
                        "the refused ended-work write is answered as a failure and the tracker's memory holds no line "
                        "its store lacks",
                        got);
    (void)held.shutdown();
}

// JOBS-11: app/jobs/runner.cpp:849-861 (a172a85b1) JobManager::cancel. cancelled is set in memory and the held exit retired
// before the terminal upsert: when it fails, memory says cancelled, the store says running, and the exit is gone.
// Right outcome: after the refused write the held exit is still held (exited, not retired), memory and the store row agree,
// and nothing is told (no job_cancel record, no ended-work line).
// Model: AppJobs.tla FailStop at JobExit; reversed witness `retireafterfail` (ExitHeldUntilStored).
void check_jobs11_cancel_keeps_exit_until_terminal_write() {
    const char* site = "JOBS-11";
    jobs::ManualClock clock{1700000700};
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    after_commit::require(held.open().ok(), site, "held Manager::open failed");
    nexus::core::held::Epoch ep = 0;
    after_commit::require(held.begin_app(ep).ok(), site, "held Manager::begin_app failed");
    FailingJobStore store;
    jobs::MemoryEndedWorkStore ended_store;
    jobs::EndedWorkTracker ended(clock, audit, &ended_store);
    UnwalledCaps caps;
    jobs::JobManager mgr(held, clock, audit, &store, &caps, nullptr, &ended);

    const std::string session = "sess-eleven";
    jobs::JobRecord rec;
    after_commit::require(mgr.submit(blocked_child_spec("after-commit-eleven", session), rec).ok(), site,
                          "JobManager::submit failed");
    after_commit::require(rec.state == jobs::JobState::running && rec.held_id != 0, site,
                          "the submitted child is not running (it blocks on stdin)");

    store.fail = true;
    jobs::JobRecord out;
    const jobs::Status cs = mgr.cancel(rec.id, out);
    after_commit::require(store.refused > 0, site, "cancel never reached the terminal write (fault did not fire)");
    store.fail = false;

    bool exit_still_held = false;
    const std::string hs = held_state(held, rec.held_id, exit_still_held);
    jobs::JobRecord mem;
    const bool mem_found = mgr.get(rec.id, mem).ok();
    jobs::JobRecord row;
    const bool row_found = store_row(store, rec.id, row, site);
    const bool agree = mem_found && row_found && mem.state == row.state;
    const std::size_t cancel_records = audit_count(sink, jobs::AuditKind::job_cancel, rec.id);
    jobs::EndedSessionState est;
    const std::size_t lines = ended.inspect(session, est) ? est.pending_lines.size() : 0;
    const bool nothing_told = !cs.ok() && cancel_records == 0 && lines == 0;
    const std::string got = std::string("cancel answered ") + (cs.ok() ? "ok" : "a failure") + ", held state=" + hs +
                            ", memory state=" + (mem_found ? jobs::job_state_name(mem.state) : "not found") +
                            ", store row state=" + (row_found ? jobs::job_state_name(row.state) : "not found") +
                            ", job_cancel records=" + std::to_string(cancel_records) +
                            ", ended lines=" + std::to_string(lines);
    after_commit::check("JOBS-11 app/jobs/runner.cpp:849-861", exit_still_held && agree && nothing_told,
                        "after the refused terminal write the held exit is still held, memory and the store row agree, "
                        "and the caller is told the failure and nothing else",
                        got);
    (void)held.shutdown();
}

// JOBS-12: app/jobs/runner.cpp:784-797 (a172a85b1) JobManager::submit. (a) The running row is committed and the job kept in
// memory, then the spawn's audit record fails and submit answers that failure: the caller (pq.cpp:417) walks away from a
// job that runs on with no deadline, and a retry spawns a second. (b) start_session's result is discarded: the session's
// live flag is set in memory and its commit refused, and submit answers ok.
// Right outcome: (a) a submit answered with a failure leaves no running job (memory, store row and held process all not
// running); (b) the refused session write is answered as a failure and the tracker's memory agrees with its store.
// Model: none in the sweep (an answer, not a state); AppJobs.tla's FailStop covers (b).
void check_jobs12_submit_answer_matches_the_job() {
    const char* site = "JOBS-12";
    jobs::ManualClock clock{1700000800};
    nexus::core::held::Manager held;
    after_commit::require(held.open().ok(), site, "held Manager::open failed");
    nexus::core::held::Epoch ep = 0;
    after_commit::require(held.begin_app(ep).ok(), site, "held Manager::begin_app failed");
    UnwalledCaps caps;

    // (a) the spawn's audit record is refused.
    FailingSpawnAuditSink sink_a;
    jobs::AuditLog audit_a(clock, &sink_a);
    FailingJobStore store_a;
    jobs::JobManager mgr_a(held, clock, audit_a, &store_a, &caps, nullptr, nullptr);
    sink_a.fail = true;
    jobs::JobRecord rec_a;
    const jobs::Status sa = mgr_a.submit(blocked_child_spec("after-commit-twelve-a", ""), rec_a);
    after_commit::require(sink_a.refused > 0, site, "the spawn's audit record was never written (fault did not fire)");
    sink_a.fail = false;
    std::uint64_t next_id = 0;
    std::vector<jobs::JobRecord> rows;
    after_commit::require(store_a.load(next_id, rows).ok() && rows.size() == 1, site,
                          "submit did not commit exactly one job row");
    const jobs::JobRecord row_a = rows[0];
    jobs::JobRecord mem_a;
    const bool mem_a_running = mgr_a.get(row_a.id, mem_a).ok() && mem_a.state == jobs::JobState::running;
    nexus::core::held::HeldInfo hi_a;
    const bool held_a_running = row_a.held_id != 0 && held.get(row_a.held_id, hi_a).ok() &&
                                hi_a.record.state == nexus::core::held::State::running;
    const bool row_a_running = row_a.state == jobs::JobState::running;
    const bool a_ok = sa.ok() || (!mem_a_running && !row_a_running && !held_a_running);

    // (b) the session's live flag is refused.
    jobs::MemoryAuditSink sink_b;
    jobs::AuditLog audit_b(clock, &sink_b);
    FailingJobStore store_b;
    FailingEndedStore ended_store;
    jobs::EndedWorkTracker ended(clock, audit_b, &ended_store);
    jobs::JobManager mgr_b(held, clock, audit_b, &store_b, &caps, nullptr, &ended);
    const std::string session = "sess-twelve";
    ended_store.fail = true;
    jobs::JobRecord rec_b;
    const jobs::Status sb = mgr_b.submit(blocked_child_spec("after-commit-twelve-b", session), rec_b);
    after_commit::require(ended_store.refused > 0, site, "the session's live flag was never written (fault did not fire)");
    ended_store.fail = false;
    jobs::EndedSessionState mem_s;
    const bool mem_live = ended.inspect(session, mem_s) && mem_s.live;
    jobs::EndedSessionState dur_s;
    const bool dur_live = stored_session(ended_store, session, dur_s, site) && dur_s.live;
    const bool b_ok = !sb.ok() && mem_live == dur_live;

    const std::string got = std::string("(a) submit answered ") + (sa.ok() ? "ok" : "a failure") +
                            "; running: memory=" + (mem_a_running ? "yes" : "no") +
                            ", store row=" + (row_a_running ? "yes" : "no") +
                            ", held process=" + (held_a_running ? "yes" : "no") +
                            "; (b) submit answered " + (sb.ok() ? "ok" : "a failure") +
                            ", session live in memory=" + (mem_live ? "yes" : "no") +
                            ", in the store=" + (dur_live ? "yes" : "no");
    after_commit::check("JOBS-12 app/jobs/runner.cpp:784-797", a_ok && b_ok,
                        "(a) a submit answered with a failure leaves no job running; (b) a refused session write is "
                        "answered as a failure and the tracker's memory agrees with its store",
                        got);
    (void)held.shutdown();
}

// JOBS-13: app/jobs/runner.cpp:892-898 (a172a85b1) JobManager::adopt_swap. An exit found when the held job is lent to a new
// engine (a live-core swap) is retired before its terminal upsert: when the upsert fails, the open fails and the next open
// finds the row running with no held exit, and marks it lost.
// Right outcome: after the refused write the held exit is still held (exited, not retired), the store row is unchanged
// (running), and nothing is told (no job_exit record).
// Model: AppJobs.tla FailStop at JobExit; reversed witness `retireafterfail` (ExitHeldUntilStored).
void check_jobs13_adopt_keeps_exit_until_terminal_write() {
    const char* site = "JOBS-13";
    jobs::ManualClock clock{1700000900};
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    after_commit::require(held.open().ok(), site, "held Manager::open failed");
    nexus::core::held::Epoch ep = 0;
    after_commit::require(held.begin_app(ep).ok(), site, "held Manager::begin_app failed");
    FailingJobStore store;
    UnwalledCaps caps;
    jobs::JobRecord rec;
    {
        jobs::JobManager first(held, clock, audit, &store, &caps, nullptr, nullptr);
        after_commit::require(first.submit(blocked_child_spec("after-commit-thirteen", ""), rec).ok(), site,
                              "JobManager::submit failed");
        after_commit::require(rec.state == jobs::JobState::running && rec.held_id != 0, site,
                              "the submitted child is not running (it blocks on stdin)");
        release_child(first, rec.id, site);
        // The exit reaches the held table only (the first engine never polls it), bounded in rounds.
        nexus::core::held::HeldInfo hi;
        bool exited = false;
        for (int i = 0; i < 1000000 && !exited; ++i) {
            after_commit::require(held.poll(rec.held_id, hi).ok(), site, "held Manager::poll failed");
            exited = hi.record.state == nexus::core::held::State::exited;
            if (!exited) std::this_thread::yield();
        }
        after_commit::require(exited, site, "the child did not exit within the bound");
    }
    // A live-core swap: the same held table, a new application epoch, a new engine whose terminal write is refused.
    nexus::core::held::Epoch ep2 = 0;
    after_commit::require(held.begin_app(ep2).ok(), site, "held Manager::begin_app (swap) failed");
    jobs::JobManager second(held, clock, audit, &store, &caps, nullptr, nullptr);
    store.fail = true;
    const jobs::Status as = second.adopt_swap();
    after_commit::require(store.refused > 0, site, "adopt_swap never reached the terminal write (fault did not fire)");
    store.fail = false;

    bool exit_still_held = false;
    const std::string hs = held_state(held, rec.held_id, exit_still_held);
    jobs::JobRecord row;
    const bool row_found = store_row(store, rec.id, row, site);
    const bool row_running = row_found && row.state == jobs::JobState::running;
    const std::size_t exit_records = audit_count(sink, jobs::AuditKind::job_exit, rec.id);
    const bool told_failure = !as.ok() && exit_records == 0;
    const std::string got = std::string("adopt_swap answered ") + (as.ok() ? "ok" : "a failure") + ", held state=" + hs +
                            ", store row state=" + (row_found ? jobs::job_state_name(row.state) : "not found") +
                            ", job_exit records=" + std::to_string(exit_records);
    after_commit::check("JOBS-13 app/jobs/runner.cpp:892-898", exit_still_held && row_running && told_failure,
                        "after the refused terminal write the held exit is still held, the store row is unchanged and "
                        "the open is told the failure and nothing else",
                        got);
    (void)held.shutdown();
}

// =====================================================================================================================
// JOBS-1 setup: the v1.0.39 tree builder is copied from
// app/migration/tests/v1_to_v2_handover_rehearsal_test.cpp:119-503 (build_realistic_v1039_tree), Linux host only,
// with every person, AI, account, host and secret replaced by a made-up one.

void write_file_mode(const std::string& path, std::string_view content, unsigned mode = 0600) {
    const fs::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    after_commit::require(static_cast<bool>(out), "JOBS-1", "cannot write fixture file " + path);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
#if !defined(_WIN32)
    after_commit::require(::chmod(path.c_str(), static_cast<mode_t>(mode)) == 0, "JOBS-1", "chmod failed on " + path);
#else
    (void)mode;
#endif
}

void write_bytes_mode(const std::string& path, const std::vector<std::uint8_t>& bytes, unsigned mode = 0600) {
    write_file_mode(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), mode);
}

void set_dir_0700(const std::string& path) {
    std::error_code ec;
    fs::create_directories(path, ec);
#if !defined(_WIN32)
    after_commit::require(::chmod(path.c_str(), 0700) == 0, "JOBS-1", "chmod 0700 failed on " + path);
#endif
}

mig::HandoverOptions build_v1039_tree_linux(const std::string& root) {
    std::error_code ec;
    fs::remove_all(root, ec);

    mig::HandoverOptions opts;
    const std::string home = root + "/home";
    const std::string srv = home + "/.nexus/server";
    const std::string cli = home + "/.nexus/client";
    const std::string ai_root = home + "/nexus";

    set_dir_0700(home + "/.nexus");
    set_dir_0700(srv);
    set_dir_0700(srv + "/nexus-config");
    set_dir_0700(srv + "/store");
    set_dir_0700(srv + "/supervise");
    set_dir_0700(srv + "/notes/files/nb-a1b2c3d4e5f60718-3");
    set_dir_0700(srv + "/sprint");
    set_dir_0700(cli);

    // 1. accounts.json (v3) & ais.json (v2) & credentials.json (0600)
    write_file_mode(srv + "/nexus-config/accounts.json", R"({
  "version": 3,
  "accounts": [
    { "name": "alba-claude", "provider": "claude", "billing": "subscription", "label": "Fixture Max", "email": "operator@example.invalid" },
    { "name": "bruno-agy", "provider": "antigravity", "billing": "subscription", "sign_in_on_use": true },
    { "name": "cleo-codex", "provider": "codex", "billing": "subscription" },
    { "name": "dara-api", "provider": "claude", "billing": "api" }
  ]
}
)", 0600);

    const std::string ais_json =
        "{\n"
        "  \"version\": 2,\n"
        "  \"home_root\": \"" + ai_root + "\",\n"
        "  \"memory\": true,\n"
        "  \"max_subagents\": 32,\n"
        "  \"limit_keeps_out\": [\"/Volumes/archive\"],\n"
        "  \"ais\": [\n"
        "    {\n"
        "      \"name\": \"alba\",\n"
        "      \"admin\": true,\n"
        "      \"limit\": false,\n"
        "      \"accounts\": [\"alba-claude\"],\n"
        "      \"default\": \"alba-claude\",\n"
        "      \"cairns\": \"" + ai_root + "/alba/cairns\",\n"
        "      \"instances\": [{ \"name\": \"benchhost\", \"machine\": \"benchhost\", \"dir\": \"" + ai_root + "/alba\" }]\n"
        "    },\n"
        "    {\n"
        "      \"name\": \"bruno\",\n"
        "      \"limit\": true,\n"
        "      \"accounts\": [\"bruno-agy\", \"alba-claude\"],\n"
        "      \"default\": \"bruno-agy\",\n"
        "      \"max_subagents\": 3,\n"
        "      \"old_homes\": [\"" + home + "/bruno-old-1\", \"" + home + "/bruno-old-2\"],\n"
        "      \"cairns\": \"" + ai_root + "/bruno/cairns\",\n"
        "      \"instances\": [{ \"name\": \"benchhost\", \"machine\": \"benchhost\", \"dir\": \"" + ai_root + "/bruno\" }]\n"
        "    },\n"
        "    {\n"
        "      \"name\": \"cleo\",\n"
        "      \"limit\": true,\n"
        "      \"accounts\": [\"cleo-codex\"],\n"
        "      \"default\": \"cleo-codex\"\n"
        "    },\n"
        "    {\n"
        "      \"name\": \"dara\",\n"
        "      \"limit\": true,\n"
        "      \"accounts\": [\"dara-api\"],\n"
        "      \"default\": \"dara-api\"\n"
        "    }\n"
        "  ]\n"
        "}\n";
    write_file_mode(srv + "/nexus-config/ais.json", ais_json, 0600);

    write_file_mode(srv + "/nexus-config/credentials.json", R"({
  "github": { "default": "GH_FIXTURE_ADMIN", "bruno": "GH_FIXTURE_BRUNO" },
  "ssh": { "hostalpha": "ID_FIXTURE_BRUNO", "hostbeta": "ID_FIXTURE_BRUNO" }
}
)", 0600);

    // 2. Server config, drivers (with legacy 'friend' word coverage), credits book, house
    write_file_mode(srv + "/config",
                    "machine benchhost\n"
                    "claude /usr/local/bin/claude\n"
                    "bus-names bare\n"
                    "asked-every 7\n"
                    "dashboard https://sprint.example.invalid Sprint\n"
                    "dashboard https://fleet.example.invalid Fleet\n", 0600);

    write_file_mode(srv + "/drivers",
                    "driver claude /usr/local/bin/nexus-claude-driver --wall\n"
                    "driver antigravity /usr/local/bin/nexus-rpc-driver --harness antigravity\n"
                    "ai alba claude " + ai_root + "/alba\n"
                    "friend bruno antigravity " + ai_root + "/bruno\n", 0600);

    write_file_mode(srv + "/credits",
                    "cleo-codex\t1796700000\n"
                    "expired-acct\t1000\n", 0600);

    write_file_mode(srv + "/house",
                    "kind=rough-edge\tai=bruno\tid=re-1\ttitle=fixture steer lag\n"
                    "kind=asked\tai=alba\tid=ask-1\tcycle=3\n"
                    "kind=torn_line_without_newline", 0600);

    // 3. Legacy 0600 account values (accounts/<acct>/<what>): made-up, not secrets.
    set_dir_0700(srv + "/accounts");
    set_dir_0700(srv + "/accounts/alba-claude");
    set_dir_0700(srv + "/accounts/bruno-agy");
    set_dir_0700(srv + "/accounts/dara-api");
    write_file_mode(srv + "/accounts/alba-claude/oauth_token", "fixture-oauth-value-not-a-secret-0001\n", 0600);
    write_file_mode(srv + "/accounts/bruno-agy/refresh_token", "fixture-refresh-value-not-a-secret-0002\n", 0600);
    write_file_mode(srv + "/accounts/dara-api/api_key", "fixture-api-value-not-a-secret-0003\n", 0600);

    // 4. AI Homes, Memory (MEMORY.md + notes), Cairns (sessions/nexus-<id>.md + log.jsonl), .old-homes-done
    for (const char* ai : {"alba", "bruno", "cleo", "dara"}) {
        set_dir_0700(ai_root + "/" + ai + "/cairns/sessions");
        set_dir_0700(ai_root + "/" + ai + "/cairns/entries");
        write_file_mode(ai_root + "/" + ai + "/cairns/sessions/nexus-1.md",
                        std::string("# Session cairn for ") + ai + "\nSettled facts preserved.\n", 0600);
        write_file_mode(ai_root + "/" + ai + "/cairns/log.jsonl",
                        std::string("{\"ai\":\"") + ai + "\",\"seq\":1}\n", 0600);

        set_dir_0700(srv + "/ais/" + ai + "/memory");
        write_file_mode(srv + "/ais/" + ai + "/memory/MEMORY.md",
                        std::string("# ") + ai + " Memory Index\n- handover-note.md: cutover rehearsal\n", 0600);
        write_file_mode(srv + "/ais/" + ai + "/memory/handover-note.md",
                        "Every memory note survives v1 -> v2 cutover and rollback.\n", 0600);
    }
    write_file_mode(ai_root + "/bruno/.old-homes-done", home + "/bruno-old-1\n", 0600);

    // 5. Session Store (NXSN v1 snapshot + incremental log records + torn trailing byte)
    mig::V1StoreState st;
    st.next_session = 4;

    mig::V1Session s1;
    s1.id = 1;
    s1.info.ai_name = "bruno";
    s1.info.harness = "antigravity";
    s1.info.account = "bruno-agy";
    s1.info.model = "fixture-model-a";
    s1.info.effort = "high";
    s1.info.instance = "benchhost";
    s1.info.auto_account = true;
    s1.info.goal = "Certify v1 -> v2 live handover";
    s1.info.goal_next_ms = 1796603600000ull;
    s1.info.name = "v2-handover";
    s1.info.harness_name = "8cf23815-b2ba";
    s1.info.prompt_name = "Build v1 -> v2 migration";
    s1.transcript.push_back({0, "Please build v1 -> v2 live handover.", true, 0, 0, {}, false, false, false, false});
    s1.transcript.push_back({1, "On it, modeling in TLA+ first.", true, 0, 0, {}, false, true, false, false});
    s1.transcript.push_back({2, "Compacted context cleanly", true, 0, 10, {}, true, false, false, true});
    s1.transcript.push_back({3, "nexus_ssh hostalpha: TLC 0 errors", true, 0, 0, {}, false, false, true, false});
    s1.transcript.push_back({5, "Nexus message from alba: Go parallel!", true, 0, 0, "raw-bus-envelope", false, false, true, false});
    s1.queue = {"Verify hostbeta compiler", "Open PR against v2"};
    s1.driver.next_turn = 6;
    s1.driver.open_turn = 5;
    s1.driver.session = "agy-conv-1";
    s1.driver.waiting = {"queued-steer-1"};
    s1.driver.summary = true;
    s1.driver.session_dir = ai_root + "/bruno";
    s1.driver.session_account = "bruno-agy";
    s1.driver.continuation_prompt = "Continue after quota switch";
    s1.driver.exhausted_accounts = {"old-acct"};
    s1.driver.model_limit_pending = true;
    s1.driver.working = true;
    s1.driver.waiting_goals = {0};
    s1.driver.goal_turn = true;
    s1.driver.queued_goals = {1};
    s1.driver.turn_mail = {"nx-mail-101"};
    s1.driver.driver_live = true;
    s1.driver.ended_work = {"hostalpha: ninja build exited 0"};
    s1.driver.ended_work_id = 42;
    s1.driver.ended_work_turn = 4;
    s1.driver.ended_work_repeat = 1;
    s1.driver.ended_work_later = {"hostbeta: ctest passed"};
    st.sessions[1] = s1;

    mig::V1Session s2;
    s2.id = 2;
    s2.info.ai_name = "alba";
    s2.info.harness = "claude";
    s2.info.account = "alba-claude";
    s2.info.model = "fixture-model-b";
    s2.info.effort = "high";
    s2.info.closed = true;
    s2.info.archived = true;
    s2.info.archived_ms = 1796590000000ull;
    s2.info.name = "parked-architecture-review";
    s2.transcript.push_back({0, "Park this review session for v2.", true, 0, 0, {}, false, false, false, false});
    s2.transcript.push_back({1, "Parked cleanly with full transcript intact.", true, 0, 0, {}, false, false, false, false});
    st.sessions[2] = s2;

    mig::V1Session s3;
    s3.id = 3;
    s3.info.ai_name = "cleo";
    s3.info.harness = "codex";
    s3.info.account = "cleo-codex";
    s3.info.model = "fixture-model-c";
    s3.info.effort = "high";
    s3.info.clean = true;
    st.sessions[3] = s3;

    st.raw_applied[mig::encode_v1_own_key("bruno", {"bruno", "own-1", "hostalpha sanitizer sweep", "kill 9182", 1796599000000ull, 1796600800000ull, 1, true})] = 1;
    st.raw_applied[mig::encode_v1_own_key("bruno", {"bruno", "own-2", "old finished build", "", 1796590000000ull, 1796591000000ull, 1, false})] = 2;
    st.raw_applied[mig::encode_v1_duty_key("bruno", 1, {"bruno", 1, 0, 1796590000000ull, 0, "earlier"})] = 1;
    st.raw_applied[mig::encode_v1_duty_key("bruno", 2, {"bruno", 2, 1, 1796595000000ull, 0, "available for coordinator"})] = 1;
    st.raw_applied[mig::encode_v1_duty_key("cleo", 1, {"cleo", 1, 2, 1796596000000ull, 1796700000000ull, "offline for credits"})] = 1;
    st.raw_applied["nexus:bus:in:bruno:1796599000-0"] = 1;
    st.raw_applied["nexus:delivered:1:nx-77"] = 1;
    st.raw_applied["nexus:mail-returned:nx-88:1:alba"] = 1;
    st.raw_applied["macos-window-benchhost"] = 19;

    const auto snap_file = mig::encode_v1_snapshot_file(10, mig::encode_v1_snapshot_payload(st));
    write_bytes_mode(srv + "/store/snapshot", snap_file, 0600);

    mig::V1Change make_s4;
    make_s4.kind = mig::V1Change::Kind::SetInfo;
    make_s4.info.ai_name = "dara";
    make_s4.info.harness = "claude";
    make_s4.info.account = "dara-api";
    make_s4.info.model = "fixture-model-d";
    make_s4.info.effort = "medium";
    mig::V1Change app_s4;
    app_s4.kind = mig::V1Change::Kind::Append;
    app_s4.entry = {0, "Cold audit review request", true, 0, 0, {}, false, false, false, false};

    auto log_bytes = mig::encode_v1_log_record(
        11, mig::encode_v1_record_payload(4, {make_s4, app_s4}, "macos-window-benchhost", 20));
    log_bytes.insert(log_bytes.end(), {0x20, 0x00, 0x00, 0x00, 0xDE});
    write_bytes_mode(srv + "/store/log", log_bytes, 0600);

    // 6. Notes v2 (one-shot wake, repeating timer, shared & directed board notes + attached file)
    const std::string attachment_body = "# Handover Spec Attachment\nVerified SHA-256 across v1 -> v2.\n";
    write_file_mode(srv + "/notes/files/nb-a1b2c3d4e5f60718-3/handover-spec.md", attachment_body, 0600);

    mig::V1NotesState notes;
    notes.next_id = 5;
    notes.epoch = "a1b2c3d4e5f60718";
    notes.wakes.push_back({
        "nw-a1b2c3d4e5f60718-1", "bruno", "bruno",
        1796599000000ull, 1796605000000ull,
        "Check PR CI", "Verify Linux and macOS checks green", "ci-check", 1, 0, 0
    });
    notes.wakes.push_back({
        "nw-a1b2c3d4e5f60718-2", "alba", "alba",
        1796599000000ull, 1796602600000ull,
        "Sprint pulse", "Check active stream queue", "sprint-pulse", 0, 600000ull, 1796599600000ull
    });
    notes.board.push_back({
        "nb-a1b2c3d4e5f60718-3", "alba", "bruno",
        1796599500000ull, "Attached the v2 cutover checklist.",
        "", 0,
        {{"handover-spec.md", static_cast<std::uint64_t>(attachment_body.size()),
          mig::sha256_hex_str(attachment_body), {}}}
    });
    notes.board.push_back({
        "nb-a1b2c3d4e5f60718-4", "bruno", "",
        1796599600000ull, "Claimed and finished TLA+ model.",
        "bruno", 1796599900000ull, {}
    });
    write_file_mode(srv + "/notes/notes", mig::encode_v1_notes(notes), 0600);

    // 7. Sprint store
    write_file_mode(srv + "/sprint/state.json", R"({
  "meta": { "coordinator": "bruno", "held": true },
  "streams": [
    { "id": "v2-cutover", "repo": "example-org/example-repo", "base_branch": "v2", "status": "active" }
  ],
  "cards": [
    {
      "id": "card-handover-tla",
      "stream_id": "v2-cutover",
      "state": "landed",
      "assigned_ai": "bruno",
      "base_sha": "4c76c609ddb335520242f03306f0fbd9bcf654c7",
      "head_sha": "b428baaed191d0701aba0e2a050f306c51b49acb"
    },
    {
      "id": "card-handover-rehearsal",
      "stream_id": "v2-cutover",
      "state": "working",
      "assigned_ai": "bruno",
      "base_sha": "b428baaed191d0701aba0e2a050f306c51b49acb"
    }
  ],
  "consumers": [{ "id": "bruno@1", "state": "taken" }],
  "rows": [{ "id": "v2-store-v1035-migration", "state": "doing" }],
  "judges": [{ "id": "judge-1", "verdict": "PASS" }]
}
)", 0600);

    // 8. Client dir (config, kept-drafts.txt + lock, composers.txt + lock, ui-layer.json, prefs)
    write_file_mode(cli + "/config",
                    "server benchhost.local\n"
                    "nova-config /usr/local/bin/nova-config\n", 0600);
    write_file_mode(cli + "/kept-drafts.lock", "", 0600);
    write_file_mode(cli + "/kept-drafts.txt", mig::encode_v1_kept_drafts({
        {"benchhost.local", "retired-ai", "Unsent draft kept for an AI without an active tab\nLine 2"}
    }), 0600);
    write_file_mode(cli + "/composers.lock", "", 0600);
    write_file_mode(cli + "/composers.txt", mig::encode_v1_composers({
        {"benchhost.local", "bruno", "Held message waiting while the build finishes", "In-progress composer draft"},
        {"benchhost.local", "@primary", "", "Primary room draft"}
    }), 0600);
    write_file_mode(cli + "/ui-layer.json", R"({
  "transcript_style": { "scanner_motion": "linear" },
  "ui_style": { "scanner_share_percent": 66.666667 }
}
)", 0600);
    write_file_mode(cli + "/ui-layer-history.jsonl",
                    "{\"who\":\"operator\",\"ai\":\"bruno\",\"key\":\"transcript_style.scanner_motion\",\"to\":\"linear\"}\n",
                    0600);
    write_file_mode(cli + "/tab-order.txt", "nexus tab order 1\nalba\nbruno\ncleo\ndara\n", 0600);
    write_file_mode(cli + "/tab-layout.json", R"({
  "selected": "ai:bruno",
  "tabs": [
    { "key": "ai:alba", "group": "main" },
    { "key": "ai:bruno", "group": "main" },
    { "key": "term:1", "group": "shells", "detail": "/tmp/bruno-v2-handover" }
  ]
}
)", 0600);
    write_file_mode(cli + "/selected-tab.txt", "nexus selected tab 2\nai bruno\n", 0600);
    write_file_mode(cli + "/text-scale.txt", "nexus text scale 1\n1.15\n", 0600);
    write_file_mode(cli + "/hide-mode.txt", "nexus hide mode 1\nhide\n", 0600);
    write_file_mode(cli + "/terminals.txt", "nexus terminals 1\nterminal\nterminal /tmp/bruno-v2-handover\n", 0600);
    write_file_mode(cli + "/restart.txt", "nexus restart 1\noverlay visible\n", 0600);

    // 9. Service unit (Linux systemd user unit)
    const std::string svc_dir = root + "/services";
    set_dir_0700(svc_dir);
    const std::string unit =
        "[Unit]\nDescription=Nexus v1.0.39 Server Supervisor\n\n"
        "[Service]\nExecStart=" + srv + "/current/bin/nexus-server supervise --dir " + srv + "\n"
        "Restart=always\n";
    opts.v1.server_service_unit_path = svc_dir + "/nexus-server.service";
    write_file_mode(opts.v1.server_service_unit_path, unit, 0600);

    opts.v1.host = mig::HostKind::Linux;
    opts.v1.home_dir = home;
    opts.v1.v1_server_dir = srv;
    opts.v1.v1_client_dir = cli;
    // The migration's one clock (row 5.5, #2254): fixed, so the check takes no real time.
    static nexus::app::bus::ManualClock clock(1'796'600'000'000ull);
    opts.v1.clock = &clock;
    opts.v2_root_dir = root + "/v2-root";
    // The test fault seam (app/migration/handover_test_seam.h, #2254): the double stands in for the live service
    // controller, and the fixture has no installed v2 boot tree.
    opts.test_faults.allow_dry_run_controller = true;
    opts.test_faults.skip_v2_boot_target_check = true;
    return opts;
}

// A service controller double: activation succeeds, and on the way it plants a non-empty directory at
// <v2_root>/cutover.marker.tmp, the temporary path core::platform::durable_replace writes cutover.marker through.
// core/platform/posix.cpp:146-148 refuses a non-empty directory there, so the next marker write (the "committed"
// one at handover.cpp:1832, the only marker write after activation) fails. Nothing else in v2 is touched.
class MarkerBlockingController final : public mig::ServiceController {
public:
    int activate_calls = 0;
    int restore_calls = 0;
    bool planted = false;
    mig::Status activate_v2(const mig::HandoverOptions& opts, std::vector<std::string>& actions_out) override {
        ++activate_calls;
        actions_out.push_back("fixture:activate_v2");
        std::error_code ec;
        const fs::path blocker = fs::path(opts.v2_root_dir) / "cutover.marker.tmp" / "keep";
        fs::create_directories(blocker, ec);
        planted = !ec && fs::is_directory(blocker, ec);
        return mig::Status::Ok();
    }
    mig::Status restore_v1(const mig::HandoverOptions&, std::vector<std::string>& actions_out) override {
        ++restore_calls;
        actions_out.push_back("fixture:restore_v1");
        return mig::Status::Ok();
    }
};

// JOBS-1: app/migration/handover.cpp:1709-1710 at a172a85b1 (the marker write is at :1832 since the fix,
// #2312) HandoverEngine::execute_cutover.
// Applied early / result ignored: after the L3 commit_probation is saved, the units swapped and v2 activated,
// `(void)write_durable_text(.../cutover.marker, "committed\n")` (and fs::remove(v2.fenced) with ec unread) are
// ignored; memory goes to V2Committed and the caller is told Ok while the marker on disk still says "probation",
// so the next boot's recover_interrupted rolls the committed v2 back to v1 and drops every v2 write.
// Right outcome: execute_cutover does not report Ok unless the "committed" marker is on disk; a refused marker
// write is reported (its status names cutover.marker).
// Model: V1ToV2Handover.tla ActivateServiceAndCommit sets l3LastGood and cutoverMarker in one step; reversed witness:
// WriteMarker failing after L3Commit, then V2AcceptLiveWrite and RecoverInterrupted, must violate ZeroDataLossOnCommit.
void check_jobs1_cutover_reports_ok_only_with_committed_marker(const fs::path& work) {
#if defined(_WIN32)
    (void)work;
    after_commit::require(false, "JOBS-1", "the marker-write injection uses POSIX durable_replace's temp-path check");
#else
    after_commit::require(mig::HandoverEngine::cutover_enabled_in_build(), "JOBS-1",
                          "built against a library without the cutover (link nexus_app_migration_cutover_on)");
    mig::HandoverOptions opts = build_v1039_tree_linux((work / "cutover").string());
    MarkerBlockingController ctrl;
    opts.service_controller = &ctrl;

    mig::HandoverEngine engine;
    const mig::HandoverReport rep =
        engine.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
    after_commit::require(ctrl.activate_calls == 1 && ctrl.planted, "JOBS-1",
                          "the cutover never reached v2 activation (status: " + rep.status.message + ")");

    std::string marker = "(absent)";
    {
        std::ifstream in(opts.v2_root_dir + "/cutover.marker", std::ios::binary);
        if (in) marker.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const bool told_ok = rep.status.ok();
    const bool ok = told_ok ? (marker == "committed\n")
                            : (rep.status.message.find("cutover.marker") != std::string::npos);
    const std::string got = std::string("execute_cutover status=") +
                            mig::status_code_name(rep.status.code) +
                            (rep.status.message.empty() ? std::string() : " (" + rep.status.message + ")") +
                            ", cutover.marker on disk=\"" + marker + "\"";
    after_commit::check("JOBS-1 app/migration/handover.cpp:1832", ok,
                        "the cutover is reported Ok only with \"committed\\n\" in cutover.marker; a refused "
                        "committed-marker write is reported as a failure naming cutover.marker",
                        got);

    std::error_code ec;
    fs::remove_all(fs::path(opts.v2_root_dir) / "cutover.marker.tmp", ec);
#endif
}

}  // namespace

int main(int argc, char** argv) {
    // Child mode for JOBS-2 and JOBS-10 to JOBS-13: block on stdin until the parent says go, then exit 3.
    if (argc >= 2 && std::strcmp(argv[1], kChildFlag) == 0) {
        char line[16];
        const bool got_line = std::fgets(line, static_cast<int>(sizeof line), stdin) != nullptr;
        return got_line ? 3 : 4;
    }

    after_commit::require(nexus::core::platform::self_path(g_self).ok() && !g_self.empty(), "JOBS-2",
                          "cannot resolve this test's own path for the child job");

    const fs::path work = nexus::v1_parity::v1_parity_work_dir("after-commit-jobs");
    {
        std::error_code ec;
        fs::remove_all(work, ec);
        fs::create_directories(work, ec);
        after_commit::require(!ec, "setup", "cannot create the work directory " + work.string());
    }

    check_jobs1_cutover_reports_ok_only_with_committed_marker(work);
    check_jobs2_poll_keeps_exit_until_terminal_write();
    check_jobs10_ended_line_is_committed_before_memory();
    check_jobs11_cancel_keeps_exit_until_terminal_write();
    check_jobs12_submit_answer_matches_the_job();
    check_jobs13_adopt_keeps_exit_until_terminal_write();

    {
        std::error_code ec;
        fs::remove_all(work, ec);
    }
    return after_commit::finish("v1_parity_after_commit_jobs");
}
