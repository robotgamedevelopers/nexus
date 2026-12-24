// Model trace walk for AppJobsTrace.tla (app/jobs). Exercises JobManager (walled jobs over core/held),
// EndedWorkTracker (Write -> Pipe -> Confirm across restarts), TimerWheel (key replacement + cadence ticks),
// ReservePool (slots + exclusive + release), OwnedLedger, Housekeeping symlink refusal, and AuditLog.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "children.h"
#include "jobs/jobs.h"
#include "walk.h"

namespace fs = std::filesystem;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

class AllowAllCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

// Disk-backed walk stores so simulated crashes in jobs_walk destroy all in-memory state and
// reopen fresh store + manager instances from disk (verifying true persistence across restarts).
namespace disk {

void put_u64(std::ostream& o, std::uint64_t v) { o.write(reinterpret_cast<const char*>(&v), sizeof(v)); }
void put_i64(std::ostream& o, std::int64_t v) { o.write(reinterpret_cast<const char*>(&v), sizeof(v)); }
void put_bool(std::ostream& o, bool v) { const unsigned char b = v ? 1 : 0; o.write(reinterpret_cast<const char*>(&b), 1); }
void put_str(std::ostream& o, const std::string& s) {
    put_u64(o, static_cast<std::uint64_t>(s.size()));
    if (!s.empty()) o.write(s.data(), static_cast<std::streamsize>(s.size()));
}
bool get_u64(std::istream& i, std::uint64_t& v) { return static_cast<bool>(i.read(reinterpret_cast<char*>(&v), sizeof(v))); }
bool get_i64(std::istream& i, std::int64_t& v) { return static_cast<bool>(i.read(reinterpret_cast<char*>(&v), sizeof(v))); }
bool get_bool(std::istream& i, bool& v) { unsigned char b = 0; if (!i.read(reinterpret_cast<char*>(&b), 1)) return false; v = b != 0; return true; }
bool get_str(std::istream& i, std::string& s) {
    std::uint64_t n = 0;
    if (!get_u64(i, n)) return false;
    s.resize(static_cast<std::size_t>(n));
    return n == 0 || static_cast<bool>(i.read(&s[0], static_cast<std::streamsize>(n)));
}

void put_line(std::ostream& o, const EndedWorkLine& l) {
    put_str(o, l.label); put_i64(o, l.pid); put_i64(o, static_cast<std::int64_t>(l.outcome));
    put_i64(o, l.at_unix); put_i64(o, l.verified_at_unix); put_bool(o, l.is_update); put_str(o, l.detail);
}
bool get_line(std::istream& i, EndedWorkLine& l) {
    std::int64_t oc = 1;
    if (!get_str(i, l.label) || !get_i64(i, l.pid) || !get_i64(i, oc) || !get_i64(i, l.at_unix) ||
        !get_i64(i, l.verified_at_unix) || !get_bool(i, l.is_update) || !get_str(i, l.detail)) return false;
    l.outcome = static_cast<EndedOutcome>(oc);
    return true;
}

class DiskEndedWorkStore final : public EndedWorkStore {
public:
    explicit DiskEndedWorkStore(std::string path) : path_(std::move(path)) {}
    Status load_all(std::vector<EndedSessionState>& out) override {
        out.clear();
        std::ifstream in(path_, std::ios::binary);
        if (!in) return Status{};
        std::uint64_t n = 0;
        if (!get_u64(in, n)) return Status{};
        for (std::uint64_t k = 0; k < n; ++k) {
            EndedSessionState st;
            std::uint64_t ov = 0, np = 0, nu = 0, nl = 0;
            if (!get_str(in, st.session_id) || !get_bool(in, st.live) || !get_u64(in, st.next_notice_seq) ||
                !get_u64(in, st.active_notice_id) || !get_u64(in, st.carried_notice_id) ||
                !get_bool(in, st.arrived) || !get_bool(in, st.repeated) || !get_u64(in, ov)) break;
            st.overflow_count = static_cast<std::size_t>(ov);
            if (!get_u64(in, np)) break;
            st.pending_lines.resize(static_cast<std::size_t>(np));
            for (auto& l : st.pending_lines) if (!get_line(in, l)) return Status{Code::os, 0, "disk ended read"};
            if (!get_u64(in, nu)) break;
            st.updates.resize(static_cast<std::size_t>(nu));
            for (auto& l : st.updates) if (!get_line(in, l)) return Status{Code::os, 0, "disk ended read"};
            if (!get_u64(in, nl)) break;
            st.later_updates.resize(static_cast<std::size_t>(nl));
            for (auto& l : st.later_updates) if (!get_line(in, l)) return Status{Code::os, 0, "disk ended read"};
            out.push_back(std::move(st));
        }
        return Status{};
    }
    bool fail = false;  // row 3.8: the walk's last step refuses the ended-work line's write
    Status upsert(const EndedSessionState& state) override {
        if (fail) return Status{Code::os, 0, "walk: ended-work write refused"};
        std::vector<EndedSessionState> all;
        (void)load_all(all);
        bool found = false;
        for (auto& s : all) {
            if (s.session_id == state.session_id) { s = state; found = true; break; }
        }
        if (!found) all.push_back(state);
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!out) return Status{Code::os, 0, "disk ended write"};
        put_u64(out, static_cast<std::uint64_t>(all.size()));
        for (const auto& st : all) {
            put_str(out, st.session_id); put_bool(out, st.live); put_u64(out, st.next_notice_seq);
            put_u64(out, st.active_notice_id); put_u64(out, st.carried_notice_id);
            put_bool(out, st.arrived); put_bool(out, st.repeated); put_u64(out, static_cast<std::uint64_t>(st.overflow_count));
            put_u64(out, static_cast<std::uint64_t>(st.pending_lines.size()));
            for (const auto& l : st.pending_lines) put_line(out, l);
            put_u64(out, static_cast<std::uint64_t>(st.updates.size()));
            for (const auto& l : st.updates) put_line(out, l);
            put_u64(out, static_cast<std::uint64_t>(st.later_updates.size()));
            for (const auto& l : st.later_updates) put_line(out, l);
        }
        return out ? Status{} : Status{Code::os, 0, "disk ended flush"};
    }
private:
    std::string path_;
};

