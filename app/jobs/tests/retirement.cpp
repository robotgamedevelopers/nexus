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
    Status upsert(const JobRecord& row) override {
        if (fail) return Status{Code::os, 0, "interrupted terminal save"};
        return MemoryJobStore::upsert(row);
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
        if (argc != 4 && !reverse && !duplicate) return 2;
        std::ofstream trace(argv[3]);
        trace << "---- MODULE JobRetirementData ----\nObserved == <<\n";
        exercise(false, false, &trace, reverse, duplicate);
        exercise(true, true, &trace, reverse, duplicate);
        trace << ">>\n====\n";
        trace.close();
        CHECK(trace.good());
        std::printf("records 4\n");
        return check::finish("app_jobs_retirement_trace");
    }
    swap_after_commit(true);
    swap_after_commit(false);
    exercise(false, false);
    exercise(true, false);
    exercise(true, true);
    return check::finish("app_jobs_retirement");
}
