// Tests of engine layer A6 (app/jobs): walled held jobs, cross-swap adoption & log ring/file capture,
// ended-work 3-step durable notices & updates, deterministic timers (5m..30d, key replace, no mid-turn,
// coalesced missed ticks), owned-work ledger & ssh job hooks, host reserve pool (capacity, exclusive,
// expiry, noSlot=75, reserve.set capability), O_NOFOLLOW POSIX housekeeping + mdworker + BUG-10 PID start
// verification, and unified append-only audit log. Zero sleep calls.
#include <algorithm>
#include <cerrno>
#if !defined(_WIN32)
#include <signal.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <limits>
#include <vector>

#include "check.h"
#include "children.h"
#include "jobs/jobs.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::ExitStatus;
using nexus::core::platform::Handle;
using nexus::core::platform::Status;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self;

class PolicyCaps final : public CapabilityChecker {
public:
    std::set<std::pair<std::string, std::string>> grants;
    bool granted(const std::string& principal, const std::string& capability) const override {
        return grants.count({principal, capability}) > 0;
    }
};

class TagWallEnforcer final : public WallEnforcer {
public:
    int calls = 0;
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        ++calls;
        if (spec.profile_id == "deny-me") {
            return Status{Code::invalid, 0, "wall refused profile deny-me"};
        }
        req.environment.push_back("NEXUS_TEST_WALL_PROFILE=" + spec.profile_id);
#if !defined(_WIN32)
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_WALL_MARKER=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
#else
        std::vector<std::string> wrapped = {self, "wall-wrap"};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
#endif
        return Status{};
    }
};

#if !defined(_WIN32)
// A wall like PlatformWallEnforcer on Linux: it appends a fourth channel, "wall-plan", whose held copy and child copy
// share one open file description (here a pipe holding the plan), at child fd 3.
class PlanChannelWall final : public WallEnforcer {
public:
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_WALL_MARKER=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
        int p[2] = {-1, -1};
        if (::pipe(p) != 0) return Status{Code::os, errno, "pipe"};
        const char plan[] = "PLAN-BYTES-42\n";
        const bool wrote = ::write(p[1], plan, sizeof plan - 1) == static_cast<ssize_t>(sizeof plan - 1);
        ::close(p[1]);
        const int held_copy = ::fcntl(p[0], F_DUPFD_CLOEXEC, 3);
        (void)::fcntl(p[0], F_SETFD, FD_CLOEXEC);
        if (!wrote || held_copy < 0) {
            ::close(p[0]);
            if (held_copy >= 0) ::close(held_copy);
            return Status{Code::os, errno, "plan pipe"};
        }
        req.channels.push_back({{3}, std::string(kWallPlanChannel), Handle(held_copy), Handle(p[0])});
        return Status{};
    }
};

int open_descriptors() {
    int n = 0;
    for (int fd = 0; fd < 1024; ++fd) n += ::fcntl(fd, F_GETFD) >= 0 ? 1 : 0;
    return n;
}
#endif

std::string read_line_h(const Handle& h) {
    std::string out;
    char c = 0;
    std::size_t got = 0;
    while (nexus::core::platform::read_some(h, &c, 1, got).ok() && got == 1 && c != '\n') {
        if (c != '\r') out += c;
    }
    return out;
}

int run_jobs_helper(int argc, char** argv) {
    if (argc < 2) return -1;
    const std::string mode = argv[1];
    if (mode == "job-secret-leak") {
        std::printf("auth=Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJmYWtlIn0.fakesig1234567890\n");
        std::printf("-----BEGIN PRIVATE KEY-----\nMIIFAKEKEYBODYLINE1234567890\n-----END PRIVATE KEY-----\n");
        std::printf("clean-trailer-flushed");
        std::fflush(stdout);
        return 0;
    }
    if (mode == "wall-wrap" && argc >= 3) {
        nexus::core::platform::SpawnOptions so;
        for (int i = 2; i < argc; ++i) so.argv.push_back(argv[i]);
        so.inherit_environment = true;
        for (int fd : {0, 1, 2}) {
            auto h = nexus::core::platform::standard_handle(fd);
            if (h != nexus::core::platform::invalid_handle) so.handles.push_back({fd, h});
        }
        nexus::core::platform::Process proc;
        if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
        ExitStatus es;
        if (!proc.wait(es).ok()) return 126;
        return es.signaled ? 125 : es.code;
    }
#if !defined(_WIN32)
    if (mode == "job-read-plan") {
        // Waits for "go" on stdin, so the test drains this job first, then reads its plan from fd 3 to EOF: exit 0
        // only if the plan arrived whole (nothing read it before this child).
        std::string go;
        char c = 0;
        while (::read(0, &c, 1) == 1 && c != '\n') go += c;
        std::string plan;
        char buf[256];
        for (;;) {
            const ssize_t n = ::read(3, buf, sizeof buf);
            if (n <= 0) break;
            plan.append(buf, static_cast<std::size_t>(n));
        }
        std::printf("go=%s plan=%s", go.c_str(), plan.c_str());
        std::fflush(stdout);
        return plan == "PLAN-BYTES-42\n" ? 0 : 3;
    }
#endif
    if (mode == "job-big-stdout") {
        const std::string chunk(1024, 'A');
        for (int i = 0; i < 128; ++i) {
            (void)std::fwrite(chunk.data(), 1, chunk.size(), stdout);
        }
        std::fflush(stdout);
        return 0;
    }
    if (mode == "job-echo") {
        std::setvbuf(stdin, nullptr, _IONBF, 0);
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        char buf[256];
        while (std::fgets(buf, sizeof buf, stdin) != nullptr) {
            if (std::strcmp(buf, "quit\n") == 0) break;
            std::fputs(buf, stdout);
            std::fflush(stdout);
        }
        return 0;
    }
    if (mode == "job-noise") {
        std::fputs("out-alpha\n", stdout);
        std::fputs("err-beta\n", stderr);
        std::fflush(stdout);
        std::fflush(stderr);
        if (argc > 2) {
            Handle c;
            if (nexus::core::platform::connect_local(argv[2], c).ok()) c.reset();
        }
        return 7;
    }
    return -1;
}

void audit_append_and_file_persistence() {
    phase("audit_append_and_file_persistence");
    ManualClock clock{1700000100};
    const std::string log_path = "work/audit.log";
    FileAuditSink sink(log_path);
    AuditLog audit(clock, &sink);

    CHECK_OK(audit.record(AuditKind::job_spawn, "emma", "job-1", "ok", "wall=dev"));
    clock.advance(5);
    CHECK_OK(audit.record(AuditKind::reserve_acquire, "emma", "tok-1", "ok", "slots=2"));
    CHECK(audit.count() == 2);
    const auto recs = audit.entries();
    CHECK(recs.size() == 2 && recs[0].seq == 1 && recs[1].seq == 2 && recs[1].timestamp == 1700000105);

    // Monotonic check: sink refuses non-monotonic sequence regression.
    AuditRecord bad{2, 1700000106, AuditKind::job_exit, "emma", "job-1", "ok", ""};
    CHECK_REFUSED(sink.append(bad), Code::invalid);

    std::ifstream in(log_path);
    std::string line1, line2;
    CHECK(static_cast<bool>(std::getline(in, line1)));
    CHECK(static_cast<bool>(std::getline(in, line2)));
    CHECK(line1.find("job_spawn") != std::string::npos && line2.find("reserve_acquire") != std::string::npos);
}