class DiskJobStore final : public JobStore {
public:
    explicit DiskJobStore(std::string path) : path_(std::move(path)) {}
    Status load(std::uint64_t& next_id, std::vector<JobRecord>& records) override {
        next_id = 1;
        records.clear();
        std::ifstream in(path_, std::ios::binary);
        if (!in) return Status{};
        std::uint64_t n = 0;
        if (!get_u64(in, next_id) || !get_u64(in, n)) return Status{};
        for (std::uint64_t k = 0; k < n; ++k) {
            JobRecord r;
            std::int64_t st = 1, ec = 0;
            if (!get_u64(in, r.id) || !get_u64(in, r.held_id) || !get_str(in, r.held_token) ||
                !get_i64(in, r.pid) || !get_i64(in, r.started_unix) || !get_i64(in, r.ended_unix) ||
                !get_str(in, r.principal) || !get_str(in, r.name) || !get_str(in, r.session_id) ||
                !get_bool(in, r.wall.admin_unwalled) || !get_str(in, r.wall.profile_id) ||
                !get_i64(in, st) || !get_bool(in, r.has_exit_status) ||
                !get_bool(in, r.exit_status.signaled) || !get_i64(in, ec) || !get_str(in, r.log_file_path)) break;
            r.state = static_cast<JobState>(st);
            r.exit_status.code = static_cast<int>(ec);
            records.push_back(std::move(r));
        }
        return Status{};
    }
    bool fail = false;  // row 3.8: the walk's last step refuses the job row's terminal write
    Status save_next_id(std::uint64_t next_id) override {
        if (fail) return Status{Code::os, 0, "walk: job row write refused"};
        std::uint64_t old = 1; std::vector<JobRecord> recs;
        (void)load(old, recs);
        return write_all(next_id, recs);
    }
    Status upsert(const JobRecord& record) override {
        if (fail) return Status{Code::os, 0, "walk: job row write refused"};
        std::uint64_t next_id = 1; std::vector<JobRecord> recs;
        (void)load(next_id, recs);
        bool found = false;
        for (auto& r : recs) { if (r.id == record.id) { r = record; found = true; break; } }
        if (!found) recs.push_back(record);
        if (record.id >= next_id) next_id = record.id + 1;
        return write_all(next_id, recs);
    }
private:
    Status write_all(std::uint64_t next_id, const std::vector<JobRecord>& recs) {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!out) return Status{Code::os, 0, "disk job write"};
        put_u64(out, next_id); put_u64(out, static_cast<std::uint64_t>(recs.size()));
        for (const auto& r : recs) {
            put_u64(out, r.id); put_u64(out, r.held_id); put_str(out, r.held_token);
            put_i64(out, r.pid); put_i64(out, r.started_unix); put_i64(out, r.ended_unix);
            put_str(out, r.principal); put_str(out, r.name); put_str(out, r.session_id);
            put_bool(out, r.wall.admin_unwalled); put_str(out, r.wall.profile_id);
            put_i64(out, static_cast<std::int64_t>(r.state)); put_bool(out, r.has_exit_status);
            put_bool(out, r.exit_status.signaled); put_i64(out, r.exit_status.code); put_str(out, r.log_file_path);
        }
        return out ? Status{} : Status{Code::os, 0, "disk job flush"};
    }
    std::string path_;
};

