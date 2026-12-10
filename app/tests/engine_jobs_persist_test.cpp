// Verifies state.md H5 Option A: all Layer A6 jobs state (jobs_record, jobs_ended, jobs_timer,
// jobs_owned, jobs_reserve) persists in A2 Store and jobs_audit.tsv persists via FileAuditSink
// across a full UnifiedServerEngine close + reopen on the same state_dir, including a real job
// submitted through JobManager::submit() and a pre-spawn `starting` row recovered on restart.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace engine = nexus::app::engine;
namespace jobs = nexus::app::jobs;
namespace platform = nexus::core::platform;

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--child-sleep") == 0) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }

    std::string self;
    CHECK(platform::self_path(self).ok());

    const std::string dir = "jobs-persist-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());

    std::uint64_t saved_job_id = 0;
    std::uint64_t saved_starting_id = 0;
    std::uint64_t saved_timer_id = 0;
    std::string saved_own_id;
    std::string saved_lease_token;
    std::uint64_t audit_count_before = 0;

    // --- Boot 1: write all 6 persisted state categories through live production APIs ---
    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        // 1. OwnedLedger (A2 kind: jobs_owned)
        jobs::OwnedEntry oe;
        CHECK(eng.owned_ledger().declare("emma", "persist-check", "+1h", "stop it", oe).ok());
        CHECK(!oe.id.empty());
        saved_own_id = oe.id;

        // 2. ReservePool (A2 kind: jobs_reserve)
        jobs::ReserveRequest acq_req;
        acq_req.action = "acquire";
        acq_req.owner = "emma";
        acq_req.principal = "emma";
        acq_req.slots = 1;
        acq_req.has_slots = true;
        acq_req.minutes = 30;
        acq_req.has_minutes = true;
        jobs::ReserveReply acq_rep;
        CHECK(eng.reserve_pool().execute(acq_req, acq_rep).ok());
        CHECK(acq_rep.state == "held");
        CHECK(!acq_rep.your_lease.token.empty());
        saved_lease_token = acq_rep.your_lease.token;

        // 3. TimerWheel (A2 kind: jobs_timer)
        jobs::TimerSpec tspec;
        tspec.owner = "emma";
        tspec.key = "nightly-check";
        tspec.target = "emma";
        tspec.message = "wake up";
        tspec.in_seconds = 600;
        jobs::TimerEntry te;
        CHECK(eng.timer_wheel().post(tspec, te).ok());
        CHECK(te.id >= 1);
        saved_timer_id = te.id;

        // 4. EndedWorkTracker (A2 kind: jobs_ended)
        CHECK(eng.ended_work().start_session("sess-persist").ok());
        jobs::EndedWorkLine line;
        line.label = "worker-a";
        line.pid = 4242;
        line.outcome = jobs::EndedOutcome::finished_on_own;
        line.at_unix = 1796000100;
        line.detail = "exited 0";
        CHECK(eng.ended_work().note_session_ended("sess-persist", {line}).ok());

        // 5a. JobManager (A2 kind: jobs_record) — REAL JobManager::submit() spawning a live child!
        jobs::JobSpec jspec;
        jspec.principal = "emma";
        jspec.name = "real-submit-job";
        jspec.session_id = "sess-job";
        jspec.argv = {self, "--child-sleep"};
        jspec.wall.profile_id = "sandbox-default";
        jobs::JobRecord submitted;
        CHECK(eng.job_manager().submit(jspec, submitted).ok());
        CHECK(submitted.id >= 1);
        CHECK(submitted.state == jobs::JobState::running);
        CHECK(submitted.pid > 0 && submitted.held_id > 0);
        saved_job_id = submitted.id;

        // 5b. Simulated crash right after write-row-first (`JobState::starting`) before spawn:
        {
            engine::A2JobStore js(eng.store());
            jobs::JobRecord starting_rec;
            starting_rec.id = saved_job_id + 50;
            starting_rec.started_unix = 1796000050;
            starting_rec.principal = "emma";
            starting_rec.name = "crashed-starting-job";
            starting_rec.session_id = "sess-starting";
            starting_rec.wall.profile_id = "sandbox-default";
            starting_rec.state = jobs::JobState::starting;
            CHECK(js.save_next_id(starting_rec.id + 1).ok());
            CHECK(js.upsert(starting_rec).ok());
            saved_starting_id = starting_rec.id;
        }

        // 6. AuditLog / FileAuditSink (jobs_audit.tsv)
        CHECK(eng.jobs_audit().record(jobs::AuditKind::engine_restart, "engine", "boot1", "ok", "pre-restart").ok());
        audit_count_before = eng.jobs_audit().count();
        CHECK(audit_count_before >= 4);
    }

    // --- Boot 2: fresh UnifiedServerEngine on same state_dir; assert ALL 6 survive ---
    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        engine::UnifiedServerEngine eng2(cfg);
        CHECK(eng2.open().ok());

        // 1. OwnedLedger survived + next_id monotonic
        const auto owned = eng2.owned_ledger().list("emma");
        CHECK(owned.size() == 1);
        CHECK(owned[0].id == saved_own_id);
        CHECK(owned[0].owner == "emma");
        CHECK(owned[0].what == "persist-check");
        CHECK(owned[0].how_to_stop == "stop it");
        jobs::OwnedEntry oe2;
        CHECK(eng2.owned_ledger().declare("emma", "second-item", "+1h", "stop 2", oe2).ok());
        CHECK(oe2.id != saved_own_id);

        // 2. ReservePool capacity + active lease survived
        CHECK(eng2.reserve_pool().capacity() == 1);
        const auto leases = eng2.reserve_pool().active_leases();
        CHECK(leases.size() == 1);
        CHECK(leases[0].owner == "emma");
        CHECK(leases[0].token == saved_lease_token);
        CHECK(leases[0].slots == 1);

        // 3. TimerWheel timer survived
        const auto timers = eng2.timer_wheel().list("emma");
        CHECK(timers.size() == 1);
        CHECK(timers[0].id == saved_timer_id);
        CHECK(timers[0].key == "nightly-check");
        CHECK(timers[0].message == "wake up");

        // 4. EndedWorkTracker survived
        jobs::EndedSessionState est;
        CHECK(eng2.ended_work().inspect("sess-persist", est));
        CHECK(est.session_id == "sess-persist");
        CHECK(est.pending_lines.size() == 1);
        CHECK(est.pending_lines[0].label == "worker-a");
        CHECK(est.pending_lines[0].pid == 4242);

        // 5a. Real submitted job survived adopt_swap() (marked lost since held_mgr_ shut down, never auto-restarted)
        jobs::JobRecord got_job;
        CHECK(eng2.job_manager().get(saved_job_id, got_job).ok());
        CHECK(got_job.id == saved_job_id);
        CHECK(got_job.name == "real-submit-job");
        CHECK(got_job.principal == "emma");
        CHECK(got_job.state == jobs::JobState::lost);

        // 5b. Pre-spawn `starting` row recovered cleanly into JobState::lost
        jobs::JobRecord got_starting;
        CHECK(eng2.job_manager().get(saved_starting_id, got_starting).ok());
        CHECK(got_starting.name == "crashed-starting-job");
        CHECK(got_starting.state == jobs::JobState::lost);

        // 6. AuditLog / FileAuditSink survived with monotonic seq
        const auto entries = eng2.jobs_audit().entries();
        CHECK(entries.size() >= audit_count_before);
        CHECK(eng2.jobs_audit().count() >= audit_count_before);
        const std::uint64_t seq_before_new = eng2.jobs_audit().count();
        CHECK(eng2.jobs_audit().record(jobs::AuditKind::engine_restart, "engine", "boot2", "ok", "post-restart").ok());
        CHECK(eng2.jobs_audit().count() == seq_before_new + 1);
    }

    (void)platform::remove_tree(dir);
    return 0;
}
