// A reaped child, two in-memory stores and a manual clock. No process or descriptor is created.
// Row 3.8 (after commit): a job's terminal row commits before its exit is applied, told or retired; a refused write
// changes nothing and is not retried (the engine fails stop), and the next engine recovers from the store.
#include "check.h"
#include "jobs/jobs.h"

#include <string>
#include <utility>

namespace nexus::core::held {
struct HeldTestAccess {
    static void reaped(Manager& held) {
        Manager::Entry e;
        e.record.id = 17;
        e.record.core_epoch = held.core_epoch();
        e.record.token = "fixture";
        e.reaped_pending = true;
        e.pending_exit.code = 23;
        held.entries_.push_back(std::move(e));
    }
};
}  // namespace nexus::core::held

namespace nexus::app::jobs {
struct JobRecoveryTestAccess {
    static void attach(JobManager& jobs, const JobRecord& row) {
        jobs.entries_.push_back(JobManager::Entry{row, LogRing(256), {}, {}, 256, 0, {}, {}});
    }
};
}  // namespace nexus::app::jobs

namespace {
using namespace nexus::app::jobs;
namespace held = nexus::core::held;

struct CutStore final : MemoryJobStore {
    bool fail = false;
    bool cut_after_lost = false;
    Status upsert(const JobRecord& row) override {
        if (fail) return Status{Code::os, 0, "interrupted terminal save"};
        Status s = MemoryJobStore::upsert(row);
        if (s.ok() && cut_after_lost && row.state == JobState::lost)
            return Status{Code::os, 0, "interrupted after lost commit"};
        return s;
    }
    JobRecord read() {
        std::uint64_t next = 0;
        std::vector<JobRecord> rows;
        CHECK_OK(load(next, rows));
        CHECK(rows.size() == 1);
        return rows.empty() ? JobRecord{} : rows.front();
    }
};

// A refused terminal write (poll's exit, or cancel) changes nothing: the store row and memory still say running, the
// held exit is kept, and nothing is audited or told. There is no retry (row 3.8: the engine fails stop on a refused
// commit). The next engine reads the store: on a live core (`cold` false) it adopts the kept exit and reports it once;
// on a cold core (no held table) the job is lost, reported once as driver_unknown.
void refused_then_restart(bool cancel, bool cold) {
    ManualClock clock;
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    held::Manager core;
    CHECK_OK(core.open());
    held::Epoch epoch = 0;
    CHECK_OK(core.begin_app(epoch));
    held::HeldTestAccess::reaped(core);
    CutStore store;
    JobRecord initial;
    initial.id = 1;
    initial.held_id = 17;
    initial.held_token = "fixture";
    initial.session_id = "retry";
    CHECK_OK(store.upsert(initial));
    MemoryEndedWorkStore end_store;
    EndedWorkTracker ended(clock, audit, &end_store);
    CHECK_OK(ended.start_session(initial.session_id));
    {
        JobManager jobs(core, clock, audit, &store, nullptr, nullptr, &ended);
        JobRecoveryTestAccess::attach(jobs, initial);
        store.fail = true;
        JobRecord out;
        CHECK_REFUSED(cancel ? jobs.cancel(1, out) : jobs.poll(1, out), Code::os);
        store.fail = false;
        CHECK(store.read().state == JobState::running);
        CHECK_OK(jobs.get(1, out));
        CHECK(out.state == JobState::running);
        held::HeldInfo info;
        CHECK_OK(core.get(17, info));
        CHECK(info.record.state == held::State::exited && info.record.exit_status.code == 23);
        CHECK(audit.entries().empty());
        EndedSessionState session;
        CHECK(ended.inspect(initial.session_id, session));
        CHECK(session.live && session.pending_lines.empty());
    }
    clock.advance(10);

    held::Manager cold_core;
    if (cold) {
        CHECK_OK(cold_core.open());
        CHECK_OK(cold_core.begin_app(epoch));
    } else {
        CHECK_OK(core.begin_app(epoch));  // a live-core swap: the held table survives
    }
    held::Manager& next_core = cold ? cold_core : core;
    AuditLog reopened(clock, &sink);
    EndedWorkTracker restored(clock, reopened, &end_store);
    CHECK_OK(restored.load());
    JobManager fresh(next_core, clock, reopened, &store, nullptr, nullptr, &restored);
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.adopt_swap());  // idempotent: told once
    CHECK_OK(fresh.poll_all());
    const auto saved = store.read();
    CHECK(!saved.report_pending);
    JobRecord out;
    CHECK_OK(fresh.get(1, out));
    CHECK(out.state == saved.state);
    EndedSessionState session;
    CHECK(restored.inspect(initial.session_id, session));
    CHECK(!session.live && session.pending_lines.size() == 1);
    int exits = 0;
    for (const auto& r : reopened.entries()) {
        if (r.kind == AuditKind::job_exit && r.subject == "job-1") ++exits;
    }
    CHECK(exits == 1);
    if (cold) {
        CHECK(saved.state == JobState::lost && !saved.has_exit_status);
        CHECK(session.pending_lines.size() == 1 && session.pending_lines[0].outcome == EndedOutcome::driver_unknown);
    } else {
        CHECK(saved.state == JobState::exited && saved.has_exit_status && saved.exit_status.code == 23);
        CHECK(session.pending_lines.size() == 1 &&
              session.pending_lines[0].outcome == EndedOutcome::finished_on_own);
        held::HeldInfo info;
        CHECK_OK(core.get(17, info));
        CHECK(info.record.state == held::State::retired);
    }
}