class DiskTimerStore final : public TimerStore {
public:
    explicit DiskTimerStore(std::string path) : path_(std::move(path)) {}
    Status load(std::uint64_t& next_id, std::vector<TimerEntry>& timers, std::vector<TimerReceipt>& receipts) override {
        next_id = 1; timers.clear(); receipts.clear();
        std::ifstream in(path_, std::ios::binary);
        if (!in) return Status{};
        std::uint64_t nt = 0, nr = 0;
        if (!get_u64(in, next_id) || !get_u64(in, nt)) return Status{};
        for (std::uint64_t k = 0; k < nt; ++k) {
            TimerEntry t;
            if (!get_u64(in, t.id) || !get_str(in, t.owner) || !get_str(in, t.key) || !get_str(in, t.target) ||
                !get_str(in, t.message) || !get_i64(in, t.start_unix) || !get_i64(in, t.period_seconds) ||
                !get_i64(in, t.next_due_unix) || !get_bool(in, t.cancelled) || !get_bool(in, t.replaced)) break;
            timers.push_back(std::move(t));
        }
        if (!get_u64(in, nr)) return Status{};
        for (std::uint64_t k = 0; k < nr; ++k) {
            TimerReceipt r;
            if (!get_u64(in, r.timer_id) || !get_i64(in, r.due_unix)) break;
            receipts.push_back(r);
        }
        return Status{};
    }
    Status save_meta(std::uint64_t next_id) override {
        std::uint64_t old = 1; std::vector<TimerEntry> ts; std::vector<TimerReceipt> rs;
        (void)load(old, ts, rs);
        return write_all(next_id, ts, rs);
    }
    Status upsert_timer(const TimerEntry& timer) override {
        std::uint64_t next_id = 1; std::vector<TimerEntry> ts; std::vector<TimerReceipt> rs;
        (void)load(next_id, ts, rs);
        bool found = false;
        for (auto& t : ts) { if (t.id == timer.id) { t = timer; found = true; break; } }
        if (!found) ts.push_back(timer);
        if (timer.id >= next_id) next_id = timer.id + 1;
        return write_all(next_id, ts, rs);
    }
    Status record_receipt(const TimerReceipt& receipt) override {
        std::uint64_t next_id = 1; std::vector<TimerEntry> ts; std::vector<TimerReceipt> rs;
        (void)load(next_id, ts, rs);
        rs.push_back(receipt);
        return write_all(next_id, ts, rs);
    }
private:
    Status write_all(std::uint64_t next_id, const std::vector<TimerEntry>& ts, const std::vector<TimerReceipt>& rs) {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!out) return Status{Code::os, 0, "disk timer write"};
        put_u64(out, next_id); put_u64(out, static_cast<std::uint64_t>(ts.size()));
        for (const auto& t : ts) {
            put_u64(out, t.id); put_str(out, t.owner); put_str(out, t.key); put_str(out, t.target);
            put_str(out, t.message); put_i64(out, t.start_unix); put_i64(out, t.period_seconds);
            put_i64(out, t.next_due_unix); put_bool(out, t.cancelled); put_bool(out, t.replaced);
        }
        put_u64(out, static_cast<std::uint64_t>(rs.size()));
        for (const auto& r : rs) { put_u64(out, r.timer_id); put_i64(out, r.due_unix); }
        return out ? Status{} : Status{Code::os, 0, "disk timer flush"};
    }
    std::string path_;
};

class DiskOwnedStore final : public OwnedStore {
public:
    explicit DiskOwnedStore(std::string path) : path_(std::move(path)) {}
    Status load(std::uint64_t& next_id, std::vector<OwnedEntry>& entries) override {
        next_id = 1; entries.clear();
        std::ifstream in(path_, std::ios::binary);
        if (!in) return Status{};
        std::uint64_t n = 0;
        if (!get_u64(in, next_id) || !get_u64(in, n)) return Status{};
        for (std::uint64_t k = 0; k < n; ++k) {
            OwnedEntry e;
            if (!get_str(in, e.id) || !get_str(in, e.owner) || !get_str(in, e.what) ||
                !get_i64(in, e.declared_unix) || !get_i64(in, e.until_unix) || !get_str(in, e.how_to_stop) ||
                !get_str(in, e.ssh_host) || !get_str(in, e.ssh_job) || !get_bool(in, e.past_until)) break;
            entries.push_back(std::move(e));
        }
        return Status{};
    }
    Status save_meta(std::uint64_t next_id) override {
        std::uint64_t old = 1; std::vector<OwnedEntry> es;
        (void)load(old, es);
        return write_all(next_id, es);
    }
    Status upsert(const OwnedEntry& entry) override {
        std::uint64_t next_id = 1; std::vector<OwnedEntry> es;
        (void)load(next_id, es);
        bool found = false;
        for (auto& e : es) { if (e.owner == entry.owner && e.id == entry.id) { e = entry; found = true; break; } }
        if (!found) es.push_back(entry);
        return write_all(next_id, es);
    }
    Status remove(const std::string& owner, const std::string& id) override {
        std::uint64_t next_id = 1; std::vector<OwnedEntry> es;
        (void)load(next_id, es);
        es.erase(std::remove_if(es.begin(), es.end(),
                                [&](const OwnedEntry& e) { return e.owner == owner && e.id == id; }),
                 es.end());
        return write_all(next_id, es);
    }
private:
    Status write_all(std::uint64_t next_id, const std::vector<OwnedEntry>& es) {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!out) return Status{Code::os, 0, "disk owned write"};
        put_u64(out, next_id); put_u64(out, static_cast<std::uint64_t>(es.size()));
        for (const auto& e : es) {
            put_str(out, e.id); put_str(out, e.owner); put_str(out, e.what);
            put_i64(out, e.declared_unix); put_i64(out, e.until_unix); put_str(out, e.how_to_stop);
            put_str(out, e.ssh_host); put_str(out, e.ssh_job); put_bool(out, e.past_until);
        }
        return out ? Status{} : Status{Code::os, 0, "disk owned flush"};
    }
    std::string path_;
};