void walled_job_runner_and_swap_adoption() {
    phase("walled_job_runner_and_swap_adoption");
    ManualClock clock{1700000200};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PolicyCaps caps;
    caps.grants.insert({"admin-seat", "jobs.unwalled"});
    TagWallEnforcer wall;
    MemoryJobStore job_store;
    MemoryEndedWorkStore ended_store;
    EndedWorkTracker ended(clock, audit, &ended_store);

    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep1 = 0;
    CHECK_OK(held.begin_app(ep1));

    std::int64_t orig_j1_pid = 0;
    {
        JobManager mgr(held, clock, audit, &job_store, &caps, &wall, &ended);
        CHECK_OK(ended.start_session("sess-unadopted-crash"));

        // Unwalled non-admin job MUST refuse before spawning and emit capability_refused audit.
        JobSpec bad;
        bad.principal = "worker-ai";
        bad.name = "unwalled";
        bad.argv = {self, "child", "exit", "0"};
        JobRecord bad_out;
        CHECK_REFUSED(mgr.submit(bad, bad_out), Code::invalid);

        // Non-admin attempting admin_unwalled without jobs.unwalled capability MUST refuse.
        bad.wall.admin_unwalled = true;
        CHECK_REFUSED(mgr.submit(bad, bad_out), Code::invalid);

        // Wall profile refusal is honored too.
        JobSpec denied = bad;
        denied.wall.admin_unwalled = false;
        denied.wall.profile_id = "deny-me";
        CHECK_REFUSED(mgr.submit(denied, bad_out), Code::invalid);

        // Missing WallEnforcer (e.g. engine passing nullptr) MUST fail closed for non-admin jobs
        // even when profile_id is non-empty (fable-whole.md C12).
        {
            MemoryJobStore no_wall_store;
            JobManager mgr_no_wall(held, clock, audit, &no_wall_store, &caps, nullptr, nullptr);
            JobSpec any_profile;
            any_profile.principal = "worker-ai";
            any_profile.name = "no-enforcer";
            any_profile.argv = {self, "child", "exit", "0"};
            any_profile.wall.profile_id = "any-string-at-all";
            JobRecord nw_out;
            const std::size_t audits_before = sink.all().size();
            CHECK_REFUSED(mgr_no_wall.submit(any_profile, nw_out), Code::invalid);
            CHECK(sink.all().size() > audits_before);
            CHECK(sink.all().back().kind == AuditKind::capability_refused);
            CHECK(sink.all().back().subject == "wall.enforcer");
        }

        // No-op WallEnforcer that leaves argv unchanged MUST be refused (identity passthrough).
        {
            class NoopWallEnforcer final : public WallEnforcer {
            public:
                Status wrap(const WallSpec&, nexus::core::held::SpawnRequest&) override {
                    return Status{};
                }
            };
            NoopWallEnforcer noop_wall;
            MemoryJobStore noop_store;
            JobManager mgr_noop(held, clock, audit, &noop_store, &caps, &noop_wall, nullptr);
            JobSpec passthrough;
            passthrough.principal = "worker-ai";
            passthrough.name = "noop-wall";
            passthrough.argv = {self, "child", "exit", "0"};
            passthrough.wall.profile_id = "ai-sandbox";
            JobRecord noop_out;
            const std::size_t audits_before = sink.all().size();
            CHECK_REFUSED(mgr_noop.submit(passthrough, noop_out), Code::invalid);
            CHECK(sink.all().size() > audits_before);
            CHECK(sink.all().back().kind == AuditKind::capability_refused);
            CHECK(sink.all().back().subject == "wall.wrap");
        }

        // Output exceeding max_drain_bytes MUST set log_truncated, append a marker, and audit.
        {
            TagWallEnforcer big_wall;
            MemoryJobStore big_store;
            JobManager mgr_big(held, clock, audit, &big_store, &caps, &big_wall, nullptr);
            JobSpec big;
            big.principal = "worker-ai";
            big.name = "big-stdout";
            big.argv = {self, "job-big-stdout"};
            big.wall.profile_id = "ai-sandbox";
            big.log_capacity_bytes = 4096;
            big.max_drain_bytes = 2048;
            JobRecord big_rec;
            CHECK_OK(mgr_big.submit(big, big_rec));
            while (big_rec.state == JobState::running) {
                CHECK_OK(mgr_big.poll(big_rec.id, big_rec));
            }
            CHECK(big_rec.state == JobState::exited);
            CHECK(big_rec.log_truncated);
            const std::string tail = mgr_big.tail_log(big_rec.id);
            CHECK(tail.find("[nexus: log truncated]") != std::string::npos);
            bool saw_trunc_audit = false;
            for (const AuditRecord& ar : sink.all()) {
                if (ar.subject == "job-" + std::to_string(big_rec.id) && ar.outcome == "log_truncated") {
                    saw_trunc_audit = true;
                }
            }
            CHECK(saw_trunc_audit);
        }

        // Valid walled non-admin job: long-running interactive echo surviving swap!
        JobSpec s1;
        s1.principal = "worker-ai";
        s1.name = "echo-worker";
        s1.session_id = "sess-echo";
        s1.argv = {self, "job-echo"};
        s1.wall.profile_id = "ai-sandbox";
        s1.log_capacity_bytes = 16;  // small ring buffer to verify bounded tail retention
        s1.log_file_path = "work/job1.log";
        JobRecord j1;
        CHECK_OK(mgr.submit(s1, j1));
        CHECK(wall.calls == 2 && j1.state == JobState::running && j1.held_id > 0 && j1.pid > 0);
        orig_j1_pid = j1.pid;

        auto handles1 = mgr.lent_handles(j1.id);
        CHECK(handles1.size() == 3);
        CHECK_OK(nexus::core::platform::write_all(*handles1[0], "hello-ep1\n", 10));
        CHECK(read_line_h(*handles1[1]) == "hello-ep1");

        // Second short-lived job capturing stdout + stderr into bounded tail + file.
        const std::string sock = "work/noise.sock";
        nexus::core::platform::Listener nl;
        CHECK_OK(nexus::core::platform::Listener::listen(sock, nl));
        JobSpec s2;
        s2.principal = "admin-seat";
        s2.name = "noise-admin";
        s2.session_id = "sess-noise";
        s2.argv = {self, "job-noise", sock};
        s2.wall.admin_unwalled = true;
        s2.log_capacity_bytes = 12;
        s2.log_file_path = "work/job2.log";
        JobRecord j2;
        CHECK_OK(mgr.submit(s2, j2));
        Handle nc;
        CHECK_OK(nl.accept(nc));
        nc.reset();
        nl.close();

        // Wait via deterministic polling until j2 finishes on its own (zero sleeps).
        while (j2.state == JobState::running) CHECK_OK(mgr.poll(j2.id, j2));
        CHECK(j2.state == JobState::exited && j2.has_exit_status && !j2.exit_status.signaled && j2.exit_status.code == 7);
        // LogRing kept bounded tail (12 bytes) while file captured full stdout+stderr!
        CHECK(mgr.tail_log(j2.id).size() == 12);
        std::string full_file;
        CHECK_OK(nexus::core::platform::read_file("work/job2.log", 4096, full_file));
        CHECK(full_file.find("out-alpha") != std::string::npos && full_file.find("err-beta") != std::string::npos);

        // Simulate Engine-1 crash/swap: old JobManager goes out of scope (closing old lent fds), held keeps j1 alive!
    }

    nexus::core::held::Epoch ep2 = 0;
    CHECK_OK(held.begin_app(ep2));
    CHECK(ep2 == 2);

    {
        EndedWorkTracker ended2(clock, audit, &ended_store);
        CHECK_OK(ended2.load());
        JobManager mgr2(held, clock, audit, &job_store, &caps, &wall, &ended2);
        CHECK_OK(mgr2.adopt_swap());
        const auto all = mgr2.list();
        CHECK(all.size() == 2);
        // j1 survived swap intact with exact same OS child PID; j2 was NOT auto-restarted!
        CHECK(all[0].state == JobState::running && all[0].pid == orig_j1_pid && all[1].state == JobState::exited);
        EndedSessionState adopted_st;
        CHECK(ended2.inspect("sess-echo", adopted_st));
        CHECK(adopted_st.live && adopted_st.pending_lines.empty());
        EndedSessionState crashed_st;
        CHECK(ended2.inspect("sess-unadopted-crash", crashed_st));
        CHECK(!crashed_st.live && crashed_st.pending_lines.size() == 1 &&
              crashed_st.pending_lines[0].outcome == EndedOutcome::driver_unknown);

        auto handles2 = mgr2.lent_handles(all[0].id);
        CHECK(handles2.size() == 3);
        CHECK_OK(nexus::core::platform::write_all(*handles2[0], "hello-ep2\n", 10));
        CHECK(read_line_h(*handles2[1]) == "hello-ep2");

        JobRecord cancelled;
        CHECK_OK(mgr2.cancel(all[0].id, cancelled));
        CHECK(cancelled.state == JobState::cancelled && cancelled.has_exit_status && cancelled.exit_status.signaled);
        CHECK_REFUSED(mgr2.cancel(all[0].id, cancelled), Code::closed);
    }

    CHECK_OK(held.shutdown());

    // Confirm audit recorded refusal, spawns, adopt, exit, and cancel.
    const auto a = audit.entries();
    CHECK(std::any_of(a.begin(), a.end(), [](const AuditRecord& r) { return r.kind == AuditKind::capability_refused; }));
    CHECK(std::any_of(a.begin(), a.end(), [](const AuditRecord& r) { return r.kind == AuditKind::job_adopt; }));
    CHECK(std::any_of(a.begin(), a.end(), [](const AuditRecord& r) { return r.kind == AuditKind::job_cancel; }));
}

