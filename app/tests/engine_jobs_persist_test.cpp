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
#if !defined(_WIN32)
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace engine = nexus::app::engine;
namespace jobs = nexus::app::jobs;
namespace platform = nexus::core::platform;

// The longest the test waits for a child to say it started, or for a killed one to end. A bound, never a pause: each
// wait returns the moment the child's end of the connection speaks or closes.
constexpr int kChildBoundMs = 10000;

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--child-sleep") == 0) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--child-ready-sleep") == 0) {
        // Says "ready" from its own code, so its parent knows it is past execve, then sleeps as --child-sleep does.
        std::fputs("ready\n", stdout);
        std::fflush(stdout);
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
    struct TestWallEnforcer final : public jobs::WallEnforcer {
        jobs::Status wrap(const jobs::WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
            if (spec.profile_id.empty()) return jobs::Status{nexus::core::platform::Code::invalid, 0, "empty"};
#if !defined(_WIN32)
            std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_WALL_PROFILE=" + spec.profile_id};
            wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
            req.argv = std::move(wrapped);
#endif
            return jobs::Status{};
        }
    } test_wall;
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        cfg.jobs_wall = &test_wall;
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

    // 5c & 7. Red-first (b) orphan child termination & (c) ended-work notice delivery to submitting AI ("alpha"):
    std::uint64_t alpha_sid = 0;
    std::uint64_t alpha_job_id = 0;
    std::uint64_t unrelated_job_id = 0;
    platform::Process orphan_proc;
    platform::Handle orphan_out;  // the test's end of the orphan's standard output (POSIX)
    std::int64_t orphan_pid = 0;
    platform::Process unrelated_proc;
    std::int64_t unrelated_pid = 0;
    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        engine::UnifiedServerEngine eng_a(cfg);
        CHECK(eng_a.open().ok());
        CHECK(eng_a.bus().add_ai("alpha").ok);
        CHECK(eng_a.bus().open_session("alpha", alpha_sid, "main", "local", true).ok);
        CHECK(alpha_sid > 0);

        // Spawn a real live child outside held_mgr_ with NEXUS_CORE_HELD=<token> (simulating hard crash!).
        platform::SpawnOptions sp;
        sp.inherit_environment = false;
        sp.environment = {"NEXUS_CORE_HELD=tok-orphan"};
#if defined(_WIN32)
        sp.argv = {self, "--child-sleep"};
        CHECK(platform::Process::spawn(sp, orphan_proc).ok());
#else
        // The orphan says "ready" before boot 2 opens. Process::spawn returns when execve closes its report
        // descriptor, which on Linux is before the new image's environment block exists: until then
        // /proc/<pid>/environ reads as zero bytes, restart recovery cannot verify the token and (rightly) leaves the
        // process alive, and this test would fail on a child that was merely still starting.
        sp.argv = {self, "--child-ready-sleep"};
        platform::Handle orphan_child_end;
        CHECK(platform::local_pair(orphan_out, orphan_child_end).ok());
        sp.handles.push_back({1, orphan_child_end.get()});
        CHECK(platform::Process::spawn(sp, orphan_proc).ok());
        orphan_child_end.reset();  // the orphan's copy is the only one: when it ends, orphan_out reads end of file
        std::string ready_line;
        char rc = 0;
        std::size_t rgot = 0;
        while (ready_line.size() < 16 && platform::read_some_timeout(orphan_out, &rc, 1, kChildBoundMs, rgot).ok() &&
               rgot == 1 && rc != '\n') {
            ready_line += rc;
        }
        CHECK(ready_line == "ready");
#endif
        orphan_pid = orphan_proc.pid();
        CHECK(orphan_pid > 1);

        // Record it in A2JobStore with verified OS start time + pgid.
        engine::A2JobStore js(eng_a.store());
        jobs::JobRecord rec;
        rec.id = saved_starting_id + 10;
        rec.held_id = 777;
        rec.held_token = "tok-orphan";
        rec.pid = orphan_pid;
        CHECK(jobs::read_process_start_time(orphan_pid, rec.proc_start_time));
        CHECK(rec.proc_start_time != 0);
        (void)jobs::read_process_pgid(orphan_pid, rec.pgid);
        rec.started_unix = 1796000090;
        rec.principal = "alpha";
        rec.name = "orphan-worker";
        rec.session_id = "alpha";
        rec.wall.profile_id = "sandbox-default";
        rec.state = jobs::JobState::starting;
        CHECK(js.upsert(rec).ok());
        alpha_job_id = rec.id;

        // Also spawn an UNRELATED process (no NEXUS_CORE_HELD token, mismatched proc_start_time)
        // to prove restart recovery NEVER kills a reused/unrelated PID.
        platform::SpawnOptions usp;
        usp.argv = {self, "--child-sleep"};
        CHECK(platform::Process::spawn(usp, unrelated_proc).ok());
        unrelated_pid = unrelated_proc.pid();
        CHECK(unrelated_pid > 1);
        jobs::JobRecord urec;
        urec.id = saved_starting_id + 11;
        urec.held_id = 778;
        urec.held_token = "tok-other";
        urec.pid = unrelated_pid;
        urec.proc_start_time = 123456789ULL;
        urec.pgid = unrelated_pid;
        urec.started_unix = 1796000091;
        urec.principal = "alpha";
        urec.name = "reused-pid-worker";
        urec.session_id = "alpha";
        urec.wall.profile_id = "sandbox-default";
        urec.state = jobs::JobState::starting;
        CHECK(js.save_next_id(urec.id + 1).ok());
        CHECK(js.upsert(urec).ok());
        unrelated_job_id = urec.id;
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

        // (b) Orphan child was terminated on restart recovery (zero orphans left alive!)
        jobs::JobRecord got_orphan;
        CHECK(eng2.job_manager().get(alpha_job_id, got_orphan).ok());
        CHECK(got_orphan.state == jobs::JobState::lost);
        // terminate_orphan_job() kills and reaps the verified orphan inside eng2.open(); verify it is dead.
        platform::ExitStatus orphan_ex{};
#if defined(_WIN32)
        const auto wait_st = orphan_proc.wait(orphan_ex);  // bounded: the child ends by itself after 10 s
        CHECK(!wait_st.ok() || orphan_ex.signaled);
#else
        // Bounded: end of file on the orphan's standard output (its death closes it), then a poll for the exit,
        // bounded in iterations. One still alive is killed with its group and is a failed check, never a long wait.
        bool orphan_ended = false, reaped_by_recovery = false;
        char ec = 0;
        std::size_t egot = 0;
        if (platform::read_some_timeout(orphan_out, &ec, 1, kChildBoundMs, egot).ok() && egot == 0) {
            for (int i = 0; i < 1000000 && !orphan_ended && !reaped_by_recovery; ++i) {
                if (!orphan_proc.poll(orphan_ended, orphan_ex).ok()) reaped_by_recovery = true;
                else if (!orphan_ended) std::this_thread::yield();
            }
        }
        const bool orphan_gone = orphan_ended || reaped_by_recovery;
        if (!orphan_gone) {
            (void)orphan_proc.kill_group();
            platform::ExitStatus ignored{};
            (void)orphan_proc.wait(ignored);  // bounded: its group was just killed
        }
        check::report(orphan_gone, "restart recovery terminated the verified orphan", __FILE__, __LINE__,
                      "the orphan was still alive after eng2.open(); the test killed it");
        CHECK(!orphan_gone || reaped_by_recovery || orphan_ex.signaled);
        CHECK(!orphan_gone || (::kill(static_cast<pid_t>(orphan_pid), 0) != 0 && errno == ESRCH));
#endif
        // Unrelated process with mismatched start time / no token MUST SURVIVE eng2.open() untouched!
        jobs::JobRecord got_unrelated;
        CHECK(eng2.job_manager().get(unrelated_job_id, got_unrelated).ok());
        CHECK(got_unrelated.state == jobs::JobState::lost);
#if !defined(_WIN32)
        CHECK(::kill(static_cast<pid_t>(unrelated_pid), 0) == 0);
#endif
        (void)unrelated_proc.kill_group();
        platform::ExitStatus uex{};
        (void)unrelated_proc.wait(uex);

        // (c) Submitting AI ("alpha") actually received the ended-work notice on BusEngine!
        const auto alpha_msgs = eng2.bus().messages_for_session(alpha_sid);
        bool saw_ended_notice = false;
        for (const auto& m : alpha_msgs) {
            if (m.subject.find("ended-work") != std::string::npos &&
                m.body.find("orphan-worker") != std::string::npos) {
                saw_ended_notice = true;
            }
        }
        CHECK(saw_ended_notice);
    }

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_jobs_persist_test");
}