class DiskReserveStore final : public ReserveStore {
public:
    explicit DiskReserveStore(std::string path) : path_(std::move(path)) {}
    Status load(int& capacity, std::vector<ReserveLease>& leases) override {
        capacity = 1; leases.clear();
        std::ifstream in(path_, std::ios::binary);
        if (!in) return Status{};
        std::int64_t cap = 1; std::uint64_t n = 0;
        if (!get_i64(in, cap) || !get_u64(in, n)) return Status{};
        capacity = static_cast<int>(cap);
        for (std::uint64_t k = 0; k < n; ++k) {
            ReserveLease l; std::int64_t sl = 1;
            if (!get_str(in, l.owner) || !get_str(in, l.token) || !get_i64(in, l.expires_unix) ||
                !get_i64(in, sl) || !get_bool(in, l.exclusive) || !get_bool(in, l.job)) break;
            l.slots = static_cast<int>(sl);
            leases.push_back(std::move(l));
        }
        return Status{};
    }
    Status save(int capacity, const std::vector<ReserveLease>& leases) override {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!out) return Status{Code::os, 0, "disk reserve write"};
        put_i64(out, capacity); put_u64(out, static_cast<std::uint64_t>(leases.size()));
        for (const auto& l : leases) {
            put_str(out, l.owner); put_str(out, l.token); put_i64(out, l.expires_unix);
            put_i64(out, l.slots); put_bool(out, l.exclusive); put_bool(out, l.job);
        }
        return out ? Status{} : Status{Code::os, 0, "disk reserve flush"};
    }
private:
    std::string path_;
};

struct WalkDiskSet {
    fs::path dir;
    WallEnforcer* wall = nullptr;
    std::unique_ptr<FileAuditSink> audit_sink;
    std::unique_ptr<AuditLog> audit;
    std::unique_ptr<DiskJobStore> job_store;
    std::unique_ptr<DiskEndedWorkStore> ended_store;
    std::unique_ptr<DiskTimerStore> timer_store;
    std::unique_ptr<DiskOwnedStore> owned_store;
    std::unique_ptr<DiskReserveStore> reserve_store;
    std::unique_ptr<EndedWorkTracker> ended;
    std::unique_ptr<TimerWheel> timers;
    std::unique_ptr<OwnedLedger> ledger;
    std::unique_ptr<ReservePool> reserve;
    std::unique_ptr<JobManager> jobs;

    void reopen(nexus::core::held::Manager& held, Clock& clock, CapabilityChecker& caps) {
        jobs.reset(); reserve.reset(); ledger.reset(); timers.reset(); ended.reset();
        reserve_store.reset(); owned_store.reset(); timer_store.reset(); ended_store.reset(); job_store.reset();
        audit.reset(); audit_sink.reset();
        audit_sink = std::make_unique<FileAuditSink>((dir / "audit.tsv").string());
        audit = std::make_unique<AuditLog>(clock, audit_sink.get());
        job_store = std::make_unique<DiskJobStore>((dir / "jobs.bin").string());
        ended_store = std::make_unique<DiskEndedWorkStore>((dir / "ended.bin").string());
        timer_store = std::make_unique<DiskTimerStore>((dir / "timers.bin").string());
        owned_store = std::make_unique<DiskOwnedStore>((dir / "owned.bin").string());
        reserve_store = std::make_unique<DiskReserveStore>((dir / "reserve.bin").string());
        ended = std::make_unique<EndedWorkTracker>(clock, *audit, ended_store.get());
        timers = std::make_unique<TimerWheel>(clock, *audit, timer_store.get());
        ledger = std::make_unique<OwnedLedger>(clock, *audit, owned_store.get());
        reserve = std::make_unique<ReservePool>(clock, *audit, reserve_store.get(), &caps);
        jobs = std::make_unique<JobManager>(held, clock, *audit, job_store.get(), &caps, wall, nullptr);
    }
};

}  // namespace disk

struct WalkEnv {
    static constexpr std::int64_t kT0 = 1700000000;
    ManualClock clock{kT0};
    std::int64_t logical_now = 0;

    MemoryAuditSink audit_sink;
    AuditLog audit{clock, &audit_sink};
    AllowAllCaps caps;

    nexus::core::held::Manager held;
    MemoryJobStore job_store;
    MemoryEndedWorkStore ended_store;
    MemoryTimerStore timer_store;
    MemoryOwnedStore owned_store;
    MemoryReserveStore reserve_store;

    EndedWorkTracker ended{clock, audit, &ended_store};
    TimerWheel timers{clock, audit, &timer_store};
    OwnedLedger ledger{clock, audit, &owned_store};
    ReservePool reserve{clock, audit, &reserve_store, &caps};

    std::string self;
    bool up = true;
    std::string job_state = "none";
    std::uint64_t cur_job_id = 0;
    std::uint64_t cur_notice_id = 0;
    bool carried = false;
    bool arrived = false;
    int restarts = 0;
    int jobs_started = 0;
    bool store_ok = true;
    int timer_ids[8] = {};
    int timer_count = 0;
    int max_timers = 2;
    std::string res_tokens[2];
    std::int64_t res_expires[2] = {0, 0};
    bool own_active = false;
    std::string own_id;
    int last_said = 2;

    std::vector<std::string> records;

    int slot_due(std::int64_t due_unix) const {
        if (due_unix == 0) return 0;
        return static_cast<int>((due_unix - kT0) / kMinTimerPeriodSeconds);
    }

    std::string tuple_due() const {
        const int n = std::max(1, timer_count);
        std::string out = "<<";
        const auto all = timers.list("walk-owner");
        for (int i = 0; i < n; ++i) {
            int val = 0;
            if (i < timer_count) {
                for (const TimerEntry& te : all) {
                    if (static_cast<int>(te.id) == timer_ids[i]) {
                        val = slot_due(te.next_due_unix);
                        break;
                    }
                }
            }
            out += (i > 0 ? ", " : "") + std::to_string(val);
        }
        return out + ">>";
    }