void submit_writes_starting_row_before_spawn() {
    phase("submit_writes_starting_row_before_spawn");
    std::string self;
    CHECK_OK(nexus::core::platform::self_path(self));
    ManualClock clock{1700000500};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));

    struct SpyJobStore final : public JobStore {
        MemoryJobStore inner;
        int upsert_calls = 0;
        bool saw_pre_spawn_row = false;
        bool saw_starting_with_pid = false;
        Status load(std::uint64_t& next_id, std::vector<JobRecord>& records) override {
            return inner.load(next_id, records);
        }
        Status save_next_id(std::uint64_t next_id) override { return inner.save_next_id(next_id); }
        Status upsert(const JobRecord& record) override {
            ++upsert_calls;
            // Call 1 (before spawn): state == starting, pid == 0, held_id == 0.
            if (upsert_calls == 1 && record.state == JobState::starting && record.pid == 0 && record.held_id == 0) {
                saw_pre_spawn_row = true;
            }
            // Call 2 (immediately after spawn, before running): state == starting WITH pid > 0 and held_id > 0!
            if (upsert_calls == 2 && record.state == JobState::starting && record.pid > 0 && record.held_id > 0) {
                saw_starting_with_pid = true;
            }
            return inner.upsert(record);
        }
    } spy;

    TagWallEnforcer spy_wall;
    JobManager mgr(held, clock, audit, &spy, nullptr, &spy_wall);
    JobSpec spec;
    spec.principal = "emma";
    spec.name = "write-first-job";
    spec.argv = {self, "child", "exit", "0"};
    spec.wall.profile_id = "sandbox-default";
    JobRecord out;
    CHECK_OK(mgr.submit(spec, out));
    CHECK(spy.upsert_calls >= 2);
    CHECK(spy.saw_pre_spawn_row);
    CHECK(spy.saw_starting_with_pid);
    CHECK(out.state == JobState::running && out.pid > 0 && out.held_id > 0 && out.proc_start_time != 0);
    while (out.state == JobState::running) CHECK_OK(mgr.poll(out.id, out));
    CHECK(out.state == JobState::exited);

    // Simulate crash right after writing a `starting` row (before spawn completed):
    // adopt_swap() must recover it cleanly into JobState::lost (never leave an orphan or auto-restart).
    JobRecord orphan_starting;
    orphan_starting.id = 99;
    orphan_starting.principal = "emma";
    orphan_starting.name = "crashed-before-spawn";
    orphan_starting.session_id = "s-starting";
    orphan_starting.wall.profile_id = "sandbox-default";
    orphan_starting.state = JobState::starting;
    CHECK_OK(spy.save_next_id(100));
    CHECK_OK(spy.upsert(orphan_starting));
    EndedWorkTracker ended(clock, audit);
    JobManager mgr_rec(held, clock, audit, &spy, nullptr, nullptr, &ended);
    CHECK_OK(mgr_rec.adopt_swap());
    JobRecord recovered;
    CHECK_OK(mgr_rec.get(99, recovered));
    CHECK(recovered.state == JobState::lost);
    EndedSessionState est;
    CHECK(ended.inspect("s-starting", est) && est.pending_lines.size() == 1);

