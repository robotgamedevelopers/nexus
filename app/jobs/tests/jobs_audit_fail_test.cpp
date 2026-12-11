// Audited jobs actions fail closed (app/jobs/audit_gate.h): with an audit sink that refuses chosen records, a job is
// never spawned (or is stopped again), a timer is never posted or fired, a declaration is never kept, an ended-work
// notice is never given or confirmed, and nothing is removed by housekeeping. Stops (cancel, release) still happen
// and say their record failed; refusals stand and say so. No sleeps, sockets or network; time is a ManualClock.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <signal.h>
#include <utime.h>
#endif

#include "check.h"
#include "children.h"
#include "jobs/jobs.h"

namespace fs = std::filesystem;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

std::string self;

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// An audit sink that refuses every record `refuse` picks, as a full disk would, and keeps the rest.
class GateSink final : public AuditSink {
public:
    std::function<bool(const AuditRecord&)> refuse;
    int refused = 0;
    Status append(const AuditRecord& record) override {
        if (refuse && refuse(record)) {
            ++refused;
            return Status{Code::os, 28, "audit: write failed (test: disk full)"};
        }
        return inner_.append(record);
    }
    std::vector<AuditRecord> all() const override { return inner_.all(); }
    bool has(AuditKind kind, const std::string& outcome) const {
        for (const AuditRecord& r : inner_.all()) {
            if (r.kind == kind && r.outcome == outcome) return true;
        }
        return false;
    }

private:
    MemoryAuditSink inner_;
};

std::function<bool(const AuditRecord&)> refuse_kind(AuditKind kind, std::string outcome = {}) {
    return [kind, outcome](const AuditRecord& r) { return r.kind == kind && (outcome.empty() || r.outcome == outcome); };
}

class AllCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

class NoCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return false; }
};

JobSpec admin_sleeper() {
    JobSpec spec;
    spec.principal = "admin-seat";
    spec.name = "sleeper";
    spec.argv = {self, "child", "sleep"};
    spec.wall.admin_unwalled = true;
    return spec;
}

void refusal_stands_and_says_its_record_failed() {
    phase("refusal_stands_and_says_its_record_failed");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::capability_refused);
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    NoCaps caps;
    MemoryJobStore store;
    {
        JobManager mgr(held, clock, audit, &store, &caps);
        JobSpec spec = admin_sleeper();
        JobRecord out;
        const Status s = mgr.submit(spec, out);
        CHECK(s.code == Code::invalid);
        CHECK(contains(s.what, "jobs.unwalled capability"));
        CHECK(contains(s.what, "audit not written"));
        CHECK(sink.refused == 1);
        CHECK(held.list().empty());
        CHECK(mgr.list().empty());
    }
    CHECK_OK(held.shutdown());
}

void spawn_not_done_when_intent_unrecorded() {
    phase("spawn_not_done_when_intent_unrecorded");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::job_spawn, "intent");
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    AllCaps caps;
    MemoryJobStore store;
    {
        JobManager mgr(held, clock, audit, &store, &caps);
        JobRecord out;
        const Status s = mgr.submit(admin_sleeper(), out);
        CHECK(!s.ok());
        CHECK(contains(s.what, "job submit: audit not written"));
        CHECK(contains(s.what, "not done"));
        CHECK(held.list().empty());  // nothing was spawned
        CHECK(mgr.list().empty());
        std::uint64_t next = 0;
        std::vector<JobRecord> rows;
        CHECK_OK(store.load(next, rows));
        CHECK(rows.empty());  // not even a starting row
        CHECK(!sink.has(AuditKind::job_spawn, "ok"));

        // The log works again: the same submit runs, with its intent and its outcome recorded.
        sink.refuse = nullptr;
        CHECK_OK(mgr.submit(admin_sleeper(), out));
        CHECK(out.state == JobState::running);
        CHECK(sink.has(AuditKind::job_spawn, "intent") && sink.has(AuditKind::job_spawn, "ok"));
        JobRecord cancelled;
        CHECK_OK(mgr.cancel(out.id, cancelled));
    }
    CHECK_OK(held.shutdown());
}