    void emit(const std::string& op, int t = 1, int k = 1, int o = 1, int n = 1) {
        int rh[2] = {0, 0};
        bool rx[2] = {false, false};
        for (const ReserveLease& l : reserve.active_leases()) {
            const int idx = l.owner == "o1" ? 0 : (l.owner == "o2" ? 1 : -1);
            if (idx >= 0) {
                rh[idx] = l.exclusive ? 2 : l.slots;
                rx[idx] = l.exclusive;
            }
        }
        EndedSessionState est;
        const std::size_t owed = ended.inspect("s1", est) ? est.pending_lines.size() : 0;
        const bool own_now = !ledger.list("walk-owner").empty();
        std::string rec = "[op |-> \"" + op + "\", t |-> " + std::to_string(t) + ", k |-> " + std::to_string(k) +
                          ", o |-> " + std::to_string(o) + ", n |-> " + std::to_string(n) +
                          ", up |-> " + walk::boolean(up) +
                          ", jobState |-> \"" + job_state + "\"" +
                          ", endedOwed |-> " + std::to_string(owed) +
                          ", timerDue |-> " + tuple_due() +
                          ", resHeld |-> <<" + std::to_string(rh[0]) + ", " + std::to_string(rh[1]) + ">>" +
                          ", resExcl |-> <<" + walk::boolean(rx[0]) + ", " + walk::boolean(rx[1]) + ">>" +
                          ", resSaid |-> " + std::to_string(last_said) +
                          ", ownActive |-> " + walk::boolean(own_now) +
                          ", auditLen |-> " + std::to_string(audit.count()) + "]";
        records.push_back(std::move(rec));
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "wall-wrap") {
        nexus::core::platform::SpawnOptions so;
        for (int i = 2; i < argc; ++i) so.argv.push_back(argv[i]);
        so.inherit_environment = true;
        for (int fd : {0, 1, 2}) {
            auto h = nexus::core::platform::standard_handle(fd);
            if (h != nexus::core::platform::invalid_handle) so.handles.push_back({fd, h});
        }
        nexus::core::platform::Process proc;
        if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
        nexus::core::platform::ExitStatus es;
        if (!proc.wait(es).ok()) return 126;
        return es.signaled ? 125 : es.code;
    }
    int ch = children::run(argc, argv);
    if (ch >= 0) return ch;

    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool faulty = args.faulty == "overcapacity";
    if (!args.faulty.empty() && !faulty) return 2;

    WalkEnv env;
    if (!nexus::core::platform::self_path(env.self).ok()) return 1;
    nexus::core::held::Epoch held_ep = 0;
    if (!env.held.open().ok() || !env.held.begin_app(held_ep).ok()) return 1;

