// Tests of engine layer A6 (app/jobs): walled held jobs, cross-swap adoption & log ring/file capture,
// ended-work 3-step durable notices & updates, deterministic timers (5m..30d, key replace, no mid-turn,
// coalesced missed ticks), owned-work ledger & ssh job hooks, host reserve pool (capacity, exclusive,
// expiry, noSlot=75, reserve.set capability), O_NOFOLLOW POSIX housekeeping + mdworker + BUG-10 PID start
// verification, and unified append-only audit log. Zero sleep calls.
#include <algorithm>
#include <cerrno>
#include <chrono>
#if !defined(_WIN32)
#include <signal.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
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
#include <sched.h>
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

#if !defined(_WIN32)
// A `child ready-sleep` copy of this program (core/tests/children.h) and the test's end of its standard output.
struct ReadyChild {
    nexus::core::platform::Process process;
    Handle output;
};

// The longest a test waits for a child to start, or for a killed one to end. A bound, never a pause: each wait returns
// the moment the child's end of the connection speaks or closes.
constexpr int kChildBoundMs = 10000;

// Starts one and returns true once it has said "ready" from its own main, so it is past execve and its
// /proc/<pid>/environ holds its environment. (Process::spawn alone returns when execve closes the report descriptor;
// on Linux that is before the new image's environment block exists, and a read of environ in that window gives zero
// bytes: adopt_swap then cannot verify the child, leaves it alive, and a test that waits for its death waits for ever.)
bool spawn_ready_child(nexus::core::platform::SpawnOptions options, ReadyChild& child) {
    Handle child_end;
    if (!nexus::core::platform::local_pair(child.output, child_end).ok()) return false;
    options.argv = {self, "child", "ready-sleep"};
    options.handles.push_back({1, child_end.get()});
    if (!nexus::core::platform::Process::spawn(options, child.process).ok()) return false;
    child_end.reset();  // the child's copy is now the only one: when the child ends, `output` reads end of file
    std::string line;
    char c = 0;
    std::size_t got = 0;
    while (line.size() < 16 &&
           nexus::core::platform::read_some_timeout(child.output, &c, 1, kChildBoundMs, got).ok() && got == 1 &&
           c != '\n') {
        line += c;
    }
    return line == "ready";
}