void spawn_rolled_back_when_outcome_unrecorded() {
    phase("spawn_rolled_back_when_outcome_unrecorded");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::job_spawn, "ok");
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    AllCaps caps;
    MemoryJobStore store;
    {
        JobManager mgr(held, clock, audit, &store, &caps);
        JobRecord out;
        const Status s = mgr.submit(admin_sleeper(), out);
        CHECK(!s.ok());
        CHECK(contains(s.what, "rolled back"));
        CHECK(mgr.list().empty());  // the manager holds no job
        std::uint64_t next = 0;
        std::vector<JobRecord> rows;
        CHECK_OK(store.load(next, rows));
        CHECK(rows.size() == 1 && rows[0].state == JobState::lost);
#if !defined(_WIN32)
        CHECK(rows[0].pid > 1);
        CHECK(::kill(static_cast<pid_t>(rows[0].pid), 0) != 0 && errno == ESRCH);  // the child is gone
#endif
        for (const auto& h : held.list()) CHECK(h.record.state != nexus::core::held::State::running);
    }
    CHECK_OK(held.shutdown());
}

// A job store that, when the spawned job's pid is first saved, waits (polling held, no sleep) until the job has
// exited: the job is then already exited when it is lent, as a fast job may be.
class ExitBeforeLendStore final : public JobStore {
public:
    MemoryJobStore inner;
    nexus::core::held::Manager* held = nullptr;
    Status load(std::uint64_t& next_id, std::vector<JobRecord>& records) override { return inner.load(next_id, records); }
    Status save_next_id(std::uint64_t next_id) override { return inner.save_next_id(next_id); }
    Status upsert(const JobRecord& record) override {
        if (held != nullptr && record.state == JobState::starting && record.held_id != 0) {
            nexus::core::held::HeldInfo hi;
            while (held->poll(record.held_id, hi).ok() && hi.record.state != nexus::core::held::State::exited) {
            }
        }
        return inner.upsert(record);
    }
};

void fast_job_stays_exited_when_spawn_unrecorded() {
    phase("fast_job_stays_exited_when_spawn_unrecorded");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::job_spawn, "ok");
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    AllCaps caps;
    ExitBeforeLendStore store;
    store.held = &held;
    {
        JobManager mgr(held, clock, audit, &store, &caps);
        JobSpec spec = admin_sleeper();
        spec.argv = {self, "child", "exit", "5"};
        JobRecord out;
        const Status s = mgr.submit(spec, out);
        // It ran and finished: it stays exited with its code (not lost), and the failed record is told beside it.
        CHECK(!s.ok() && contains(s.what, "job submit: done, but its outcome audit record was not written"));
        CHECK(out.state == JobState::exited && out.has_exit_status && out.exit_status.code == 5);
        JobRecord now;
        CHECK_OK(mgr.get(out.id, now));
        CHECK(now.state == JobState::exited);
        std::uint64_t next = 0;
        std::vector<JobRecord> rows;
        CHECK_OK(store.inner.load(next, rows));
        CHECK(rows.size() == 1 && rows[0].state == JobState::exited);
    }
    CHECK_OK(held.shutdown());
}

void cancel_is_never_held_back() {
    phase("cancel_is_never_held_back");
    ManualClock clock{1700000000};
    GateSink sink;
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    AllCaps caps;
    MemoryJobStore store;
    {
        JobManager mgr(held, clock, audit, &store, &caps);
        JobRecord out;
        CHECK_OK(mgr.submit(admin_sleeper(), out));
        sink.refuse = refuse_kind(AuditKind::job_cancel);
        JobRecord cancelled;
        const Status s = mgr.cancel(out.id, cancelled);
        CHECK(!s.ok() && contains(s.what, "job cancel: done, but its outcome audit record was not written"));
        CHECK(cancelled.state == JobState::cancelled);
        JobRecord now;
        CHECK_OK(mgr.get(out.id, now));
        CHECK(now.state == JobState::cancelled);
    }
    CHECK_OK(held.shutdown());
}

void timer_post_rolled_back() {
    phase("timer_post_rolled_back");
    ManualClock clock{1700000000};
    GateSink sink;
    AuditLog audit(clock, &sink);
    MemoryTimerStore store;
    TimerWheel wheel(clock, audit, &store);
    CHECK_OK(wheel.load());
    TimerSpec spec;
    spec.owner = "emma";
    spec.key = "ci-watch";
    spec.message = "check CI";
    spec.in_seconds = 600;
    TimerEntry first;
    CHECK_OK(wheel.post(spec, first));

    // A replacement whose record fails: the new timer is not posted and the old one stands again.
    sink.refuse = refuse_kind(AuditKind::timer_post);
    spec.in_seconds = 1200;
    TimerEntry second;
    const Status s = wheel.post(spec, second);
    CHECK(!s.ok() && contains(s.what, "timer post: audit not written") && contains(s.what, "rolled back"));
    int active = 0;
    for (const TimerEntry& t : wheel.list("emma")) {
        if (!t.cancelled && !t.replaced && t.next_due_unix != 0) {
            ++active;
            CHECK(t.id == first.id && t.next_due_unix == first.next_due_unix);
        }
    }
    CHECK(active == 1);

    // After a reload the store says the same.
    TimerWheel reloaded(clock, audit, &store);
    CHECK_OK(reloaded.load());
    active = 0;
    for (const TimerEntry& t : reloaded.list("emma")) {
        if (!t.cancelled && !t.replaced && t.next_due_unix != 0) ++active;
    }
    CHECK(active == 1);
}