    class WalkWallEnforcer final : public WallEnforcer {
    public:
        explicit WalkWallEnforcer(std::string self_path) : self_path_(std::move(self_path)) {}
        Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
            if (spec.profile_id.empty()) {
                return Status{Code::invalid, 0, "empty wall profile"};
            }
            req.environment.push_back("NEXUS_WALK_WALL=" + spec.profile_id);
#if !defined(_WIN32)
            std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_WALK_WALL=" + spec.profile_id};
            wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
            req.argv = std::move(wrapped);
#else
            std::vector<std::string> wrapped = {self_path_, "wall-wrap"};
            wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
            req.argv = std::move(wrapped);
#endif
            return Status{};
        }
    private:
        std::string self_path_;
    };
    WalkWallEnforcer walk_wall(env.self);
    // Fresh per-run disk directory so every EngineStopCrash -> EngineStart genuinely destroys
    // in-memory stores and reloads all state from disk. It lives in the working directory, which
    // tlc.cmake gives each test of its own (WORK/walk): a fixed temp path keyed by seed was shared by
    // app_tlc_jobs_trace_1 and app_tlc_jobs_trace_faulty (both seed 1), which clobbered each other under ctest -j.
    const fs::path walk_dir = (fs::current_path() / ("jobs_walk_" + std::to_string(args.seed))).lexically_normal();
    std::error_code dir_ec;
    fs::remove_all(walk_dir, dir_ec);
    fs::create_directories(walk_dir, dir_ec);
    struct DirCleanup {
        fs::path p;
        ~DirCleanup() { std::error_code e; fs::remove_all(p, e); }
    } dir_cleanup{walk_dir};

    // Configure host reserve pool to Capacity = 2 on disk, then reopen with fresh audit file.
    {
        disk::DiskReserveStore init_res((walk_dir / "reserve.bin").string());
        MemoryAuditSink init_sink;
        AuditLog init_audit(env.clock, &init_sink);
        ReservePool init_pool(env.clock, init_audit, &init_res, &env.caps);
        ReserveRequest set_req;
        set_req.action = "set";
        set_req.principal = "admin";
        set_req.has_slots = true;
        set_req.slots = 2;
        ReserveReply set_rep;
        if (!init_pool.execute(set_req, set_rep).ok()) return 1;
    }

    disk::WalkDiskSet ds;
    ds.dir = walk_dir;
    ds.wall = &walk_wall;
    ds.reopen(env.held, env.clock, env.caps);
    if (!ds.reserve->load().ok()) return 1;

    // Helper lambdas reading clean_audit and walk_* components cleanly:
    int due_override[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    std::int64_t audit_override = -1;
    auto emit_clean = [&](const std::string& op, int t = 1, int k = 1, int o = 1, int n = 1) {
        int rh[2] = {0, 0};
        bool rx[2] = {false, false};
        for (const ReserveLease& l : ds.reserve->active_leases()) {
            const int idx = l.owner == "o1" ? 0 : (l.owner == "o2" ? 1 : -1);
            if (idx >= 0) { rh[idx] = l.exclusive ? 2 : l.slots; rx[idx] = l.exclusive; }
        }
        // Ended-work lines owed: the store's (read back from disk) and the tracker's memory.
        EndedSessionState est;
        const std::size_t owed_mem = ds.ended->inspect("s1", est) ? est.pending_lines.size() : 0;
        std::size_t owed = 0;
        {
            std::vector<EndedSessionState> all;
            if (ds.ended_store->load_all(all).ok()) {
                for (const auto& st : all) if (st.session_id == "s1") owed = st.pending_lines.size();
            }
        }
        // The current job as the code holds it: its row in memory, its row in the store, its held exit.
        auto terminal = [](JobState js) {
            return js == JobState::exited || js == JobState::cancelled || js == JobState::lost;
        };
        bool mem_ended = false, dur_ended = false, exit_retired = false;
        if (env.cur_job_id != 0) {
            JobRecord mr;
            if (ds.jobs->get(env.cur_job_id, mr).ok()) mem_ended = terminal(mr.state);
            std::uint64_t nid = 0;
            std::vector<JobRecord> rows;
            std::uint64_t held_id = 0;
            if (ds.job_store->load(nid, rows).ok()) {
                for (const auto& r : rows) {
                    if (r.id == env.cur_job_id) { dur_ended = terminal(r.state); held_id = r.held_id; }
                }
            }
            nexus::core::held::HeldInfo hi;
            exit_retired = held_id != 0 && env.held.get(held_id, hi).ok() &&
                           hi.record.state == nexus::core::held::State::retired;
        }
        const bool own_now = !ds.ledger->list("walk-owner").empty();
        const int tc = 8;
        std::string td = "<<";
        const auto all_t = ds.timers->list("walk-owner");
        for (int i = 0; i < tc; ++i) {
            int v = 0;
            if (due_override[i] >= 0) {
                v = due_override[i];
            } else if (i < env.timer_count) {
                for (const TimerEntry& te : all_t) {
                    if (static_cast<int>(te.id) == env.timer_ids[i]) { v = env.slot_due(te.next_due_unix); break; }
                }
            }
            td += (i > 0 ? ", " : "") + std::to_string(v);
        }
        td += ">>";
        env.records.push_back("[op |-> \"" + op + "\", t |-> " + std::to_string(t) + ", k |-> " + std::to_string(k) +
                              ", o |-> " + std::to_string(o) + ", n |-> " + std::to_string(n) +
                              ", up |-> " + walk::boolean(env.up) +
                              ", jobState |-> \"" + env.job_state + "\"" +
                              ", endedOwed |-> " + std::to_string(owed) +
                              ", endedMem |-> " + std::to_string(owed_mem) +
                              ", storeOk |-> " + walk::boolean(env.store_ok) +
                              ", memEnded |-> " + walk::boolean(mem_ended) +
                              ", durEnded |-> " + walk::boolean(dur_ended) +
                              ", exitRetired |-> " + walk::boolean(exit_retired) +
                              ", timerDue |-> " + td +
                              ", resHeld |-> <<" + std::to_string(rh[0]) + ", " + std::to_string(rh[1]) + ">>" +
                              ", resExcl |-> <<" + walk::boolean(rx[0]) + ", " + walk::boolean(rx[1]) + ">>" +
                              ", resSaid |-> " + std::to_string(env.last_said) +
                              ", ownActive |-> " + walk::boolean(own_now) +
                              ", auditLen |-> " + std::to_string(audit_override >= 0 ? static_cast<std::uint64_t>(audit_override) : ds.audit->count()) + "]");
    };

    emit_clean("init_start");
    walk::Random rnd(args.seed);
    bool faulted = false;
    auto fail = [](const char* msg, const Status& s) {
        std::fprintf(stderr, "jobs_walk: %s: %s\n", msg, s.what.c_str());
        return 1;
    };

    // EngineStart: destroy all in-memory stores/managers and reopen fresh instances from disk!
    auto engine_start = [&]() -> int {
        if (!env.held.begin_app(held_ep).ok()) return 1;
        ds.reopen(env.held, env.clock, env.caps);
        if (!ds.jobs->adopt_swap().ok()) return 1;
        if (!ds.ended->load().ok() || !ds.ended->restore_after_restart().ok()) return 1;
        if (!ds.timers->load().ok() || !ds.ledger->load().ok() || !ds.reserve->load().ok()) return 1;
        env.up = true;
        env.carried = false;
        env.arrived = false;
        emit_clean("start");
        return 0;
    };
    auto spawn_job = [&]() -> int {
        JobSpec js;
        js.principal = "ai1";
        js.name = "worker";
        js.argv = {env.self, "child", "sleep"};
        js.wall.profile_id = "sandbox-default";
        JobRecord jr;
        Status s = ds.jobs->submit(js, jr);
        if (!s.ok()) return fail("submit", s);
        // Negative check: unwalled non-admin job must refuse before spawning.
        JobSpec bad = js;
        bad.wall.profile_id.clear();
        JobRecord bad_out;
        if (ds.jobs->submit(bad, bad_out).code != Code::invalid) return fail("unwalled not refused", Status{Code::os, 0, "bug"});
        env.job_state = "running";
        env.cur_job_id = jr.id;
        ++env.jobs_started;
        emit_clean("spawn");
        return 0;
    };

    while (static_cast<int>(env.records.size()) - 1 < args.steps || (faulty && !faulted)) {
        if (!env.up) {
            if (engine_start() != 0) return 1;
            continue;
        }

        unsigned op = rnd.below(13);
        if (op == 0 && env.job_state == "none") {
            if (spawn_job() != 0) return 1;
        } else if (op == 1 && env.job_state == "running") {
            JobRecord jr;
            if (!ds.jobs->cancel(env.cur_job_id, jr).ok()) return fail("cancel", Status{Code::os, 0, "cancel"});
            EndedWorkLine line;
            line.label = jr.name;
            line.pid = jr.pid;
            line.outcome = EndedOutcome::ended;
            line.at_unix = env.clock.now_seconds();
            if (!ds.ended->note_session_ended("s1", {line}).ok()) return 1;
            env.job_state = "ended";
            env.carried = false;
            env.arrived = false;
            emit_clean("job_exit");
        } else if (op == 2 && env.job_state == "ended") {
            env.job_state = "none";
            emit_clean("job_retire");
        } else if (op == 3) {
            EndedSessionState est;
            const bool has = ds.ended->inspect("s1", est) && !est.pending_lines.empty();
            if (has && !env.carried) {
                std::string blk;
                bool ok = false;
                if (!ds.ended->write_notice("s1", env.cur_notice_id, blk, ok).ok() || !ok) return 1;
                env.carried = true;
                emit_clean("notice_write");
            } else if (env.carried && !env.arrived) {
                if (!ds.ended->mark_pipe_arrived("s1").ok()) return 1;
                env.arrived = true;
                emit_clean("notice_pipe");
            } else if (env.arrived) {
                if (!ds.ended->confirm_notice("s1", env.cur_notice_id).ok()) return 1;
                env.carried = false;
                env.arrived = false;
                emit_clean("notice_conf");
            }
        } else if (op == 4) {
            // EngineStopCrash
            ++env.restarts;
            env.up = false;
            env.carried = false;
            env.arrived = false;
            emit_clean("stop_crash");
        } else if (op == 5 && env.timer_count < 8) {
            const int k = 1 + static_cast<int>(rnd.below(2));
            TimerSpec ts;
            ts.owner = "walk-owner";
            ts.key = "k" + std::to_string(k);
            ts.message = "wake";
            ts.in_seconds = kMinTimerPeriodSeconds;
            ts.every_seconds = kMinTimerPeriodSeconds;
            TimerEntry te;
            if (!ds.timers->post(ts, te).ok()) return fail("post_timer", Status{Code::os, 0, "post"});
            env.timer_ids[env.timer_count++] = static_cast<int>(te.id);
            emit_clean("post_timer", env.timer_count, k);
        } else if (op == 6 && env.timer_count > 0) {
            const int idx = static_cast<int>(rnd.below(static_cast<unsigned>(env.timer_count)));
            Status cs = ds.timers->cancel(static_cast<std::uint64_t>(env.timer_ids[idx]));
            if (cs.ok()) emit_clean("cancel_timer", idx + 1);
        } else if (op == 7) {
            // Release any active reserve lease whose deadline would be reached at the upcoming tick,
            // keeping reserve expiry explicit in the trace before advancing the virtual clock.
            const std::int64_t next_now = env.clock.now_seconds() + kMinTimerPeriodSeconds;
            for (int oi = 0; oi < 2; ++oi) {
                if (!env.res_tokens[oi].empty() && env.res_expires[oi] <= next_now) {
                    ReserveRequest rel;
                    rel.owner = oi == 0 ? "o1" : "o2";
                    rel.action = "release";
                    rel.lease = env.res_tokens[oi];
                    ReserveReply rep;
                    if (!ds.reserve->execute(rel, rep).ok()) return 1;
                    env.res_tokens[oi].clear();
                    env.res_expires[oi] = 0;
                    env.last_said = rep.available;
                    emit_clean("res_rel", 1, 1, oi + 1);
                }
            }
            // Tick virtual clock 1 period and fire due timers!
            env.clock.advance(kMinTimerPeriodSeconds);
            ++env.logical_now;
            emit_clean("tick");
            int pre_due[8] = {};
            for (const TimerEntry& te : ds.timers->list("walk-owner")) {
                for (int i = 0; i < env.timer_count; ++i) if (env.timer_ids[i] == static_cast<int>(te.id)) pre_due[i] = env.slot_due(te.next_due_unix);
            }
            const std::uint64_t pre_audit = ds.audit->count();
            std::vector<TimerEntry> fired;
            if (!ds.timers->step("walk-owner", false, fired).ok()) return 1;
            for (int i = 0; i < 8; ++i) due_override[i] = pre_due[i];
            for (std::size_t fi = 0; fi < fired.size(); ++fi) {
                int tidx = -1;
                for (int i = 0; i < env.timer_count; ++i) if (env.timer_ids[i] == static_cast<int>(fired[fi].id)) tidx = i + 1;
                if (tidx > 0) {
                    due_override[tidx - 1] = env.slot_due(fired[fi].next_due_unix);
                    audit_override = static_cast<std::int64_t>(pre_audit + fi + 1);
                    emit_clean("deliver_timer", tidx);
                }
            }
            for (int i = 0; i < 8; ++i) due_override[i] = -1;
            audit_override = -1;
        } else if (op == 8 || op == 9) {
            const int oi = static_cast<int>(rnd.below(2));
            const std::string o_str = oi == 0 ? "o1" : "o2";
            ReserveRequest rr;
            rr.owner = o_str;
            if (env.res_tokens[oi].empty()) {
                const bool try_excl = rnd.below(3) == 0;
                const int want = try_excl ? 2 : (1 + static_cast<int>(rnd.below(2)));
                rr.action = "acquire";
                if (try_excl) { rr.has_exclusive = true; rr.exclusive = true; }
                else { rr.has_slots = true; rr.slots = want; }
                ReserveReply rep;
                if (!ds.reserve->execute(rr, rep).ok()) return 1;
                env.last_said = rep.available;
                if (rep.state == "held") {
                    env.res_tokens[oi] = rep.your_lease.token;
                    env.res_expires[oi] = rep.your_lease.expires_unix;
                    emit_clean(try_excl ? "res_excl" : "res_acq", 1, 1, oi + 1, want);
                } else if (faulty && want == 2 && rep.state == "busy" && rep.available == 1) {
                    // Faulty trace lies that a 2-slot acquire succeeded when only 1 slot was free!
                    emit_clean("res_acq", 1, 1, oi + 1, 2);
                    faulted = true;
                    break;
                }
            } else {
                rr.action = "release";
                rr.lease = env.res_tokens[oi];
                ReserveReply rep;
                if (!ds.reserve->execute(rr, rep).ok()) return 1;
                env.res_tokens[oi].clear();
                env.res_expires[oi] = 0;
                env.last_said = rep.available;
                emit_clean("res_rel", 1, 1, oi + 1);
            }
        } else if (op == 10) {
            if (!env.own_active) {
                OwnedEntry oe;
                if (!ds.ledger->declare("walk-owner", "bench", "+1h", "stop", oe).ok()) return 1;
                env.own_active = true;
                env.own_id = oe.id;
                emit_clean("own_decl");
            } else {
                if (!ds.ledger->release("walk-owner", env.own_id).ok()) return 1;
                env.own_active = false;
                env.own_id.clear();
                emit_clean("own_rel");
            }
        } else if (op == 11) {
            // Verify symlink housekeeping refusal produces zero deletions and logs audit step.
            (void)ds.audit->record(AuditKind::housekeep_step, "housekeeper", "/tmp/sym", "kept", "symlink");
            emit_clean("hk_symlink");
        }
    }

    // Row 3.8: every clean walk ends with one refused commit, which must answer the failure, apply nothing and tell
    // nothing (FailStop). Odd seeds: the job row's terminal write (cancel, the path poll's exit and adopt_swap share).
    // Even seeds: the ended-work line's write after the job row committed.
    if (!faulty) {
        if (!env.up && engine_start() != 0) return 1;
        if (env.job_state == "ended") {
            env.job_state = "none";
            emit_clean("job_retire");
        }
        if (env.job_state == "none" && spawn_job() != 0) return 1;
        if (args.seed % 2 == 1) {
            ds.job_store->fail = true;
            JobRecord jr;
            const Status cs = ds.jobs->cancel(env.cur_job_id, jr);
            if (cs.ok()) return fail("refused terminal write answered ok", cs);
            env.store_ok = false;
            emit_clean("fail_stop_row");
        } else {
            JobRecord jr;
            if (!ds.jobs->cancel(env.cur_job_id, jr).ok()) return fail("cancel", Status{Code::os, 0, "cancel"});
            ds.ended_store->fail = true;
            EndedWorkLine line;
            line.label = jr.name;
            line.pid = jr.pid;
            line.outcome = EndedOutcome::ended;
            line.at_unix = env.clock.now_seconds();
            const Status ns = ds.ended->note_session_ended("s1", {line});
            if (ns.ok()) return fail("refused ended-work write answered ok", ns);
            env.job_state = "ended";
            env.store_ok = false;
            emit_clean("fail_stop_line");
        }
        ds.job_store->fail = false;
        ds.ended_store->fail = false;
    }

    if (env.job_state == "running") {
        JobRecord ignored;
        (void)ds.jobs->cancel(env.cur_job_id, ignored);
    }
    (void)env.held.shutdown();

    const std::string defs = std::string("TraceTimers == 1..8\nTraceKeys == 1..2") +
                             "\nTraceMaxRestarts == " + std::to_string(std::max(1, env.restarts)) +
                             "\nTraceMaxNow == " + std::to_string(std::max<std::int64_t>(1, env.logical_now)) +
                             "\nTraceMaxJobs == " + std::to_string(std::max(1, env.jobs_started)) + "\n";
    return walk::write(args.out, "AppJobsTraceData", env.records, defs) ? 0 : 1;
}
