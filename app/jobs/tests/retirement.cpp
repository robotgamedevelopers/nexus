// A reaped child, two in-memory stores and a manual clock. No process or descriptor is created.
#include "check.h"
#include "jobs/jobs.h"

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

void exercise(bool cancel, bool retry_by_poll) {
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
    CHECK_OK(store.upsert(initial));
    JobManager jobs(core, clock, audit, &store);
    JobRecoveryTestAccess::attach(jobs, initial);

    store.fail = true;
    JobRecord out;
    const auto finish = [&]() { return cancel ? jobs.cancel(1, out) : jobs.poll(1, out); };
    CHECK_REFUSED(finish(), Code::os);
    CHECK(store.read().state == JobState::running);
    CHECK_OK(jobs.get(1, out));
    CHECK(out.state == JobState::running);
    held::HeldInfo info;
    CHECK_OK(core.get(17, info));
    CHECK(info.record.state == held::State::exited && info.record.exit_status.code == 23);
    CHECK(audit.entries().empty());

    store.fail = false;
    if (retry_by_poll) {
        CHECK_OK(jobs.poll_all());
    } else {
        CHECK_OK(finish());
    }
    const auto saved = store.read();
    CHECK(saved.state == (cancel ? JobState::cancelled : JobState::exited));
    CHECK(saved.has_exit_status && saved.exit_status.code == 23);
    CHECK_OK(core.get(17, info));
    CHECK(info.record.state == held::State::retired);
    CHECK(audit.entries().size() == 1);
    JobManager fresh(core, clock, audit, &store);
    CHECK_OK(fresh.adopt_swap());
    CHECK_OK(fresh.get(1, out));
    CHECK(out.state == saved.state && out.has_exit_status && out.exit_status.code == 23);
}
}  // namespace

int main() {
    exercise(false, false);
    exercise(true, false);
    exercise(true, true);
    return check::finish("app_jobs_retirement");
}