void timer_fire_waits_for_its_record() {
    phase("timer_fire_waits_for_its_record");
    ManualClock clock{1700000000};
    GateSink sink;
    AuditLog audit(clock, &sink);
    MemoryTimerStore store;
    TimerWheel wheel(clock, audit, &store);
    CHECK_OK(wheel.load());
    TimerSpec spec;
    spec.owner = "emma";
    spec.message = "wake";
    spec.in_seconds = 300;
    TimerEntry posted;
    CHECK_OK(wheel.post(spec, posted));
    clock.advance(301);

    sink.refuse = refuse_kind(AuditKind::timer_fire);
    std::vector<TimerEntry> delivered;
    const Status s = wheel.step("emma", false, delivered);
    CHECK(!s.ok() && contains(s.what, "timer fire: audit not written"));
    CHECK(delivered.empty());  // no wake given
    std::uint64_t next = 0;
    std::vector<TimerEntry> timers;
    std::vector<TimerReceipt> receipts;
    CHECK_OK(store.load(next, timers, receipts));
    CHECK(receipts.empty());  // and none counted as given

    // The log works again: the wake fires once, on the next step.
    sink.refuse = nullptr;
    CHECK_OK(wheel.step("emma", false, delivered));
    CHECK(delivered.size() == 1 && delivered[0].id == posted.id);
    CHECK_OK(wheel.step("emma", false, delivered));
    CHECK(delivered.empty());
}

void timer_cancel_is_never_held_back() {
    phase("timer_cancel_is_never_held_back");
    ManualClock clock{1700000000};
    GateSink sink;
    AuditLog audit(clock, &sink);
    TimerWheel wheel(clock, audit);
    CHECK_OK(wheel.load());
    TimerSpec spec;
    spec.owner = "emma";
    spec.key = "k";
    spec.message = "m";
    spec.in_seconds = 300;
    TimerEntry posted;
    CHECK_OK(wheel.post(spec, posted));
    sink.refuse = refuse_kind(AuditKind::timer_cancel);
    const Status s = wheel.cancel(posted.id);
    CHECK(!s.ok() && contains(s.what, "timer cancel: done"));
    CHECK(wheel.list("emma").at(0).cancelled);
}

void own_declare_rolled_back_release_not_held() {
    phase("own_declare_rolled_back_release_not_held");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::own_declare);
    AuditLog audit(clock, &sink);
    MemoryOwnedStore store;
    OwnedLedger ledger(clock, audit, &store);
    CHECK_OK(ledger.load());
    OwnedEntry out;
    const Status s = ledger.declare("emma", "bench run", "+90m", "kill it", out);
    CHECK(!s.ok() && contains(s.what, "nexus_own declare: audit not written") && contains(s.what, "rolled back"));
    CHECK(ledger.list("emma").empty());
    OwnedLedger reloaded(clock, audit, &store);
    CHECK_OK(reloaded.load());
    CHECK(reloaded.list("emma").empty());

    sink.refuse = nullptr;
    CHECK_OK(ledger.declare("emma", "bench run", "+90m", "kill it", out));
    sink.refuse = refuse_kind(AuditKind::own_release);
    const Status r = ledger.release("emma", out.id);
    CHECK(!r.ok() && contains(r.what, "nexus_own release: done"));
    CHECK(ledger.list("emma").empty());
}

