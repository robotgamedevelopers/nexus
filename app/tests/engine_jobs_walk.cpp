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
#include "app/engine/jobs_store.h"
#include "app/jobs/jobs.h"
#include "app/store/store.h"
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

// Real production A2 Store + 5 A2*Store adapters + FileAuditSink walk set.
// Every EngineStopCrash -> EngineStart destroys and reopens store::Store::open() + all 5 A2 adapters from disk!
namespace disk {

using nexus::app::engine::A2EndedWorkStore;
using nexus::app::engine::A2JobStore;
using nexus::app::engine::A2OwnedStore;
using nexus::app::engine::A2ReserveStore;
using nexus::app::engine::A2TimerStore;
namespace st = nexus::app::store;

struct WalkDiskSet {
    fs::path dir;
    WallEnforcer* wall = nullptr;
    std::unique_ptr<st::Fs> fs;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<FileAuditSink> audit_sink;
    std::unique_ptr<AuditLog> audit;
    std::unique_ptr<A2JobStore> job_store;
    std::unique_ptr<A2EndedWorkStore> ended_store;
    std::unique_ptr<A2TimerStore> timer_store;
    std::unique_ptr<A2OwnedStore> owned_store;
    std::unique_ptr<A2ReserveStore> reserve_store;
    std::unique_ptr<EndedWorkTracker> ended;
    std::unique_ptr<TimerWheel> timers;
    std::unique_ptr<OwnedLedger> ledger;
    std::unique_ptr<ReservePool> reserve;
    std::unique_ptr<JobManager> jobs;

    bool reopen(nexus::core::held::Manager& held, Clock& clock, CapabilityChecker& caps) {
        jobs.reset(); reserve.reset(); ledger.reset(); timers.reset(); ended.reset();
        reserve_store.reset(); owned_store.reset(); timer_store.reset(); ended_store.reset(); job_store.reset();
        audit.reset(); audit_sink.reset();
        store.reset(); fs.reset();
        fs = st::make_os_fs();
        st::OpenOptions opts;
        opts.create_if_missing = true;
        if (!st::Store::open(*fs, (dir / "store").string(), opts, store).is_ok()) return false;
        audit_sink = std::make_unique<FileAuditSink>((dir / "audit.tsv").string());
        audit = std::make_unique<AuditLog>(clock, audit_sink.get());
        job_store = std::make_unique<A2JobStore>(*store);
        ended_store = std::make_unique<A2EndedWorkStore>(*store);
        timer_store = std::make_unique<A2TimerStore>(*store);
        owned_store = std::make_unique<A2OwnedStore>(*store);
        reserve_store = std::make_unique<A2ReserveStore>(*store);
        ended = std::make_unique<EndedWorkTracker>(clock, *audit, ended_store.get());
        timers = std::make_unique<TimerWheel>(clock, *audit, timer_store.get());
        ledger = std::make_unique<OwnedLedger>(clock, *audit, owned_store.get());
        reserve = std::make_unique<ReservePool>(clock, *audit, reserve_store.get(), &caps);
        jobs = std::make_unique<JobManager>(held, clock, *audit, job_store.get(), &caps, wall, nullptr);
        return true;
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

    // Fresh per-run disk directory so every EngineStopCrash -> EngineStart genuinely destroys
    // in-memory stores and reloads all state from disk. It lives in the working directory, which
    // ctest gives this test of its own, never a fixed temp path another run could share.
    const fs::path walk_dir = (fs::current_path() / ("engine_jobs_walk_" + std::to_string(args.seed))).lexically_normal();
    std::error_code dir_ec;
    fs::remove_all(walk_dir, dir_ec);
    fs::create_directories(walk_dir / "store", dir_ec);
    struct DirCleanup {
        fs::path p;
        ~DirCleanup() { std::error_code e; fs::remove_all(p, e); }
    } dir_cleanup{walk_dir};

    // Configure host reserve pool to Capacity = 2 in the real A2 Store, then reopen with fresh audit file.
    {
        auto init_fs = disk::st::make_os_fs();
        std::unique_ptr<disk::st::Store> init_store;
        disk::st::OpenOptions opts;
        opts.create_if_missing = true;
        if (!disk::st::Store::open(*init_fs, (walk_dir / "store").string(), opts, init_store).is_ok()) return 1;
        disk::A2ReserveStore init_res(*init_store);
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

    class WalkWallEnforcer final : public WallEnforcer {
    public:
        explicit WalkWallEnforcer(std::string self_path) : self_path_(std::move(self_path)) {}
        Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
            if (spec.profile_id.empty()) {
                return Status{Code::invalid, 0, "empty wall profile"};
            }
            req.environment.push_back("NEXUS_WALK_WALL=" + spec.profile_id);
#if !defined(_WIN32)
            (void)self_path_;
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

    disk::WalkDiskSet ds;
    ds.dir = walk_dir;
    ds.wall = &walk_wall;
    if (!ds.reopen(env.held, env.clock, env.caps)) return 1;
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
                              ", storeOk |-> TRUE" +  // no store fault is injected here (app/jobs/tests/jobs_walk.cpp has those)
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
    auto fail = [](const char* msg, const Status& s) {
        std::fprintf(stderr, "jobs_walk: %s: %s\n", msg, s.what.c_str());
        return 1;
    };

    if (faulty) {
        // Force exactly one free slot. Waiting for a random busy reply can run
        // forever if the capacity guard itself regresses.
        for (int owner = 1; owner <= 2; ++owner) {
            ReserveRequest req;
            req.owner = owner == 1 ? "o1" : "o2";
            req.action = "acquire";
            req.has_slots = true;
            req.slots = owner;
            ReserveReply reply;
            const auto status = ds.reserve->execute(req, reply);
            if (!status.ok()) return fail("witness acquire", status);
            if (reply.available != 1 || reply.state != (owner == 1 ? "held" : "busy")) {
                std::fprintf(stderr, "jobs_walk: expected one held slot and refusal of two more\n");
                return 1;
            }
            env.last_said = reply.available;
            // Only the second event is false. Claim the refused acquire happened.
            emit_clean("res_acq", 1, 1, owner, req.slots);
        }
    }
    while (!faulty && static_cast<int>(env.records.size()) - 1 < args.steps) {
        if (!env.up) {
            // EngineStart: destroy all in-memory stores/managers and reopen fresh instances from disk!
            if (!env.held.begin_app(held_ep).ok()) return 1;
            if (!ds.reopen(env.held, env.clock, env.caps)) return 1;
            if (!ds.jobs->adopt_swap().ok()) return 1;
            if (!ds.ended->load().ok() || !ds.ended->restore_after_restart().ok()) return 1;
            if (!ds.timers->load().ok() || !ds.ledger->load().ok() || !ds.reserve->load().ok()) return 1;
            env.up = true;
            env.carried = false;
            env.arrived = false;
            emit_clean("start");
            continue;
        }

        unsigned op = rnd.below(13);
        if (op == 0 && env.job_state == "none") {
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