#if !defined(_WIN32)
    // Safety invariant: adopt_swap() MUST NEVER kill an unrelated process whose PID is in a job row
    // without matching OS start time + NEXUS_CORE_HELD token!
    {
        nexus::core::platform::SpawnOptions usp;
        usp.argv = {self, "child", "sleep"};
        nexus::core::platform::Process unrelated;
        CHECK_OK(nexus::core::platform::Process::spawn(usp, unrelated));
        const std::int64_t upid = unrelated.pid();
        CHECK(upid > 1 && ::kill(static_cast<pid_t>(upid), 0) == 0);

        MemoryJobStore ustore;
        JobRecord fake;
        fake.id = 200;
        fake.held_id = 888;
        fake.held_token = "tok-not-matching-unrelated";
        fake.pid = upid;
        fake.principal = "emma";
        fake.name = "reused-pid-job";
        fake.wall.profile_id = "sandbox-default";
        fake.state = JobState::starting;
        CHECK_OK(ustore.save_next_id(201));
        CHECK_OK(ustore.upsert(fake));

        JobManager mgr_u(held, clock, audit, &ustore);
        CHECK_OK(mgr_u.adopt_swap());
        JobRecord rec_u;
        CHECK_OK(mgr_u.get(200, rec_u));
        CHECK(rec_u.state == JobState::lost);
        // Unrelated live process MUST still be alive (zero proc_start_time skipped)!
        CHECK(::kill(static_cast<pid_t>(upid), 0) == 0);

        // Also verify mismatched proc_start_time leaves unrelated process alive!
        fake.id = 201;
        fake.proc_start_time = 987654321ULL;
        fake.pgid = upid;
        fake.state = JobState::starting;
        CHECK_OK(ustore.upsert(fake));
        CHECK_OK(mgr_u.adopt_swap());
        CHECK(::kill(static_cast<pid_t>(upid), 0) == 0);

#if defined(__linux__)
        // On Linux, even matching proc_start_time without matching NEXUS_CORE_HELD token leaves it alive!
        std::uint64_t real_ustart = 0;
        CHECK(read_process_start_time(upid, real_ustart) && real_ustart != 0);
        fake.id = 202;
        fake.proc_start_time = real_ustart;
        fake.held_token = "tok-wrong-env";
        fake.state = JobState::starting;
        CHECK_OK(ustore.upsert(fake));
        CHECK_OK(mgr_u.adopt_swap());
        CHECK(::kill(static_cast<pid_t>(upid), 0) == 0);
#endif
        (void)unrelated.kill_group();
        ExitStatus uex{};
        (void)unrelated.wait(uex);
    }

    // Verified matching orphan (real start time + NEXUS_CORE_HELD=<token>) IS terminated by adopt_swap().
    {
        nexus::core::platform::SpawnOptions osp;
        osp.argv = {self, "child", "sleep"};
        osp.inherit_environment = false;
        osp.environment = {"NEXUS_CORE_HELD=tok-verified-orphan"};
        nexus::core::platform::Process orphan;
        CHECK_OK(nexus::core::platform::Process::spawn(osp, orphan));
        const std::int64_t opid = orphan.pid();
        CHECK(opid > 1);
        std::uint64_t ostart = 0;
        std::int64_t opgid = 0;
        CHECK(read_process_start_time(opid, ostart) && ostart != 0);
        (void)read_process_pgid(opid, opgid);

        MemoryJobStore ostore;
        JobRecord orec;
        orec.id = 210;
        orec.held_id = 889;
        orec.held_token = "tok-verified-orphan";
        orec.pid = opid;
        orec.proc_start_time = ostart;
        orec.pgid = opgid;
        orec.principal = "emma";
        orec.name = "verified-orphan-job";
        orec.wall.profile_id = "sandbox-default";
        orec.state = JobState::starting;
        CHECK_OK(ostore.save_next_id(211));
        CHECK_OK(ostore.upsert(orec));

        JobManager mgr_o(held, clock, audit, &ostore);
        CHECK_OK(mgr_o.adopt_swap());
        ExitStatus oex{};
        const auto wst = orphan.wait(oex);
        CHECK(!wst.ok() || oex.signaled);
        CHECK(::kill(static_cast<pid_t>(opid), 0) != 0);
    }
#endif
    CHECK_OK(held.shutdown());
}