void ended_notice_not_given_or_confirmed_unrecorded() {
    phase("ended_notice_not_given_or_confirmed_unrecorded");
    ManualClock clock{1700000000};
    GateSink sink;
    AuditLog audit(clock, &sink);
    MemoryEndedWorkStore store;
    EndedWorkTracker tracker(clock, audit, &store);
    CHECK_OK(tracker.start_session("s1"));
    EndedWorkLine line;
    line.label = "build";
    line.pid = 4242;
    line.at_unix = clock.now_seconds();
    CHECK_OK(tracker.note_session_ended("s1", {line}));
    EndedSessionState before;
    CHECK(tracker.inspect("s1", before));

    sink.refuse = refuse_kind(AuditKind::ended_notice, "written");
    std::uint64_t id = 0;
    std::string block;
    bool has = false;
    const Status w = tracker.write_notice("s1", id, block, has);
    CHECK(!w.ok() && contains(w.what, "ended-work notice: audit not written") && contains(w.what, "rolled back"));
    CHECK(!has && block.empty() && id == 0);
    EndedSessionState after;
    CHECK(tracker.inspect("s1", after));
    CHECK(after.carried_notice_id == 0 && after.active_notice_id == before.active_notice_id);
    CHECK(after.pending_lines.size() == before.pending_lines.size());
    // And the store holds the state from before.
    EndedWorkTracker reloaded(clock, audit, &store);
    CHECK_OK(reloaded.load());
    EndedSessionState stored;
    CHECK(reloaded.inspect("s1", stored));
    CHECK(stored.carried_notice_id == 0 && stored.pending_lines.size() == before.pending_lines.size());

    // Written and arrived; the confirmation's record fails, so the lines are kept.
    sink.refuse = nullptr;
    CHECK_OK(tracker.write_notice("s1", id, block, has));
    CHECK(has && id != 0);
    CHECK_OK(tracker.mark_pipe_arrived("s1"));
    sink.refuse = refuse_kind(AuditKind::ended_notice, "confirmed");
    const Status c = tracker.confirm_notice("s1", id);
    CHECK(!c.ok() && contains(c.what, "ended-work confirm: audit not written"));
    CHECK(tracker.inspect("s1", after));
    CHECK(after.pending_lines.size() == before.pending_lines.size() && after.carried_notice_id == id && after.arrived);
    sink.refuse = nullptr;
    CHECK_OK(tracker.confirm_notice("s1", id));
    CHECK(tracker.inspect("s1", after));
    CHECK(after.pending_lines.empty());
}

void exit_unrecorded_keeps_the_exit() {
    phase("exit_unrecorded_keeps_the_exit");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::job_exit, "exited");
    AuditLog audit(clock, &sink);
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    AllCaps caps;
    MemoryJobStore store;
    {
        JobManager mgr(held, clock, audit, &store, &caps);
        JobSpec spec = admin_sleeper();
        spec.argv = {self, "audit-helper", "line-exit", "7"};  // runs until it reads a line: still running at lend
        JobRecord rec;
        CHECK_OK(mgr.submit(spec, rec));
        CHECK(rec.state == JobState::running);
        const auto lent = mgr.lent_handles(rec.id);
        CHECK(!lent.empty() && lent[0] != nullptr);
        if (!lent.empty() && lent[0] != nullptr) {
            CHECK_OK(nexus::core::platform::write_all(*lent[0], "go\n", 3));
        }
        Status ps;
        while (rec.state == JobState::running) {
            ps = mgr.poll(rec.id, rec);
            if (!ps.ok()) break;
        }
        // The exit stands, with its code; the failed record is told beside it, recognisably.
        CHECK(rec.state == JobState::exited && rec.has_exit_status && rec.exit_status.code == 7);
        CHECK(!ps.ok() && contains(ps.what, "job exit: done, but its outcome audit record was not written"));
        CHECK(sink.refused == 1);
        JobRecord again;
        CHECK_OK(mgr.get(rec.id, again));
        CHECK(again.state == JobState::exited && again.exit_status.code == 7);
        CHECK_OK(mgr.poll(rec.id, again));  // told once
    }
    CHECK_OK(held.shutdown());
}

// An owned store whose remove fails: the declaration's rollback cannot be done.
class NoRemoveOwnedStore final : public OwnedStore {
public:
    MemoryOwnedStore inner;
    Status load(std::uint64_t& next_id, std::vector<OwnedEntry>& entries) override { return inner.load(next_id, entries); }
    Status save_meta(std::uint64_t next_id) override { return inner.save_meta(next_id); }
    Status upsert(const OwnedEntry& entry) override { return inner.upsert(entry); }
    Status remove(const std::string&, const std::string&) override {
        return Status{Code::os, 5, "owned store: remove failed (test)"};
    }
};

