// Row 1.19, jobs part 2, expected to fail until the sweep is wired to nexus_ssh's own runs (ssh_job_sweep.h): its asks
// reach a machine through the broker's walled run (walled_machine_runner()). v1.0.80 asks each job's machine with a
// wait of no seconds through the same path as the AI's own nexus_ssh wait (broker_tools.py job_state, :1689-1704).
//
// The rig is checked first (a sweeper, the coordinator and a fake runner release a job that exited); any failure of
// the rig prints FAILED lines and nothing that matches the expected line. The one expected failure point prints
// "SSH_JOB_SWEEP walled_runner V1-NOT-MET" and exits there (app/tests/CMakeLists.txt: PASS_REGULAR_EXPRESSION).
#include "app/broker/ssh_job.h"
#include "app/broker/ssh_job_sweep.h"
#include "tests/check.h"

#include <cstdio>
#include <memory>
#include <string>

using namespace nexus::app;
using namespace nexus::app::broker::ssh_job;

namespace {

const std::string kJob = "00000000000000c1";

class ExitedRunner : public MachineRunner {
public:
    int calls = 0;
    MachineReply run(const std::string&, const std::string&, const std::string&, std::int64_t,
                     const std::atomic<bool>&) override {
        ++calls;
        return {0, "nexus-job-exit " + kJob + " 0 0\n"};
    }
};

// One sweep of one declaration through `runner`; whether it came off the ledger.
bool sweep_releases(const std::shared_ptr<MachineRunner>& runner) {
    jobs::ManualClock clock;
    jobs::AuditLog audit{clock};
    jobs::OwnedLedger ledger{clock, audit};
    jobs::OwnedEntry e;
    if (!ledger.note_ssh_job_started("emma", "bench", kJob, "true", e).ok()) return false;
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const engine::AsyncConnectionTag conn = coord.open_connection(9);
    SweepAsker asker(coord, conn, "emma", runner, [] { return std::uint64_t{1000}; });
    JobSweeper sweeper(ledger, "emma", asker.fn());
    asker.bind(&sweeper);
    sweeper.kick(1);
    for (int guard = 0; guard < 8 && coord.run_next_manual_work(); ++guard) coord.drain_completions();
    coord.drain_completions();
    const bool released = ledger.list("emma").empty();
    coord.shutdown();
    return released;
}

}  // namespace

int main() {
    auto fake = std::make_shared<ExitedRunner>();
    CHECK(sweep_releases(fake));
    CHECK(fake->calls == 1);
    if (check::failures() != 0) return check::finish("app_broker_ssh_job_sweep_walled_test");

    const std::shared_ptr<MachineRunner> walled = walled_machine_runner();
    if (!walled) {
        std::printf("SSH_JOB_SWEEP walled_runner V1-NOT-MET\n");
        return 1;
    }
    // With the walled runner: a wait of no seconds on a job no machine has, on a machine name that cannot resolve,
    // comes back as no answer (the declaration held), inside the coordinator's deadline.
    jobs::ManualClock clock;
    jobs::AuditLog audit{clock};
    jobs::OwnedLedger ledger{clock, audit};
    jobs::OwnedEntry e;
    CHECK_OK(ledger.note_ssh_job_started("emma", "nexus-sweep-test.invalid", kJob, "true", e));
    engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
    CHECK_OK(coord.open_wakeup());
    const engine::AsyncConnectionTag conn = coord.open_connection(10);
    SweepAsker asker(coord, conn, "emma", walled, [] { return std::uint64_t{1000}; });
    JobSweeper sweeper(ledger, "emma", asker.fn());
    asker.bind(&sweeper);
    sweeper.kick(1);
    for (int i = 0; i < 1200 && sweeper.phase() == SweepPhase::asking; ++i) {
        coord.wait_for_wakeup(100);
        coord.drain_completions();
    }
    CHECK(sweeper.phase() == SweepPhase::waiting);
    CHECK(ledger.list("emma").size() == 1);
    coord.shutdown();
    return check::finish("app_broker_ssh_job_sweep_walled_test");
}