void ended_work_three_step_and_updates() {
    phase("ended_work_three_step_and_updates");
    ManualClock clock{1700001000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    MemoryEndedWorkStore store;
    EndedWorkTracker tracker(clock, audit, &store);

    CHECK_OK(tracker.start_session("s1"));
    CHECK_OK(tracker.start_session("s2"));

    // Clean end on s1, write notice, crash BEFORE pipe/confirm -> s2 owes driver_unknown AND s1 repeats with SAME id!
    CHECK_OK(tracker.note_session_ended("s1", {{"worker-a", 123, EndedOutcome::asked_unknown, 1700001001, 0, false, "SIGTERM"}}));
    std::uint64_t nid1 = 0;
    std::string block1;
    bool has1 = false;
    CHECK_OK(tracker.write_notice("s1", nid1, block1, has1));
    CHECK(has1 && nid1 == 1 && block1.find("ended-work-1") != std::string::npos);

    // Newer evidence arriving while notice is carried goes into `later_updates`!
    CHECK_OK(tracker.record_newer_evidence("s1", {"worker-a", 123, EndedOutcome::ended, 1700001001, 1700001005, true, ""}));

    // Confirm BEFORE pipe arrival refuses.
    CHECK_REFUSED(tracker.confirm_notice("s1", nid1), Code::closed);

    // Simulate server crash & restore!
    EndedWorkTracker after_crash(clock, audit, &store);
    CHECK_OK(after_crash.load());
    CHECK_OK(after_crash.restore_after_restart());

    // s2 (which was live during crash) now owes driver_unknown (never claimed ended!).
    std::uint64_t nid_s2 = 0;
    std::string block_s2;
    bool has_s2 = false;
    CHECK_OK(after_crash.write_notice("s2", nid_s2, block_s2, has_s2));
    CHECK(has_s2 && block_s2.find("previous driver, and the background programs") != std::string::npos);

    // s1 repeats with the EXACT SAME id `ended-work-1`, labelled `possibly repeated`, with update folded in!
    std::uint64_t nid1_again = 0;
    std::string block1_again;
    bool has1_again = false;
    CHECK_OK(after_crash.write_notice("s1", nid1_again, block1_again, has1_again));
    CHECK(has1_again && nid1_again == nid1);
    CHECK(block1_again.find("possibly repeated") != std::string::npos);
    CHECK(block1_again.find("newer evidence") != std::string::npos);

    // Pipe -> add another update in flight -> Confirm -> next notice holds ONLY that in-flight update!
    CHECK_OK(after_crash.mark_pipe_arrived("s1"));
    CHECK_OK(after_crash.record_newer_evidence("s1", {"worker-b", 456, EndedOutcome::ended, 1700001002, 1700001010, true, ""}));
    CHECK_OK(after_crash.confirm_notice("s1", nid1));

    std::uint64_t nid2 = 0;
    std::string block2;
    bool has2 = false;
    CHECK_OK(after_crash.write_notice("s1", nid2, block2, has2));
    CHECK(has2 && nid2 == 2 && block2.find("worker-b") != std::string::npos && block2.find("worker-a") == std::string::npos);

    // Confirm cap at 16 lines.
    std::vector<EndedWorkLine> bulk;
    for (int i = 0; i < 18; ++i) bulk.push_back({"p" + std::to_string(i), i + 1, EndedOutcome::ended, 1700001020, 1700001021, false, ""});
    CHECK_OK(after_crash.note_session_ended("s3", bulk));
    EndedSessionState st3;
    CHECK(after_crash.inspect("s3", st3) && st3.pending_lines.size() == 16 && st3.overflow_count == 2);
}

void timers_cadence_replace_coalesce() {
    phase("timers_cadence_replace_coalesce");
    ManualClock clock{1700000000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    MemoryTimerStore store;
    TimerWheel wheel(clock, audit, &store);

    // Period < 300s (5m) and > 30d refused.
    TimerSpec bad;
    bad.owner = "emma"; bad.message = "hi"; bad.every_seconds = 299;
    TimerEntry te;
    CHECK_REFUSED(wheel.post(bad, te), Code::invalid);
    bad.every_seconds = 30LL * 86400 + 1;
    CHECK_REFUSED(wheel.post(bad, te), Code::invalid);

    // Key-based replacement: second post with same key replaces the first, never stacks.
    TimerSpec t1{"emma", "nightly", "emma", "first", 0, 300, 300};
    TimerEntry e1, e2;
    CHECK_OK(wheel.post(t1, e1));
    TimerSpec t2{"emma", "nightly", "emma", "second", 0, 600, 300};
    CHECK_OK(wheel.post(t2, e2));

    // Advance 300s -> e1 was replaced so nothing fires.
    clock.advance(300);
    std::vector<TimerEntry> fired;
    CHECK_OK(wheel.step("emma", false, fired));
    CHECK(fired.empty());

    // Advance to 1700000600 -> while turn_open = true, NoMidTurn holds delivery!
    clock.advance(300);
    CHECK_OK(wheel.step("emma", true, fired));
    CHECK(fired.empty());

    // Simulate long server outage skipping 3.5 periods (advance +1050s -> now = start + 1050, start = 1700000600):
    // Turn closes -> ONE coalesced delivery (`NoBurst`), next_due moves on exact cadence (`1700000600 + 4*300 = 1700001800`)!
    clock.advance(1050);
    CHECK_OK(wheel.step("emma", false, fired));
    CHECK(fired.size() == 1 && fired[0].id == e2.id && fired[0].message == "second");
    CHECK(fired[0].next_due_unix == 1700000600 + 4 * 300);

    // Receipt dedup across crash before store upsert: re-stepping at same due slot does NOT double-fire!
    CHECK_OK(wheel.step("emma", false, fired));
    CHECK(fired.empty());

    // Cancel by key is final.
    CHECK_OK(wheel.cancel_key("emma", "nightly"));
    clock.advance(10000);
    CHECK_OK(wheel.step("emma", false, fired));
    CHECK(fired.empty());
}

void owned_ledger_and_ssh_hooks() {
    phase("owned_ledger_and_ssh_hooks");
    ManualClock clock{1700000000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    MemoryOwnedStore store;
    OwnedLedger ledger(clock, audit, &store);

    // RFC3339 UTC + relative until parsing.
    std::int64_t ts = 0;
    CHECK_OK(parse_until_spec("2026-12-01T18:00:00Z", 0, ts));
    CHECK(ts > 1796000000);
    CHECK_REFUSED(parse_until_spec("tomorrow", 0, ts), Code::invalid);

    OwnedEntry oe;
    CHECK_REFUSED(ledger.declare("emma", std::string(201, 'x'), "+1h", "", oe), Code::invalid);
    CHECK_REFUSED(ledger.declare("emma", "two\nlines", "+1h", "", oe), Code::invalid);
    CHECK_OK(ledger.declare("emma", "macbook bench", "+1h", "ssh macbook pkill bench", oe));
    CHECK(oe.id == "own-1" && !oe.past_until);

    // Past until time NEVER drops the declaration; marks `past_until = true` and shows across reload!
    clock.advance(3601);
    OwnedLedger reloaded(clock, audit, &store);
    CHECK_OK(reloaded.load());
    const auto items = reloaded.list("emma");
    CHECK(items.size() == 1 && items[0].past_until);
    CHECK(reloaded.format_summary_section("emma").find("past its until time") != std::string::npos);
    CHECK_OK(reloaded.release("emma", "own-1"));
    CHECK(reloaded.list("emma").empty());

    // Enforce max 32 declarations per owner cleanly.
    for (int i = 0; i < 32; ++i) CHECK_OK(reloaded.declare("ada", "job " + std::to_string(i), "+1h", "", oe));
    CHECK_REFUSED(reloaded.declare("ada", "job 32", "+1h", "", oe), Code::busy);

    // Automatic nexus_ssh hooks declare + deduplicate + release cleanly.
    OwnedEntry ssh_e;
    CHECK_OK(reloaded.note_ssh_job_started("emma", "vision", "job-99", "ninja -C build", ssh_e));
    CHECK(reloaded.list("emma").size() == 1 && ssh_e.ssh_host == "vision" && ssh_e.ssh_job == "job-99");
    CHECK_OK(reloaded.note_ssh_job_finished("emma", "vision", "job-99"));
    CHECK(reloaded.list("emma").empty());
}

void reserve_pool_capacity_exclusive_cap() {
    phase("reserve_pool_capacity_exclusive_cap");
    ManualClock clock{1700000000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PolicyCaps caps;
    caps.grants.insert({"glenn", "reserve.set"});
    MemoryReserveStore store;
    ReservePool pool(clock, audit, &store, &caps);

    // Set without reserve.set capability refused + audited.
    ReserveRequest sr;
    sr.action = "set"; sr.principal = "emma"; sr.has_slots = true; sr.slots = 4;
    ReserveReply rep;
    CHECK_REFUSED(pool.execute(sr, rep), Code::invalid);
    sr.principal = "glenn";
    CHECK_OK(pool.execute(sr, rep));
    CHECK(rep.state == "configured" && rep.capacity == 4 && rep.available == 4);

    // Owner 1 takes 3 slots -> available = 1.
    ReserveRequest a1;
    a1.action = "acquire"; a1.owner = "101"; a1.has_slots = true; a1.slots = 3;
    CHECK_OK(pool.execute(a1, rep));
    CHECK(rep.state == "held" && rep.available == 1);

    // Owner 2 asks for 2 slots -> busy, no-slot hint = 75, available = 1 (`one-slot` check forbidden!).
    ReserveRequest a2;
    a2.action = "acquire"; a2.owner = "102"; a2.has_slots = true; a2.slots = 2;
    CHECK_OK(pool.execute(a2, rep));
    CHECK(rep.state == "busy" && rep.exit_code_hint == 75 && rep.available == 1);

    // Owner 2 takes exclusive while Owner 1 holds -> busy (75).
    ReserveRequest ax;
    ax.action = "acquire"; ax.owner = "102"; ax.has_exclusive = true; ax.exclusive = true;
    CHECK_OK(pool.execute(ax, rep));
    CHECK(rep.state == "busy" && rep.exit_code_hint == 75 && rep.available == 1);

    // Lease expires after 15m -> Owner 2 gets exclusive cleanly (`available == 0`), blocking Owner 1.
    clock.advance(15 * 60 + 1);
    CHECK_OK(pool.execute(ax, rep));
    CHECK(rep.state == "held" && rep.available == 0 && rep.your_lease.exclusive);
    CHECK_OK(pool.execute(a1, rep));
    CHECK(rep.state == "busy" && rep.exit_code_hint == 75 && rep.available == 0);

    // Wrong lease token cannot release.
    ReserveRequest bad_rel;
    bad_rel.action = "release"; bad_rel.owner = "102"; bad_rel.lease = "wrong";
    CHECK_REFUSED(pool.execute(bad_rel, rep), Code::invalid);
    ReserveRequest st_req; st_req.action = "status"; st_req.owner = "102";
    CHECK_OK(pool.execute(st_req, rep));
    CHECK(rep.has_lease);
    bad_rel.lease = rep.your_lease.token;
    CHECK_OK(pool.execute(bad_rel, rep));
    CHECK(rep.state == "released" && rep.available == 4);
}

void housekeeping_safe_posix_and_bug10() {
    phase("housekeeping_safe_posix_and_bug10");
    CHECK(is_protected_root("/", "/Users/glenn"));
    CHECK(is_protected_root("/Users/glenn", "/Users/glenn"));
    CHECK(is_protected_root("/Users", "/Users/glenn"));
    CHECK(is_protected_root("/Users/glenn/.nexus/server", "/Users/glenn"));
    CHECK(is_protected_root("/Users/glenn/Documents/work", "/Users/glenn"));
    CHECK(!is_protected_root("/Users/glenn/NexusWorkspaces/emma", "/Users/glenn"));
    CHECK(is_mdworker_program_path("/System/Library/Frameworks/CoreServices.framework/Frameworks/Metadata.framework/Versions/A/Support/mdworker_shared"));
    CHECK(!is_mdworker_program_path("/usr/bin/clang++"));

    // BUG-10 PID + start-time verification.
    std::string reason;
    std::int64_t my_start = 0;
#if !defined(_WIN32)
    CHECK(process_start_unix_seconds(static_cast<std::int64_t>(::getpid()), my_start) && my_start > 0);
    CHECK(verify_housekeep_adopt({::getpid(), my_start, "timer"}, true, true, my_start, reason));
    CHECK(!verify_housekeep_adopt({::getpid(), my_start - 300, "timer"}, true, true, my_start, reason));
    CHECK(reason.find("start time mismatch") != std::string::npos);

    // Real POSIX O_NOFOLLOW + root anchoring + dry_run + remove test!
    const std::string base = fs::absolute("work/hk").string();
    const std::string root = base + "/managed";
    const std::string outside = base + "/outside_secret";
    fs::create_directories(root + "/proj/build_old");
    fs::create_directories(root + "/proj/kept_build");
    fs::create_directories(root + "/.nexus-spill-99");
    fs::create_directories(outside);
    {
        std::ofstream(outside + "/secret.txt") << "do-not-delete";
        std::ofstream(root + "/proj/build_old/CMakeCache.txt") << "CMAKE_HOME_DIRECTORY:INTERNAL=" << base << "/src\n";
        std::ofstream(root + "/proj/kept_build/CMakeCache.txt") << "CMAKE_HOME_DIRECTORY:INTERNAL=" << base << "/src\n";
        std::ofstream(root + "/proj/kept_build/.nexus-keep") << "keep\n";
        std::ofstream(root + "/.nexus-spill-99/1.txt") << "spill";
    }
    // Backdate mtimes by 48h.
    const std::int64_t now = 1700200000;
    const struct utimbuf old_times{static_cast<time_t>(now - 48 * 3600), static_cast<time_t>(now - 48 * 3600)};
    auto backdate = [&](const std::string& p) { ::utime(p.c_str(), &old_times); };
    backdate(root + "/proj/build_old/CMakeCache.txt");
    backdate(root + "/proj/build_old");
    backdate(root + "/proj/kept_build/CMakeCache.txt");
    backdate(root + "/proj/kept_build");
    backdate(root + "/.nexus-spill-99/1.txt");
    backdate(root + "/.nexus-spill-99");
    // Symlink inside managed root pointing outside!
    CHECK(::symlink(outside.c_str(), (root + "/.nexus-spill-symlink").c_str()) == 0);

    ManualClock clock{now};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    auto hkfs = make_posix_housekeep_fs({}, {root});
    Housekeeper hk(clock, audit, *hkfs);

    HkSettings st;
    st.home = base + "/fake_home";
    st.roots = {root, st.home + "/.nexus"};  // protected root must be ignored!
    st.dry_run = true;
    std::vector<HkEntryResult> res;
    CHECK_OK(hk.run(st, "timer", res));
    CHECK(fs::exists(root + "/proj/build_old"));  // dry_run removes nothing
    CHECK(fs::exists(outside + "/secret.txt"));

    st.dry_run = false;
    CHECK_OK(hk.run(st, "timer", res));
    CHECK(!fs::exists(root + "/proj/build_old"));
    CHECK(!fs::exists(root + "/.nexus-spill-99"));
    CHECK(fs::exists(root + "/proj/kept_build/.nexus-keep"));  // .nexus-keep untouched
    CHECK(fs::exists(outside + "/secret.txt"));                // symlink escape NEVER touched!
#endif
}

}  // namespace


void exit_redaction_before_log_ring_and_disk() {
    phase("exit_redaction_before_log_ring_and_disk (Choke Point 2b)");
    ManualClock clock(1700090000);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PolicyCaps caps;
    TagWallEnforcer wall;
    MemoryJobStore job_store;

    nexus::app::vault::Redactor red;
    red.add_secret_view("FAKE_DEPLOY_KEY", "mk_fake_vault_literal_secret_99887766");

    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));

    const std::string log_path = "work/redacted_job.log";
    fs::remove(log_path);
    {
        JobManager mgr(held, clock, audit, &job_store, &caps, &wall, nullptr, &red);
        JobSpec sp;
        sp.principal = "worker-ai";
        sp.name = "secret-leak-job";
        sp.argv = {self, "job-secret-leak"};
        sp.wall.profile_id = "ai-sandbox";
        sp.log_capacity_bytes = 65536;
        sp.log_file_path = log_path;
        JobRecord rec;
        CHECK_OK(mgr.submit(sp, rec));

        // Also test split-chunk literal secret via append_log!
        CHECK_OK(mgr.append_log(rec.id, "prefix mk_fake_vault_"));
        CHECK_OK(mgr.append_log(rec.id, "literal_secret_99887766 suffix_ok\n"));

        while (rec.state == JobState::running) {
            CHECK_OK(mgr.poll(rec.id, rec));
        }
        CHECK(rec.state == JobState::exited);

        const std::string ring_tail = mgr.tail_log(rec.id);
        std::string disk_bytes;
        CHECK_OK(nexus::core::platform::read_file(log_path, 65536, disk_bytes));

        for (const std::string& surface : {ring_tail, disk_bytes}) {
            CHECK(surface.find("fakesig1234567890") == std::string::npos);
            CHECK(surface.find("MIIFAKEKEYBODYLINE1234567890") == std::string::npos);
            CHECK(surface.find("mk_fake_vault_literal_secret_99887766") == std::string::npos);
            CHECK(surface.find("suffix_ok") != std::string::npos);
            CHECK(surface.find("clean-trailer-flushed") != std::string::npos);
        }
    }
    red.clear();
}

#if !defined(_WIN32)
void wall_plan_channel_never_drained() {
    phase("wall_plan_channel_never_drained (a 4-handle walled job: the child reads its plan after the engine drains)");
    ManualClock clock(1700095000);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PolicyCaps caps;
    PlanChannelWall wall;
    MemoryJobStore job_store;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    {
        JobManager mgr(held, clock, audit, &job_store, &caps, &wall, nullptr);
        JobSpec sp;
        sp.principal = "worker-ai";
        sp.name = "plan-reader";
        sp.argv = {self, "job-read-plan"};
        sp.wall.profile_id = "ai-sandbox";
        sp.log_capacity_bytes = 4096;
        JobRecord rec;
        CHECK_OK(mgr.submit(sp, rec));

        // Four lent handles; the engine's copy of the plan is closed, and only stdout and stderr are outputs.
        auto lent = mgr.lent_handles(rec.id);
        CHECK(lent.size() == 4);
        CHECK(lent.size() == 4 && !lent[3]->valid());
        const auto outs = mgr.output_handles(rec.id);
        CHECK(outs.size() == 2 && outs[0].stream == 1 && outs[1].stream == 2);

        // The child is blocked on stdin: every poll here drains (running drains, 64 KiB each) before it reads fd 3.
        for (int i = 0; i < 8 && rec.state == JobState::running; ++i) CHECK_OK(mgr.poll(rec.id, rec));
        CHECK(rec.state == JobState::running);
        if (!lent.empty()) CHECK_OK(nexus::core::platform::write_all(*lent[0], "go\n", 3));
        while (rec.state == JobState::running) CHECK_OK(mgr.poll(rec.id, rec));
        CHECK(rec.state == JobState::exited && rec.has_exit_status && !rec.exit_status.signaled &&
              rec.exit_status.code == 0);
        const std::string log = mgr.tail_log(rec.id);
        CHECK(log.find("go=go plan=PLAN-BYTES-42") != std::string::npos);
        CHECK(log.find("PLAN-BYTES-42") == log.rfind("PLAN-BYTES-42"));  // once, from the child, never as a stream
    }
    CHECK_OK(held.shutdown());
}
#endif

void own_release_ended_work_r25() {
    // 1. Strict id parsing: ended-work-<n> with n >= 1 and no leading zeros.
    std::uint64_t parsed = 0;
    CHECK(parse_ended_work_id("ended-work-1", parsed) && parsed == 1);
    CHECK(parse_ended_work_id("ended-work-17", parsed) && parsed == 17);
    CHECK(parse_ended_work_id("ended-work-999999999999", parsed) && parsed == 999999999999ULL);
    for (const char* bad : {"", "own-1", "work-1", "ended-work-", "ended-work-0", "ended-work-01",
                            "ended-work-1x", "ended-work--1", "ended-work-99999999999999999999"}) {
        CHECK(!parse_ended_work_id(bad, parsed) && parsed == 0);
    }

    // 2. Releasing an in-flight ended-work-<n> notice via OwnedLedger carries every cleared line,
    //    clears the notice, promotes newer evidence seen while in flight to the next notice,
    //    and leaves a stale confirm_notice harmless.
    ManualClock clk(1700000000);
    AuditLog audit(clk);
    MemoryEndedWorkStore ended_store;
    MemoryOwnedStore owned_store;
    EndedWorkTracker tracker(clk, audit, &ended_store);
    OwnedLedger ledger(clk, audit, &owned_store, &tracker);
    CHECK_OK(tracker.load());
    CHECK_OK(ledger.load());

    CHECK_OK(tracker.start_session("sess-1", "emma"));
    EndedWorkLine line1;
    line1.label = "build-worker";
    line1.pid = 4242;
    line1.outcome = EndedOutcome::ended;
    line1.at_unix = 1700000010;
    line1.verified_at_unix = 1700000012;
    CHECK_OK(tracker.note_session_ended("sess-1", {line1}));

    std::uint64_t nid1 = 0;
    std::string block1;
    bool has1 = false;
    CHECK_OK(tracker.write_notice("sess-1", nid1, block1, has1));
    CHECK(has1 && nid1 == 1);

    // Newer evidence arrives while ended-work-1 is in flight -> held in later_updates.
    EndedWorkLine upd;
    upd.label = "subagent-2";
    upd.pid = 4343;
    upd.outcome = EndedOutcome::left_running;
    upd.at_unix = 1700000020;
    CHECK_OK(tracker.record_newer_evidence("sess-1", upd));

    // Malformed & mismatched ended-work ids refused cleanly.
    std::vector<std::string> cleared;
    CHECK(ledger.release_or_ended_work("emma", "sess-1", "ended-work-0", cleared).code == Code::invalid);
    CHECK(ledger.release_or_ended_work("emma", "sess-1", "ended-work-abc", cleared).code == Code::invalid);
    CHECK(ledger.release_or_ended_work("emma", "sess-1", "ended-work-99", cleared).code == Code::not_found);
    CHECK(cleared.empty());

    // Release ended-work-1: returns every cleared line and promotes later_updates into the next notice.
    CHECK_OK(ledger.release_or_ended_work("emma", "sess-1", "ended-work-1", cleared));
    CHECK(cleared.size() == 1);
    CHECK(cleared[0].find("build-worker") != std::string::npos);
    CHECK(cleared[0].find("4242") != std::string::npos);

    // Already released -> not_found; stale confirm_notice fails cleanly without disturbing promoted updates.
    CHECK(ledger.release_or_ended_work("emma", "sess-1", "ended-work-1", cleared).code == Code::not_found);
    CHECK(!tracker.confirm_notice("sess-1", 1).ok());

    // Newer evidence is now the next notice (ended-work-2), and remains releaseable even after restart!
    std::uint64_t nid2 = 0;
    std::string block2;
    bool has2 = false;
    CHECK_OK(tracker.write_notice("sess-1", nid2, block2, has2));
    CHECK(has2 && nid2 == 2);
    CHECK(block2.find("subagent-2") != std::string::npos);

    // Real restart: construct a fresh EndedWorkTracker + OwnedLedger and reload from ended_store / owned_store!
    EndedWorkTracker restarted_tracker(clk, audit, &ended_store);
    OwnedLedger restarted_ledger(clk, audit, &owned_store, &restarted_tracker);
    CHECK_OK(restarted_tracker.load());
    CHECK_OK(restarted_tracker.restore_after_restart());
    CHECK_OK(restarted_ledger.load());

    EndedSessionState st_after_restart;
    CHECK(restarted_tracker.inspect("sess-1", st_after_restart));
    CHECK(st_after_restart.active_notice_id == 2 && st_after_restart.carried_notice_id == 0 && st_after_restart.repeated);

    CHECK_OK(restarted_ledger.release_or_ended_work("emma", "sess-1", "ended-work-2", cleared));
    CHECK(cleared.size() == 1);
    CHECK(cleared[0].find("sess-1") != std::string::npos);
    CHECK(cleared[0].find("subagent-2") != std::string::npos);
    CHECK(cleared[0].find("newer evidence") != std::string::npos);

    EndedSessionState st_done;
    CHECK(restarted_tracker.inspect("sess-1", st_done));
    CHECK(st_done.active_notice_id == 0 && st_done.pending_lines.empty() && st_done.updates.empty());

    // 3. Normal own-<n> declarations still release through release_or_ended_work.
    OwnedEntry entry;
    CHECK_OK(restarted_ledger.declare("emma", "benchmark on b1", "+1h", "pkill bench", entry));
    CHECK_OK(restarted_ledger.release_or_ended_work("emma", "sess-1", entry.id, cleared));
    CHECK(cleared.empty());
    CHECK(restarted_ledger.list("emma").empty());

    // 4. Multi-session cross-tab release: releasing ended-work-1 from another tab clears EVERY session of that AI,
    //    names each conversation cleared, and leaves another AI's session untouched.
    {
        MemoryEndedWorkStore multi_store;
        EndedWorkTracker multi_tracker(clk, audit, &multi_store);
        OwnedLedger multi_ledger(clk, audit, nullptr, &multi_tracker);
        CHECK_OK(multi_tracker.load());
        CHECK_OK(multi_ledger.load());

        CHECK_OK(multi_tracker.start_session("tab-a", "emma"));
        CHECK_OK(multi_tracker.start_session("tab-b", "emma"));
        CHECK_OK(multi_tracker.start_session("tab-rowan", "rowan"));

        EndedWorkLine la; la.label = "job-a"; la.pid = 101; la.outcome = EndedOutcome::ended; la.at_unix = 1700000100;
        EndedWorkLine lb; lb.label = "job-b"; lb.pid = 202; lb.outcome = EndedOutcome::ended; lb.at_unix = 1700000101;
        EndedWorkLine lr; lr.label = "job-r"; lr.pid = 303; lr.outcome = EndedOutcome::ended; lr.at_unix = 1700000102;
        CHECK_OK(multi_tracker.note_session_ended("tab-a", {la}, "emma"));
        CHECK_OK(multi_tracker.note_session_ended("tab-b", {lb}, "emma"));
        CHECK_OK(multi_tracker.note_session_ended("tab-rowan", {lr}, "rowan"));

        std::uint64_t id_a = 0, id_b = 0, id_r = 0;
        std::string blk; bool has = false;
        CHECK_OK(multi_tracker.write_notice("tab-a", id_a, blk, has)); CHECK(has && id_a == 1);
        CHECK_OK(multi_tracker.write_notice("tab-b", id_b, blk, has)); CHECK(has && id_b == 1);
        CHECK_OK(multi_tracker.write_notice("tab-rowan", id_r, blk, has)); CHECK(has && id_r == 1);

        // Release from a third tab ("tab-c") for "emma": clears both tab-a and tab-b, naming each conversation.
        std::vector<std::string> multi_cleared;
        CHECK_OK(multi_ledger.release_or_ended_work("emma", "tab-c", "ended-work-1", multi_cleared));
        CHECK(multi_cleared.size() == 2);
        bool saw_a = false, saw_b = false;
        for (const std::string& line : multi_cleared) {
            if (line.find("tab-a") != std::string::npos && line.find("job-a") != std::string::npos) saw_a = true;
            if (line.find("tab-b") != std::string::npos && line.find("job-b") != std::string::npos) saw_b = true;
        }
        CHECK(saw_a && saw_b);

        EndedSessionState sa, sb, sr;
        CHECK(multi_tracker.inspect("tab-a", sa) && sa.active_notice_id == 0 && sa.pending_lines.empty());
        CHECK(multi_tracker.inspect("tab-b", sb) && sb.active_notice_id == 0 && sb.pending_lines.empty());
        // Rowan's session is completely untouched.
        CHECK(multi_tracker.inspect("tab-rowan", sr) && sr.active_notice_id == 1 && sr.pending_lines.size() == 1);
    }

    // 5. Persist-before-clear: if store upsert fails on release, in-memory state stays intact.
    {
        class FailingEndedStore final : public EndedWorkStore {
        public:
            bool fail_upsert = false;
            Status load_all(std::vector<EndedSessionState>& out) override { out = states_; return Status{}; }
            Status upsert(const EndedSessionState& st) override {
                if (fail_upsert) return Status{Code::os, 0, "simulated disk full"};
                for (auto& s : states_) { if (s.session_id == st.session_id) { s = st; return Status{}; } }
                states_.push_back(st);
                return Status{};
            }
            std::vector<EndedSessionState> states_;
        } fail_store;
        EndedWorkTracker ft(clk, audit, &fail_store);
        CHECK_OK(ft.load());
        CHECK_OK(ft.start_session("tab-fail", "emma"));
        EndedWorkLine lf; lf.label = "job-fail"; lf.pid = 404; lf.outcome = EndedOutcome::ended; lf.at_unix = 1700000200;
        CHECK_OK(ft.note_session_ended("tab-fail", {lf}, "emma"));
        std::uint64_t id_f = 0; std::string blk; bool has = false;
        CHECK_OK(ft.write_notice("tab-fail", id_f, blk, has)); CHECK(has && id_f == 1);

        fail_store.fail_upsert = true;
        std::vector<std::string> f_cleared;
        CHECK(!ft.release_notice("tab-fail", 1, f_cleared).ok());
        CHECK(f_cleared.empty());
        EndedSessionState sf;
        CHECK(ft.inspect("tab-fail", sf) && sf.active_notice_id == 1 && sf.pending_lines.size() == 1);
    }

    // 6. Audit log recorded ended_notice released events (2 single-session + 2 cross-tab).
    int released_audits = 0;
    for (const AuditRecord& ae : audit.entries()) {
        if (ae.kind == AuditKind::ended_notice && ae.outcome == "released") ++released_audits;
    }
    CHECK(released_audits == 4);

    // 7. Partial-failure regression: 2 tabs for same owner, tab-b's persist write fails ->
    //    release_or_ended_work returns error AND STILL carries tab-a's already-cleared lines
    //    ("never zero times"), while tab-b's notice stays intact.
    {
        struct FailSessionStore final : EndedWorkStore {
            MemoryEndedWorkStore inner;
            std::string fail_session;
            Status load_all(std::vector<EndedSessionState>& out) override { return inner.load_all(out); }
            Status upsert(const EndedSessionState& state) override {
                if (!fail_session.empty() && state.session_id == fail_session) {
                    return Status{Code::os, 0, "injected write failure on " + state.session_id};
                }
                return inner.upsert(state);
            }
        } pf_store;
        AuditLog pf_audit(clk);
        MemoryOwnedStore pf_owned;
        EndedWorkTracker pf_tracker(clk, pf_audit, &pf_store);
        OwnedLedger pf_ledger(clk, pf_audit, &pf_owned, &pf_tracker);
        CHECK_OK(pf_tracker.load());
        CHECK_OK(pf_ledger.load());
        CHECK_OK(pf_tracker.start_session("tab-a", "emma"));
        CHECK_OK(pf_tracker.start_session("tab-b", "emma"));
        EndedWorkLine la; la.label = "tab-a-job"; la.pid = 7001; la.outcome = EndedOutcome::ended; la.at_unix = 1700000100;
        EndedWorkLine lb; lb.label = "tab-b-job"; lb.pid = 7002; lb.outcome = EndedOutcome::ended; lb.at_unix = 1700000101;
        CHECK_OK(pf_tracker.note_session_ended("tab-a", {la}, "emma"));
        CHECK_OK(pf_tracker.note_session_ended("tab-b", {lb}, "emma"));
        std::uint64_t na = 0, nb = 0; std::string ba, bb; bool ha = false, hb = false;
        CHECK_OK(pf_tracker.write_notice("tab-a", na, ba, ha));
        CHECK_OK(pf_tracker.write_notice("tab-b", nb, bb, hb));
        CHECK(ha && hb && na == 1 && nb == 1);

        pf_store.fail_session = "tab-b";
        std::vector<std::string> partial_lines;
        Status pfs = pf_ledger.release_or_ended_work("emma", "tab-a", "ended-work-1", partial_lines);
        CHECK(!pfs.ok());
        CHECK(partial_lines.size() == 1);
        CHECK(partial_lines[0].find("tab-a") != std::string::npos);
        CHECK(partial_lines[0].find("tab-a-job") != std::string::npos);
        EndedSessionState st_a_after{}, st_b_after{};
        CHECK(pf_tracker.inspect("tab-a", st_a_after) && st_a_after.pending_lines.empty());
        CHECK(pf_tracker.inspect("tab-b", st_b_after) && st_b_after.active_notice_id == 1 && st_b_after.pending_lines.size() == 1);
    }
}

int main(int argc, char** argv) {
    int ch = children::run(argc, argv);
    if (ch >= 0) return ch;
    int hr = run_jobs_helper(argc, argv);
    if (hr >= 0) return hr;

    CHECK_OK(nexus::core::platform::self_path(self));
    fs::remove_all("work");
    fs::create_directories("work");
#if !defined(_WIN32)
    const int before = open_descriptors();
#endif
    audit_append_and_file_persistence();
    walled_job_runner_and_swap_adoption();
    submit_writes_starting_row_before_spawn();
    exit_redaction_before_log_ring_and_disk();
#if !defined(_WIN32)
    wall_plan_channel_never_drained();
#endif
    ended_work_three_step_and_updates();
    own_release_ended_work_r25();
    timers_cadence_replace_coalesce();
    owned_ledger_and_ssh_hooks();
    reserve_pool_capacity_exclusive_cap();
    housekeeping_safe_posix_and_bug10();
#if !defined(_WIN32)
    CHECK(open_descriptors() == before);
#endif
    fs::remove_all("work");
    {
        ManualClock clk(1700000000);
        AuditLog audit(clk);
        ReservePool pool(clk, audit);
        CHECK_OK(pool.load());
        int avail = 0;
        bool held = false;
        CHECK(pool.check_slot("emma", 1, false, avail, &held));
        CHECK(avail == 1 && !held);
        std::int64_t out_ts = 0;
        CHECK(!parse_until_spec("+100h", std::numeric_limits<std::int64_t>::max() - 10, out_ts).ok());
    }
    return check::finish("app_jobs_test");
}
