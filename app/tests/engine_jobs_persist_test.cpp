// Verifies state.md H5 Option A: all Layer A6 jobs state (jobs_record, jobs_ended, jobs_timer,
// jobs_owned, jobs_reserve) persists in A2 Store and jobs_audit.tsv persists via FileAuditSink
// across a full UnifiedServerEngine close + reopen on the same state_dir, including a real job
// submitted through JobManager::submit() and a pre-spawn `starting` row recovered on restart.
#include "app/engine/engine.h"
#include "app/engine/jobs_store.h"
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

namespace {

std::string own_text(nexus::app::broker::McpServer& srv, const nexus::app::broker::CallerContext& c, int id,
                     const std::string& args, bool& is_err) {
    using nexus::app::broker::JsonValue;
    const std::string reply = srv.handle_json(c, "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                                                     ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_own\","
                                                     "\"arguments\":" + args + "}}");
    JsonValue doc;
    std::string why;
    is_err = true;
    if (!nexus::app::broker::parse_json(reply, doc, why)) return {};
    const JsonValue* res = doc.find("result");
    if (res == nullptr) return {};
    res->get_bool("isError", is_err);
    const JsonValue* content = res->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return {};
    std::string txt;
    content->array_val[0].get_string("text", txt);
    return txt;
}

// nexus_own through the broker bound to the engine's A6 ledger (A6OwnedWorkHost): a declaration is the durable
// ledger's, so what the engine declares itself lists too and a reload keeps it; ended-work notices list with their
// lines under the id they are then sent with, and release carries the lines; each AI sees only its own.
void own_tool_bound_to_a6_ledger() {
    namespace broker = nexus::app::broker;
    jobs::ManualClock clock{1796083200};  // 2026-12-01T00:00:00Z
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clock, &sink);
    jobs::MemoryOwnedStore owned_store;
    jobs::MemoryEndedWorkStore ended_store;
    jobs::OwnedLedger ledger(clock, audit, &owned_store);
    jobs::EndedWorkTracker ended(clock, audit, &ended_store);
    std::mutex mu;
    engine::A6OwnedWorkHost host(ledger, &ended,
                                 [](const std::string& sid, const std::string& ai) { return sid == "conv-" + ai; }, &mu);
    broker::BrokerConfig cfg;
    cfg.owned_work = &host;
    broker::McpServer srv(std::move(cfg));
    broker::CallerContext emma{"emma", "glenn", "robotgamedevelopers", false, "s1", false, {}, {}, ""};
    broker::CallerContext ada{"ada", "glenn", "robotgamedevelopers", false, "s2", false, {}, {}, ""};
    bool is_err = true;

    std::string t = own_text(srv, emma, 1, R"({"action":"declare","what":"macbook bench","until":"+90m"})", is_err);
    CHECK(!is_err && t == "Declared own-1: macbook bench. It stays on your ledger, across restarts, until you release "
                          "it (nexus_own release own-1); at 2026-12-01T01:30:00Z your next turn asks you about it.");
    // v1: a relative until within seven days, a UTC one after now.
    t = own_text(srv, emma, 2, R"({"action":"declare","what":"x","until":"+200h"})", is_err);
    CHECK(is_err && t.find("Give until as +<n>m or +<n>h") == 0);
    t = own_text(srv, emma, 3, R"({"action":"declare","what":"x","until":"2026-11-30T00:00:00Z"})", is_err);
    CHECK(is_err && t.find("Give until as +<n>m or +<n>h") == 0);

    // What the engine declares itself (a sprint card's reserve) is on the same ledger.
    jobs::OwnedEntry oe;
    CHECK(ledger.declare("emma", "sprint card c-7", "", "sprint release", oe).ok());
    jobs::OwnedLedger reloaded(clock, audit, &owned_store);
    CHECK(reloaded.load().ok() && reloaded.list("emma").size() == 2);

    CHECK(ended.start_session("conv-emma").ok());
    CHECK(ended.note_session_ended("conv-emma", {{"zsh", 102, jobs::EndedOutcome::finished_on_own, 1796140801, 0,
                                                  false, ""}}).ok());
    clock.advance(2 * 3600);
    t = own_text(srv, emma, 4, R"({"action":"list"})", is_err);
    CHECK(!is_err);
    CHECK(t.find("[nexus: your ledger]\nWhat became of your previous drivers' background work, not yet confirmed "
                 "received:\n- notice ended-work-1, conversation conv-emma:\n  - zsh (pid 102): finished on its own") == 0);
    CHECK(t.find("\nWhat you left running:\n- own-1: macbook bench (declared 2026-12-01T00:00:00Z, past its until time "
                 "2026-12-01T01:30:00Z). To stop: not given.") != std::string::npos);
    CHECK(t.find("- own-2: sprint card c-7 (declared ") != std::string::npos);

    t = own_text(srv, ada, 5, R"({"action":"list"})", is_err);
    CHECK(!is_err && t == "[nexus: your ledger]\nNothing is in flight.\nYour presence: on duty.");
    t = own_text(srv, ada, 6, R"({"action":"release","id":"ended-work-1"})", is_err);
    CHECK(is_err && t == "No notice ended-work-1 of yours waits. nexus_own list shows what does.");
    t = own_text(srv, ada, 7, R"({"action":"release","id":"own-1"})", is_err);
    CHECK(is_err && t == "No declaration own-1 of yours. nexus_own list shows what you hold.");

    t = own_text(srv, emma, 8, R"({"action":"release","id":"ended-work-1"})", is_err);
    CHECK(!is_err && t.find("Released ended-work-1, conversation conv-emma. What it said, now off your ledger:\n- zsh "
                            "(pid 102): finished on its own") == 0);
    t = own_text(srv, emma, 9, R"({"action":"release","id":"own-1"})", is_err);
    CHECK(!is_err && t == "Released own-1: macbook bench.");
    std::uint64_t nid = 0;
    std::string block;
    bool has = true;
    CHECK(ended.write_notice("conv-emma", nid, block, has).ok() && !has);
    CHECK(ledger.list("emma").size() == 1);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--child-sleep") == 0) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }

    own_tool_bound_to_a6_ledger();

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
        sp.argv = {self, "--child-sleep"};
        sp.inherit_environment = false;
        sp.environment = {"NEXUS_CORE_HELD=tok-orphan"};
        CHECK(platform::Process::spawn(sp, orphan_proc).ok());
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
        const auto wait_st = orphan_proc.wait(orphan_ex);
        CHECK(!wait_st.ok() || orphan_ex.signaled);
#if !defined(_WIN32)
        CHECK(::kill(static_cast<pid_t>(orphan_pid), 0) != 0 && errno == ESRCH);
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