// Whether the child ended without this test killing it: waits, bounded, for end of file on its standard output (its
// death closes it), then polls for the exit, bounded in iterations. `reaped_elsewhere`: something else (adopt_swap)
// already reaped it. A child still alive at the bound is killed with its group and reaped, and false returned, so a
// wrong outcome is a failed check and never a hung test.
bool ended_on_its_own(ReadyChild& child, ExitStatus& status, bool& reaped_elsewhere) {
    reaped_elsewhere = false;
    char c = 0;
    std::size_t got = 0;
    const Status eof = nexus::core::platform::read_some_timeout(child.output, &c, 1, kChildBoundMs, got);
    if (eof.ok() && got == 0) {
        // End of file comes when the dying child closes its descriptors, a moment before it can be reaped.
        for (int i = 0; i < 1000000; ++i) {
            bool ended = false;
            if (!child.process.poll(ended, status).ok()) {
                reaped_elsewhere = true;
                return true;
            }
            if (ended) return true;
            ::sched_yield();
        }
    }
    (void)child.process.kill_group();
    ExitStatus ignored{};
    (void)child.process.wait(ignored);  // bounded: its group was just killed
    return false;
}
#endif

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
    if (mode == "job-two-writes" && argc >= 4) {
        // Each piece is written when a line arrives, the last one just before the exit.
        for (int i = 2; i < 4; ++i) {
            std::string line;
            std::getline(std::cin, line);
            std::fputs(argv[i], stdout);
            std::fflush(stdout);
        }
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
    // Keep the child live through the running-row assertion even under a loaded scheduler.
    spec.argv = {self, "job-echo"};
    spec.wall.profile_id = "sandbox-default";
    JobRecord out;
    CHECK_OK(mgr.submit(spec, out));
    CHECK(spy.upsert_calls >= 2);
    CHECK(spy.saw_pre_spawn_row);
    CHECK(spy.saw_starting_with_pid);
    CHECK(out.state == JobState::running && out.pid > 0 && out.held_id > 0 && out.proc_start_time != 0);
    const auto lent = mgr.lent_handles(out.id);
    CHECK(!lent.empty() && lent[0]->valid());
    if (lent.empty() || !lent[0]->valid()) return;
    CHECK_OK(nexus::core::platform::write_all(*lent[0], "quit\n", 5));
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

    // What restart recovery makes of the bytes of a Linux /proc/<pid>/environ: the token is there, it is not, or
    // there is no environment at all (zero bytes: a process still inside execve, or one that has ended), which
    // verifies nothing either way.
    {
        const std::string env_with("PATH=/bin\0NEXUS_CORE_HELD=tok-a\0HOME=/h\0", 40);
        CHECK(held_token_in_environ(env_with, "tok-a") == HeldTokenInEnviron::present);
        CHECK(held_token_in_environ(env_with, "tok-b") == HeldTokenInEnviron::absent);
        CHECK(held_token_in_environ(env_with, "tok") == HeldTokenInEnviron::absent);   // a prefix is not the token
        CHECK(held_token_in_environ(env_with, "") == HeldTokenInEnviron::absent);      // no token recorded
        const std::string env_longer_name("XNEXUS_CORE_HELD=tok-a\0", 23);
        CHECK(held_token_in_environ(env_longer_name, "tok-a") == HeldTokenInEnviron::absent);
        CHECK(held_token_in_environ("NEXUS_CORE_HELD=tok-a", "tok-a") == HeldTokenInEnviron::present);  // no last NUL
        CHECK(held_token_in_environ(std::string(), "tok-a") == HeldTokenInEnviron::no_environment);
        CHECK(held_token_in_environ(std::string(), "") == HeldTokenInEnviron::absent);
    }

#if !defined(_WIN32)
    // Safety invariant: adopt_swap() MUST NEVER kill an unrelated process whose PID is in a job row
    // without matching OS start time + NEXUS_CORE_HELD token!
    {
        // Past execve before any adopt_swap, so that job 202 below is refused for its token (read from a real
        // environment), not for an environment that is not there yet.
        ReadyChild unrelated_child;
        CHECK(spawn_ready_child({}, unrelated_child));
        nexus::core::platform::Process& unrelated = unrelated_child.process;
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
        osp.inherit_environment = false;
        osp.environment = {"NEXUS_CORE_HELD=tok-verified-orphan"};
        // Past execve before adopt_swap reads its /proc/<pid>/environ (Linux): see spawn_ready_child.
        ReadyChild orphan;
        CHECK(spawn_ready_child(osp, orphan));
        const std::int64_t opid = orphan.process.pid();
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
        bool reaped_by_adopt = false;
        const bool orphan_ended = ended_on_its_own(orphan, oex, reaped_by_adopt);
        check::report(orphan_ended, "adopt_swap() terminated the verified orphan (job 210)", __FILE__, __LINE__,
                      "the orphan was still alive after adopt_swap(); the test killed it");
        CHECK(!orphan_ended || reaped_by_adopt || oex.signaled);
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

    // Row 3.9: no count on an AI's declarations. v1.0.80 refused the 33rd (src/sync/ledger.h:59 kMaxOwnedPerAI);
    // v1 main removed it (984a1acd4). 200 from one AI all stand, and survive a reload.
    for (int i = 0; i < 200; ++i) CHECK_OK(reloaded.declare("ada", "job " + std::to_string(i), "+1h", "", oe));
    CHECK(reloaded.list("ada").size() == 200);
    {
        OwnedLedger again(clock, audit, &store);
        CHECK_OK(again.load());
        CHECK(again.list("ada").size() == 200);
    }

    // Automatic nexus_ssh hooks declare + deduplicate + release cleanly.
    OwnedEntry ssh_e;
    CHECK_OK(reloaded.note_ssh_job_started("emma", "vision", "job-99", "ninja -C build", ssh_e));
    CHECK(reloaded.list("emma").size() == 1 && ssh_e.ssh_host == "vision" && ssh_e.ssh_job == "job-99");
    CHECK_OK(reloaded.note_ssh_job_finished("emma", "vision", "job-99"));
    CHECK(reloaded.list("emma").empty());
}

void reserve_failed_save_is_retryable() {
    phase("reserve_failed_save_is_retryable");
    struct FaultStore final : MemoryReserveStore {
        bool fail = false;
        Status save(int capacity, const std::vector<ReserveLease>& leases) override {
            if (fail) return Status{Code::os, 0, "synthetic reserve save failure"};
            return MemoryReserveStore::save(capacity, leases);
        }
    } store;
    ManualClock clock{1700000000};
    AuditLog audit(clock);
    PolicyCaps caps;
    caps.grants.insert({"fixture", "reserve.set"});
    ReservePool pool(clock, audit, &store, &caps);
    ReserveReply reply;
    ReserveRequest req;
    req.owner = "101";
    req.principal = "fixture";
    req.action = "set";
    req.has_slots = true;
    req.slots = 2;
    store.fail = true;
    CHECK_REFUSED(pool.execute(req, reply), Code::os);
    CHECK(pool.capacity() == 1);
    store.fail = false;
    CHECK_OK(pool.execute(req, reply));
    CHECK(pool.capacity() == 2);

    req.action = "acquire";
    req.has_slots = false;
    store.fail = true;
    CHECK_REFUSED(pool.execute(req, reply), Code::os);
    CHECK(pool.active_leases().empty());
    store.fail = false;
    CHECK_OK(pool.execute(req, reply));
    CHECK(reply.has_lease);
    req.lease = reply.your_lease.token;
    const auto expiry = reply.your_lease.expires_unix;

    req.action = "renew";
    clock.advance(60);
    store.fail = true;
    CHECK_REFUSED(pool.execute(req, reply), Code::os);
    const auto original = pool.active_leases();
    CHECK(original.size() == 1 && original.front().expires_unix == expiry);
    store.fail = false;
    CHECK_OK(pool.execute(req, reply));
    CHECK(reply.your_lease.expires_unix == expiry + 60);

    req.action = "release";
    store.fail = true;
    CHECK_REFUSED(pool.execute(req, reply), Code::os);
    const auto pending = pool.active_leases();
    CHECK(pending.size() == 1 && pending.front().token == req.lease);
    store.fail = false;
    CHECK_OK(pool.execute(req, reply));
    CHECK(reply.state == "released" && reply.available == 2);
    CHECK_OK(pool.execute(req, reply));
    CHECK(reply.state == "no_lease");
    ReservePool restored(clock, audit, &store);
    CHECK_OK(restored.load());
    CHECK(restored.capacity() == 2 && restored.active_leases().empty());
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

    // A set response preserves the caller's active lease across a capacity decrease.
    const ReserveLease held = rep.your_lease;
    sr.owner = a1.owner;
    sr.slots = 1;
    CHECK_OK(pool.execute(sr, rep));
    CHECK(rep.state == "configured" && rep.capacity == 1 && rep.available == 0);
    CHECK(rep.has_lease && rep.your_lease.token == held.token && rep.your_lease.slots == 3);
    CHECK(rep.your_lease.expires_unix == held.expires_unix);
    sr.owner = "102";
    sr.slots = 4;
    CHECK_OK(pool.execute(sr, rep));
    CHECK(!rep.has_lease && rep.available == 1);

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
    CHECK(is_protected_root("/", "/Users/person"));
    CHECK(is_protected_root("/Users/person", "/Users/person"));
    CHECK(is_protected_root("/Users", "/Users/person"));
    CHECK(is_protected_root("/Users/person/.nexus/server", "/Users/person"));
    CHECK(is_protected_root("/Users/person/Documents/work", "/Users/person"));
    CHECK(!is_protected_root("/Users/person/NexusWorkspaces/emma", "/Users/person"));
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
    fs::create_directories(root + "/proj/git_with_cmake/.git");
    fs::create_directories(root + "/.nexus-spill-99");
    fs::create_directories(outside);
    {
        std::ofstream(outside + "/secret.txt") << "do-not-delete";
        std::ofstream(root + "/proj/build_old/CMakeCache.txt") << "CMAKE_HOME_DIRECTORY:INTERNAL=" << base << "/src\n";
        std::ofstream(root + "/proj/kept_build/CMakeCache.txt") << "CMAKE_HOME_DIRECTORY:INTERNAL=" << base << "/src\n";
        std::ofstream(root + "/proj/kept_build/.nexus-keep") << "keep\n";
        std::ofstream(root + "/proj/git_with_cmake/CMakeCache.txt")
            << "CMAKE_HOME_DIRECTORY:INTERNAL=" << base << "/other_src\n";
        std::ofstream(root + "/proj/git_with_cmake/important.txt") << "uncommitted-work";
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
    backdate(root + "/proj/git_with_cmake/CMakeCache.txt");
    backdate(root + "/proj/git_with_cmake/important.txt");
    backdate(root + "/proj/git_with_cmake/.git");
    backdate(root + "/proj/git_with_cmake");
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
    // fable-whole.md M23: a git checkout containing CMakeCache.txt MUST classify as Clone, never 24h Build!
    CHECK(fs::exists(root + "/proj/git_with_cmake/important.txt"));
    bool saw_git_as_clone = false;
    for (const HkEntryResult& er : res) {
        if (er.path.find("git_with_cmake") != std::string::npos) {
            CHECK(er.kind == HkKind::Clone);
            CHECK(er.outcome != "removed");
            saw_git_as_clone = true;
        }
    }
    CHECK(saw_git_as_clone);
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

// A job's last words reach its log and ring whole, however its writes fall around its exit and whatever of them the
// redactor holds back: a key that begins as the output ends ("e" and a line end, here on purpose) is held until the end.
void last_words_survive_a_split_write_and_a_held_prefix() {
    phase("last_words_survive_a_split_write_and_a_held_prefix");
    ManualClock clock(1700092000);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PolicyCaps caps;
    TagWallEnforcer wall;
    const std::string secret = "mk_live_post_open_secret_443322";
    nexus::app::vault::Redactor red;
    red.add_secret_view("LIVE", secret);
    red.add_secret_view("KEY", "e\n\x01held-key-tail");
    const std::string text = "live " + secret + " done\n";
    const std::string want = "live <LIVE> done\n";

    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    // The cut: nothing first; inside the secret; after it; inside the last word.
    for (const std::size_t cut : {std::size_t{0}, std::size_t{12}, text.size() - 6, text.size() - 3}) {
        const std::string log_path = "work/last_words.log";
        fs::remove(log_path);
        MemoryJobStore job_store;
        JobManager mgr(held, clock, audit, &job_store, &caps, &wall, nullptr, &red);
        JobSpec sp;
        sp.principal = "worker-ai";
        sp.name = "last-words";
        sp.argv = {self, "job-two-writes", text.substr(0, cut), text.substr(cut)};
        sp.wall.profile_id = "ai-sandbox";
        sp.log_file_path = log_path;
        JobRecord rec;
        CHECK_OK(mgr.submit(sp, rec));
        const auto lent = mgr.lent_handles(rec.id);
        CHECK(!lent.empty() && lent[0]->valid());
        if (lent.empty() || !lent[0]->valid()) return;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        CHECK_OK(nexus::core::platform::write_all(*lent[0], "1\n", 2));
        // The first piece is read while the job runs (its beginning, "live ", is never held back).
        while (cut != 0 && mgr.tail_log(rec.id).empty() && std::chrono::steady_clock::now() < until) {
            CHECK_OK(mgr.poll(rec.id, rec));
        }
        CHECK(rec.state == JobState::running);
        CHECK_OK(nexus::core::platform::write_all(*lent[0], "2\n", 2));
        while (rec.state == JobState::running && std::chrono::steady_clock::now() < until) {
            CHECK_OK(mgr.poll(rec.id, rec));
        }
        CHECK(rec.state == JobState::exited && !rec.log_truncated);
        std::string disk;
        CHECK_OK(nexus::core::platform::read_file(log_path, 65536, disk));
        if (mgr.tail_log(rec.id) != want) {
            std::fprintf(stderr, "cut %zu: the log reads: %s\n", cut, mgr.tail_log(rec.id).c_str());
        }
        CHECK(mgr.tail_log(rec.id) == want);
        CHECK(disk == want);
    }
    CHECK_OK(held.shutdown());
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

void fast_exit_before_lend_records_exit_and_ends_session() {
    phase("fast_exit_before_lend_records_exit_and_ends_session");
    ManualClock clock(1700096000);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PolicyCaps caps;
    TagWallEnforcer wall;
    MemoryEndedWorkStore ended_store;
    EndedWorkTracker ended(clock, audit, &ended_store);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));

    // A) Deterministic fast-exit before lend_into(): WaitBeforeLendJobStore waits on the 2nd upsert
    // (after spawn, before lend_into) until the ungated child exits, forcing submit() into its exited branch.
    {
        struct WaitBeforeLendJobStore final : public JobStore {
            nexus::core::held::Manager& held;
            MemoryJobStore inner;
            int upsert_calls = 0;
            bool waited = false;
            explicit WaitBeforeLendJobStore(nexus::core::held::Manager& h) : held(h) {}
            Status load(std::uint64_t& next_id, std::vector<JobRecord>& records) override {
                return inner.load(next_id, records);
            }
            Status save_next_id(std::uint64_t next_id) override { return inner.save_next_id(next_id); }
            Status upsert(const JobRecord& record) override {
                ++upsert_calls;
                if (upsert_calls == 2 && record.state == JobState::starting && record.held_id != 0) {
                    nexus::core::held::HeldInfo hi;
                    for (;;) {
                        if (Status s = held.poll(record.held_id, hi); !s.ok()) return s;
                        if (hi.record.state == nexus::core::held::State::exited) {
                            waited = true;
                            break;
                        }
                    }
                }
                return inner.upsert(record);
            }
        } wait_store(held);

        JobManager mgr(held, clock, audit, &wait_store, &caps, &wall, &ended);
        JobSpec sp;
        sp.principal = "worker-ai";
        sp.name = "fast-exit-det";
        sp.session_id = "sess-fast-det";
        sp.argv = {self, "job-noise"};
        sp.wall.profile_id = "ai-sandbox";
        sp.log_capacity_bytes = 4096;
        JobRecord rec;
        CHECK_OK(mgr.submit(sp, rec));
        CHECK(wait_store.waited);
        CHECK(rec.state == JobState::exited);
        CHECK(rec.has_exit_status && !rec.exit_status.signaled && rec.exit_status.code == 7);
        CHECK(mgr.lent_handles(rec.id).empty());
        CHECK(mgr.output_handles(rec.id).empty());
        const std::string tail = mgr.tail_log(rec.id);
        CHECK(tail.find("out-alpha") != std::string::npos);
        CHECK(tail.find("err-beta") != std::string::npos);

        const std::string subj = "job-" + std::to_string(rec.id);
        std::uint64_t spawn_seq = 0;
        std::uint64_t exit_seq = 0;
        int exit_count = 0;
        for (const AuditRecord& ar : sink.all()) {
            if (ar.subject == subj && ar.kind == AuditKind::job_spawn && ar.outcome == "ok") {
                spawn_seq = ar.seq;
            }
            if (ar.subject == subj && ar.kind == AuditKind::job_exit && ar.outcome == "exited" &&
                ar.detail == "code=7") {
                exit_seq = ar.seq;
                ++exit_count;
            }
        }
        CHECK(spawn_seq > 0 && exit_seq > spawn_seq && exit_count == 1);

        EndedSessionState es;
        CHECK(ended.inspect("sess-fast-det", es));
        CHECK(!es.live);
        CHECK(es.pending_lines.size() == 1);
        CHECK(es.pending_lines.size() == 1 && es.pending_lines[0].outcome == EndedOutcome::finished_on_own);
        CHECK(es.pending_lines.size() == 1 && es.pending_lines[0].pid == rec.pid);

        // Subsequent poll_all() must not emit duplicate exit audits or ended-work lines.
        CHECK_OK(mgr.poll_all());
        CHECK(ended.inspect("sess-fast-det", es));
        CHECK(!es.live && es.pending_lines.size() == 1);
    }

    // B) Natural ungated fast-exit without store wait hook.
    {
        const std::size_t audits_before = sink.all().size();
        MemoryJobStore plain_store;
        JobManager mgr(held, clock, audit, &plain_store, &caps, &wall, &ended);
        JobSpec sp;
        sp.principal = "worker-ai";
        sp.name = "fast-exit-natural";
        sp.session_id = "sess-fast-natural";
        sp.argv = {self, "job-noise"};
        sp.wall.profile_id = "ai-sandbox";
        sp.log_capacity_bytes = 4096;
        JobRecord rec;
        CHECK_OK(mgr.submit(sp, rec));
        while (rec.state == JobState::running) CHECK_OK(mgr.poll(rec.id, rec));
        CHECK(rec.state == JobState::exited);
        CHECK(rec.has_exit_status && !rec.exit_status.signaled && rec.exit_status.code == 7);
        CHECK(mgr.lent_handles(rec.id).empty());
        CHECK(mgr.output_handles(rec.id).empty());
        const std::string tail = mgr.tail_log(rec.id);
        CHECK(tail.find("out-alpha") != std::string::npos);
        CHECK(tail.find("err-beta") != std::string::npos);

        const std::string subj = "job-" + std::to_string(rec.id);
        const auto all_audits = sink.all();
        int exit_count = 0;
        for (std::size_t i = audits_before; i < all_audits.size(); ++i) {
            const AuditRecord& ar = all_audits[i];
            if (ar.subject == subj && ar.kind == AuditKind::job_exit && ar.outcome == "exited" &&
                ar.detail == "code=7") {
                ++exit_count;
            }
        }
        CHECK(exit_count == 1);

        EndedSessionState es;
        CHECK(ended.inspect("sess-fast-natural", es));
        CHECK(!es.live);
        CHECK(es.pending_lines.size() == 1);
        CHECK(es.pending_lines.size() == 1 && es.pending_lines[0].outcome == EndedOutcome::finished_on_own);
    }

    CHECK_OK(held.shutdown());
}

#if !defined(_WIN32)
void starting_adoption_after_child_exit() {
    ManualClock clock;
    AuditLog audit(clock);
    {
        nexus::core::held::Manager held;
        CHECK_OK(held.open());
        nexus::core::held::Epoch ep1 = 0;
        CHECK_OK(held.begin_app(ep1));

        nexus::core::held::SpawnRequest hreq;
        hreq.kind = "exited-during-starting";
        hreq.argv = {self, "job-noise"};
        hreq.channels.push_back({{0}, std::string(kStdinChannel), {}, {}});
        hreq.channels.push_back({{1}, std::string(kStdoutChannel), {}, {}});
        hreq.channels.push_back({{2}, std::string(kStderrChannel), {}, {}});
        nexus::core::held::HeldInfo hinfo;
        const Status spawned = held.spawn(hreq, hinfo);
        CHECK_OK(spawned);
        if (!spawned.ok()) return;

        // Wait until the held child exits before Engine swap!
        while (hinfo.record.state != nexus::core::held::State::exited) {
            const Status polled = held.poll(hinfo.record.id, hinfo);
            CHECK_OK(polled);
            if (!polled.ok()) return;
        }

        MemoryJobStore jstore;
        JobRecord starting_rec;
        starting_rec.id = 1;
        starting_rec.held_id = hinfo.record.id;
        starting_rec.held_token = hinfo.record.token;
        starting_rec.pid = hinfo.record.pid;
        starting_rec.principal = "emma";
        starting_rec.name = "exited-during-starting";
        starting_rec.wall.profile_id = "ai-sandbox";
        starting_rec.state = JobState::starting;
        starting_rec.session_id = "early-adopt";
        CHECK_OK(jstore.save_next_id(2));
        CHECK_OK(jstore.upsert(starting_rec));

        nexus::core::held::Epoch ep2 = 0;
        CHECK_OK(held.begin_app(ep2));
        MemoryEndedWorkStore ended_store;
        EndedWorkTracker ended(clock, audit, &ended_store);
        JobManager mgr(held, clock, audit, &jstore, nullptr, nullptr, &ended);
        CHECK_OK(mgr.adopt_swap());

        JobRecord adopted;
        CHECK_OK(mgr.get(1, adopted));
        CHECK(adopted.state == JobState::exited && adopted.has_exit_status &&
              !adopted.exit_status.signaled && adopted.exit_status.code == 7);
        const std::string tlog = mgr.tail_log(1);
        CHECK(tlog.find("out-alpha") != std::string::npos && tlog.find("err-beta") != std::string::npos);
        CHECK_OK(mgr.adopt_swap());
        CHECK_OK(mgr.poll_all());
        EndedSessionState ended_session;
        CHECK(ended.inspect("early-adopt", ended_session));
        CHECK(!ended_session.live && ended_session.pending_lines.size() == 1);
        int exits = 0;
        for (const auto& r : audit.entries()) {
            if (r.kind == AuditKind::job_exit && r.outcome == "exited" && r.subject == "job-1") ++exits;
        }
        CHECK(exits == 1);
        CHECK_OK(held.shutdown());
    }
}
#endif

int main(int argc, char** argv) {
    int ch = children::run(argc, argv);
    if (ch >= 0) return ch;
    int hr = run_jobs_helper(argc, argv);
    if (hr >= 0) return hr;

    CHECK_OK(nexus::core::platform::self_path(self));
    if (argc == 2 && std::string(argv[1]) == "--runner-recovery") {
        fast_exit_before_lend_records_exit_and_ends_session();
#if !defined(_WIN32)
        starting_adoption_after_child_exit();
#endif
        return check::finish("app_jobs_runner_recovery");
    }
    fs::remove_all("work");
    fs::create_directories("work");
#if !defined(_WIN32)
    const int before = open_descriptors();
#endif
    audit_append_and_file_persistence();
    walled_job_runner_and_swap_adoption();
    submit_writes_starting_row_before_spawn();
    exit_redaction_before_log_ring_and_disk();
    fast_exit_before_lend_records_exit_and_ends_session();
    last_words_survive_a_split_write_and_a_held_prefix();
#if !defined(_WIN32)
    starting_adoption_after_child_exit();
    wall_plan_channel_never_drained();
#endif
    ended_work_three_step_and_updates();
    timers_cadence_replace_coalesce();
    owned_ledger_and_ssh_hooks();
    reserve_failed_save_is_retryable();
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