void failed_rollback_is_not_called_rolled_back() {
    phase("failed_rollback_is_not_called_rolled_back");
    ManualClock clock{1700000000};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::own_declare);
    AuditLog audit(clock, &sink);
    NoRemoveOwnedStore store;
    OwnedLedger ledger(clock, audit, &store);
    CHECK_OK(ledger.load());
    OwnedEntry out;
    const Status s = ledger.declare("emma", "bench run", "+90m", "kill it", out);
    CHECK(!s.ok());
    CHECK(contains(s.what, "rollback failed (owned store: remove failed (test))"));
    CHECK(!contains(s.what, "rolled back"));
}

void audit_errors_name_no_server_path() {
    phase("audit_errors_name_no_server_path");
    ManualClock clock{1700000000};
    const std::string path = fs::absolute("work/no-such-dir/secret-place/audit.tsv").string();
    FileAuditSink sink(path);
    AuditLog audit(clock, &sink);
    OwnedLedger ledger(clock, audit);
    CHECK_OK(ledger.load());
    OwnedEntry out;
    const Status s = ledger.declare("emma", "bench run", "+90m", "kill it", out);
    CHECK(!s.ok());
    CHECK(contains(s.what, "nexus_own declare: audit not written (audit: cannot open the audit log); rolled back"));
    CHECK(!contains(s.what, "secret-place"));
}

#if !defined(_WIN32)
void housekeeping_removes_nothing_unrecorded() {
    phase("housekeeping_removes_nothing_unrecorded");
    const std::string base = fs::absolute("work/hk").string();
    const std::string root = base + "/root";
    fs::create_directories(root + "/proj/build_old");
    fs::create_directories(base + "/src");
    fs::create_directories(base + "/fake_home");
    std::ofstream(root + "/proj/build_old/CMakeCache.txt") << "CMAKE_HOME_DIRECTORY:INTERNAL=" << base << "/src\n";
    const std::int64_t now = 1700200000;
    const struct utimbuf old_times{static_cast<time_t>(now - 48 * 3600), static_cast<time_t>(now - 48 * 3600)};
    ::utime((root + "/proj/build_old/CMakeCache.txt").c_str(), &old_times);
    ::utime((root + "/proj/build_old").c_str(), &old_times);

    ManualClock clock{now};
    GateSink sink;
    sink.refuse = refuse_kind(AuditKind::housekeep_step, "intent");
    AuditLog audit(clock, &sink);
    auto hkfs = make_posix_housekeep_fs({}, {root});
    Housekeeper hk(clock, audit, *hkfs);
    HkSettings st;
    st.home = base + "/fake_home";
    st.roots = {root};
    std::vector<HkEntryResult> res;
    CHECK_OK(hk.run(st, "timer", res));
    CHECK(fs::exists(root + "/proj/build_old/CMakeCache.txt"));  // nothing removed
    bool saw = false;
    for (const HkEntryResult& r : res) {
        if (contains(r.path, "build_old")) {
            saw = true;
            CHECK(r.outcome == "kept" && contains(r.reason, "audit not written"));
        }
    }
    CHECK(saw);
    CHECK(!sink.has(AuditKind::housekeep_step, "removed"));

    // The log works again: the same run removes it, intent first.
    sink.refuse = nullptr;
    CHECK_OK(hk.run(st, "timer", res));
    CHECK(!fs::exists(root + "/proj/build_old"));
    CHECK(sink.has(AuditKind::housekeep_step, "intent") && sink.has(AuditKind::housekeep_step, "removed"));
}
#endif

}  // namespace

int main(int argc, char** argv) {
    int ch = children::run(argc, argv);
    if (ch >= 0) return ch;
    if (argc >= 4 && std::string(argv[1]) == "audit-helper" && std::string(argv[2]) == "line-exit") {
        std::string line;
        std::getline(std::cin, line);
        return std::atoi(argv[3]);
    }
    CHECK_OK(nexus::core::platform::self_path(self));
    fs::remove_all("work");
    fs::create_directories("work");
    refusal_stands_and_says_its_record_failed();
    spawn_not_done_when_intent_unrecorded();
    spawn_rolled_back_when_outcome_unrecorded();
    fast_job_stays_exited_when_spawn_unrecorded();
    cancel_is_never_held_back();
    timer_post_rolled_back();
    timer_fire_waits_for_its_record();
    timer_cancel_is_never_held_back();
    own_declare_rolled_back_release_not_held();
    ended_notice_not_given_or_confirmed_unrecorded();
    exit_unrecorded_keeps_the_exit();
    failed_rollback_is_not_called_rolled_back();
    audit_errors_name_no_server_path();
#if !defined(_WIN32)
    housekeeping_removes_nothing_unrecorded();
#endif
    fs::remove_all("work");
    return check::finish("app_jobs_audit_fail_test");
}