struct RefusingTable final : held::HeldTable {
    bool reject = true;
    Status load(held::HeldSnapshot&) override { return {}; }
    Status save_meta(held::HeldId, held::Epoch) override { return {}; }
    Status upsert(const held::HeldRecord&) override { return {}; }
    Status remove(held::HeldId) override {
        return reject ? Status{Code::os, 0, "interrupted retirement"} : Status{};
    }
};

struct RefusingNotices final : MemoryEndedWorkStore {
    bool reject = false;
    Status upsert(const EndedSessionState& row) override {
        if (reject) return Status{Code::os, 0, "interrupted notice"};
        return MemoryEndedWorkStore::upsert(row);
    }
};

// The terminal row commits with its report owed (report_pending); then the ended-work line's write (or the held exit's
// retirement) is refused. poll answers the failure and stops there. The owed report is replayed from the store by the
// next engine, on a live core (`cold` false) or a cold one, exactly once: one line, one audit record, nothing owed.
void reporting_failure(bool refuse_retire, bool cold) {
    ManualClock clock;
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    RefusingTable table;
    table.reject = refuse_retire;
    held::Manager core;
    CHECK_OK(core.open(&table));
    held::Epoch epoch = 0;
    CHECK_OK(core.begin_app(epoch));
    held::HeldTestAccess::reaped(core);
    CutStore store;
    JobRecord row;
    row.id = 1;
    row.held_id = 17;
    row.held_token = "fixture";
    row.session_id = "shared";
    row.name = "last job";
    CHECK_OK(store.upsert(row));
    RefusingNotices lines;
    EndedWorkTracker ended(clock, audit, &lines);
    // A sibling job already ended. Generic restart handling cannot supply this job's notice.
    EndedWorkLine first;
    first.label = "other job";
    CHECK_OK(ended.note_session_ended(row.session_id, {first}));
    lines.reject = !refuse_retire;
    {
        JobManager jobs(core, clock, audit, &store, nullptr, nullptr, &ended);
        JobRecoveryTestAccess::attach(jobs, row);
        JobRecord out;
        CHECK_REFUSED(jobs.poll(1, out), Code::os);
        CHECK(out.state == JobState::exited && out.exit_status.code == 23);
        EndedSessionState session;
        CHECK(ended.inspect(row.session_id, session));
        // A refused line write leaves memory as the store says: only the sibling's line.
        CHECK(session.pending_lines.size() == (refuse_retire ? 2u : 1u));
        CHECK(store.read().report_pending);
        held::HeldInfo hi;
        CHECK_OK(core.get(17, hi));
        CHECK(hi.record.state == held::State::exited);  // never retired before the report is in the store
    }
    table.reject = false;
    lines.reject = false;

    held::Manager cold_core;
    if (cold) {
        CHECK_OK(cold_core.open());
        CHECK_OK(cold_core.begin_app(epoch));
    } else {
        CHECK_OK(core.begin_app(epoch));
    }
    held::Manager& next_core = cold ? cold_core : core;
    AuditLog reopened(clock, &sink);
    EndedWorkTracker restored(clock, reopened, &lines);
    CHECK_OK(restored.load());
    JobManager fresh(next_core, clock, reopened, &store, nullptr, nullptr, &restored);
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.poll_all());
    EndedSessionState session;
    CHECK(restored.inspect(row.session_id, session));
    CHECK(session.pending_lines.size() == 2 && session.pending_lines[1].label == row.name &&
          session.pending_lines[1].outcome == EndedOutcome::finished_on_own);
    int exits = 0;
    for (const auto& r : reopened.entries()) {
        if (r.kind == AuditKind::job_exit && r.subject == "job-1") ++exits;
    }
    CHECK(exits == 1);
    CHECK(!store.read().report_pending);
    if (!cold) {
        held::HeldInfo hi;
        CHECK_OK(core.get(17, hi));
        CHECK(hi.record.state == held::State::retired);
    }
}

