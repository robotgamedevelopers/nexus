// A reaped child, two in-memory stores and a manual clock. No process or descriptor is created.
#include "check.h"
#include "jobs/jobs.h"

#include <cstdio>
#include <fstream>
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

void exercise(bool cancel, bool retry_by_poll, std::ofstream* trace = nullptr, bool reverse = false, bool duplicate = false) {
    ManualClock clock;
    AuditLog audit(clock);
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
    JobManager jobs(core, clock, audit, &store, nullptr, nullptr, &ended);
    JobRecoveryTestAccess::attach(jobs, initial);

    store.fail = true;
    JobRecord out;
    const auto finish = [&]() { return cancel ? jobs.cancel(1, out) : jobs.poll(1, out); };
    CHECK_REFUSED(finish(), Code::os);
    auto observe = [&](bool last) {
        const auto row = store.read();
        held::HeldInfo snapshot;
        CHECK_OK(core.get(17, snapshot));
        const bool retained = snapshot.record.state == held::State::exited &&
                              snapshot.record.has_exit_status && snapshot.record.exit_status.code == 23;
        const bool committed = row.has_exit_status && row.exit_status.code == 23 &&
                               row.state == (cancel ? JobState::cancelled : JobState::exited);
        EndedSessionState session;
        CHECK(ended.inspect(initial.session_id, session));
        *trace << "  [notices |-> " << session.pending_lines.size() << ", retained |-> " << (retained ? "TRUE" : "FALSE")
               << ", committed |-> " << (committed ? "TRUE" : "FALSE") << (last ? "]\n" : "],\n");
    };
    if (trace) {
        // Recreate the original order at the failed write boundary with the actual held manager.
        if (reverse) CHECK_OK(core.retire(17));
        observe(false);
        if (!reverse) {
            store.fail = false;
            CHECK_OK(jobs.poll_all());
            if (duplicate) CHECK_OK(ended.note_session_ended(initial.session_id, {EndedWorkLine{}}));
            CHECK_OK(jobs.adopt_swap());
        }
        observe(cancel);
        return;
    }
    CHECK(store.read().state == JobState::running);
    CHECK_OK(jobs.get(1, out));
    CHECK(out.state == JobState::running);
    held::HeldInfo info;
    CHECK_OK(core.get(17, info));
    CHECK(info.record.state == held::State::exited && info.record.exit_status.code == 23);
    CHECK(audit.entries().empty());
    // The previous engine can no longer report an exit if the core has discarded it.
    CHECK_OK(core.adopt({17, initial.held_token, initial.pid}, info));
    CHECK(info.record.has_exit_status && info.record.exit_status.code == 23);
    clock.advance(10);

    store.fail = false;
    if (retry_by_poll) {
        CHECK_OK(jobs.poll_all());
    } else {
        CHECK_OK(finish());
    }
    const auto saved = store.read();
    CHECK(saved.state == (cancel ? JobState::cancelled : JobState::exited));
    CHECK(saved.has_exit_status && saved.exit_status.code == 23);
    CHECK(saved.ended_unix == clock.now_seconds() - 10);
    CHECK_OK(core.get(17, info));
    CHECK(info.record.state == held::State::retired);
    CHECK(audit.entries().size() == 1);
    EndedWorkTracker restored(clock, audit, &end_store);
    CHECK_OK(restored.load());
    JobManager fresh(core, clock, audit, &store, nullptr, nullptr, &restored);
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.poll_all());
    EndedSessionState session;
    CHECK(restored.inspect(initial.session_id, session));
    CHECK(!session.live && session.pending_lines.size() == 1);
    CHECK(session.pending_lines.size() == 1 && session.pending_lines[0].outcome ==
          (cancel ? EndedOutcome::ended : EndedOutcome::finished_on_own));
    CHECK_OK(fresh.get(1, out));
    CHECK(out.state == saved.state && out.has_exit_status && out.exit_status.code == 23);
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