bool lost_on_adopt_after_commit() {
    bool recovered = true;
    ManualClock clock;
    MemoryAuditSink sink;
    MemoryEndedWorkStore lines;
    CutStore store;
    JobRecord row;
    row.id = 1;
    row.held_id = 17;
    row.held_token = "gone";
    row.session_id = "lost-on-adopt";
    row.name = "missing job";
    CHECK_OK(store.upsert(row));

    // Each restart keeps only durable state. Cut first before reporting, then
    // after the notice receipt but before the job can acknowledge delivery.
    for (int attempt = 0; attempt < 3; ++attempt) {
        held::Manager core;
        CHECK_OK(core.open());
        held::Epoch epoch = 0;
        CHECK_OK(core.begin_app(epoch));
        AuditLog audit(clock, &sink);
        EndedWorkTracker ended(clock, audit, &lines);
        CHECK_OK(ended.load());
        JobManager jobs(core, clock, audit, &store, nullptr, nullptr, &ended);
        store.cut_after_lost = attempt == 0;
        store.fail = attempt == 1;
        if (attempt == 0) {
            CHECK_REFUSED(jobs.adopt_swap(), Code::os);
        } else if (attempt == 1) {
            const Status s = jobs.adopt_swap();
            recovered &= s.code == Code::os;
        } else {
            CHECK_OK(jobs.adopt_swap());
            CHECK_OK(jobs.adopt_swap());
            CHECK_OK(jobs.poll_all());
        }
        const auto saved = store.read();
        CHECK(saved.state == JobState::lost && !saved.has_exit_status);
        recovered &= saved.report_pending == (attempt < 2);
        EndedSessionState session;
        if (attempt == 0) {
            CHECK(audit.entries().empty());
            CHECK(!ended.inspect(row.session_id, session));
            continue;
        }
        recovered &= ended.inspect(row.session_id, session);
        recovered &= session.pending_lines.size() == 1 && session.pending_lines[0].label == row.name &&
                     session.pending_lines[0].outcome == EndedOutcome::driver_unknown;
        if (attempt == 1) recovered &= session.job_receipts.size() == 1 && session.job_receipts[0] == "1";
        int exits = 0;
        for (const auto& r : audit.entries()) {
            if (r.kind == AuditKind::job_exit && r.subject == "job-1") {
                recovered &= r.outcome == "lost";
                ++exits;
            }
        }
        recovered &= exits == 1;
    }
    return recovered;
}

void swap_after_commit(bool same_job) {
    ManualClock clock;
    AuditLog audit(clock);
    held::Manager core;
    CHECK_OK(core.open());
    held::Epoch epoch = 0;
    CHECK_OK(core.begin_app(epoch));
    held::HeldTestAccess::reaped(core);
    held::HeldInfo info;
    CHECK_OK(core.poll(17, info));
    CutStore store;
    JobRecord saved;
    saved.id = 1;
    saved.held_id = 17;
    saved.held_token = same_job ? "fixture" : "another-job";
    saved.session_id = "pre-retire";
    saved.state = JobState::exited;
    saved.has_exit_status = true;
    saved.exit_status.code = 23;
    CHECK_OK(store.upsert(saved));
    MemoryEndedWorkStore end_store;
    EndedWorkTracker ended(clock, audit, &end_store);
    JobManager fresh(core, clock, audit, &store, nullptr, nullptr, &ended);
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.adopt_swap());
    EndedSessionState session;
    CHECK(ended.inspect(saved.session_id, session) == same_job);
    CHECK(session.pending_lines.size() == (same_job ? 1u : 0u));
    int exits = 0;
    for (const auto& r : audit.entries()) {
        if (r.kind == AuditKind::job_exit) ++exits;
    }
    CHECK(exits == (same_job ? 1 : 0));
    CHECK_OK(core.get(17, info));
    CHECK(info.record.state == (same_job ? held::State::retired : held::State::exited));
    CHECK(store.read().exit_status.code == 23);
}
}  // namespace

int main() {
    for (bool cancel : {false, true}) {
        for (bool cold : {false, true}) refused_then_restart(cancel, cold);
    }
    for (bool fail_retire : {false, true}) {
        for (bool cold : {false, true}) reporting_failure(fail_retire, cold);
    }
    CHECK(lost_on_adopt_after_commit());
    swap_after_commit(true);
    swap_after_commit(false);
    return check::finish("app_jobs_retirement");
}