void reporting_failure(bool refuse_retire, bool restart, std::ofstream* trace = nullptr, bool drop = false) {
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
    JobManager jobs(core, clock, audit, &store, nullptr, nullptr, &ended);
    JobRecoveryTestAccess::attach(jobs, row);
    JobRecord out;
    CHECK_REFUSED(jobs.poll(1, out), Code::os);
    CHECK(out.state == JobState::exited && out.exit_status.code == 23);
    EndedSessionState session;
    CHECK(ended.inspect(row.session_id, session));
    if (!refuse_retire) CHECK(session.pending_lines.size() == 1);
    CHECK(store.read().report_pending);
    // Recreate the missing durable obligation at exactly the failed-notice cut.
    if (drop && !refuse_retire && restart) {
        auto interrupted = store.read();
        interrupted.report_pending = false;
        CHECK_OK(store.upsert(interrupted));
    }
    table.reject = false;
    lines.reject = false;
    if (!restart) {
        CHECK_OK(jobs.poll_all());
        CHECK_OK(jobs.poll_all());
        held::HeldInfo hi;
        CHECK_OK(core.get(17, hi));
        CHECK(hi.record.state == held::State::retired);
    }
    // A fresh core has no held entries, but the job store and the notice store survive.
    held::Manager cold;
    CHECK_OK(cold.open());
    CHECK_OK(cold.begin_app(epoch));
    AuditLog reopened(clock, &sink);
    EndedWorkTracker restored(clock, reopened, &lines);
    CHECK_OK(restored.load());
    JobManager fresh(cold, clock, reopened, &store, nullptr, nullptr, &restored);
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.poll_all());
    CHECK(restored.inspect(row.session_id, session));
    const bool delivered = session.pending_lines.size() == 2 && session.pending_lines[1].label == row.name &&
                           session.pending_lines[1].outcome == EndedOutcome::finished_on_own;
    int exits = 0;
    for (const auto& r : reopened.entries()) {
        if (r.kind == AuditKind::job_exit && r.subject == "job-1") ++exits;
    }
    const bool pending = store.read().report_pending;
    if (trace) {
        *trace << "  [delivered |-> " << (delivered ? "TRUE" : "FALSE") << ", audits |-> " << exits
               << ", pending |-> " << (pending ? "TRUE" : "FALSE") << (restart && refuse_retire ? "]\n" : "],\n");
    } else {
        CHECK(delivered);
        CHECK(exits == 1);
        CHECK(!pending);
    }
}

bool lost_on_adopt_after_commit(bool drop) {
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
            if (drop) {
                auto interrupted = saved;
                interrupted.report_pending = false;
                store.cut_after_lost = false;
                CHECK_OK(store.upsert(interrupted));
            }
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

int main(int argc, char** argv) {
    if (argc != 1) {
        const bool reverse = argc == 5 && std::string(argv[4]) == "--faulty-early";
        const bool duplicate = argc == 5 && std::string(argv[4]) == "--faulty-duplicate";
        const bool drop = argc == 5 && std::string(argv[4]) == "--faulty-drop";
        const bool lost = argc == 5 && std::string(argv[4]) == "--faulty-lost";
        if (argc != 4 && !reverse && !duplicate && !drop && !lost) return 2;
        std::ofstream trace(argv[3]);
        trace << "---- MODULE JobRetirementData ----\nObserved == <<\n";
        exercise(false, false, &trace, reverse, duplicate);
        exercise(true, true, &trace, reverse, duplicate);
        trace << ">>\nRecovered == <<\n";
        for (bool fail_retire : {false, true}) {
            for (bool reopen : {false, true}) reporting_failure(fail_retire, reopen, &trace, drop);
        }
        trace << ">>\nLostRecovered == " << (lost_on_adopt_after_commit(lost) ? "TRUE" : "FALSE") << "\n====\n";
        trace.close();
        CHECK(trace.good());
        std::printf("records 4\n");
        return check::finish("app_jobs_retirement_trace");
    }
    for (bool fail_retire : {false, true}) {
        for (bool reopen : {false, true}) reporting_failure(fail_retire, reopen);
    }
    CHECK(lost_on_adopt_after_commit(false));
    swap_after_commit(true);
    swap_after_commit(false);
    exercise(false, false);
    exercise(true, false);
    exercise(true, true);
    return check::finish("app_jobs_retirement");
}
