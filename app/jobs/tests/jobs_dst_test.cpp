// Deterministic Simulation Testing (DST) for Engine Layer A6 (app/jobs/).
// Exercises SimClock + SimRng across 10,000+ (and 100,000+) seeds of ReservePool crash-restart
// mid-lease, exclusive/shared slot invariants, TimerWheel clock warps & open-turn coalescing,
// EndedWorkTracker 3-step notice crash recovery, and OwnedLedger SSH job hooks.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "check.h"
#include "jobs/jobs.h"

using namespace nexus::app::jobs;

namespace {

struct SimRng {
    std::uint64_t state;
    explicit SimRng(std::uint64_t seed) noexcept : state(seed ? seed : 0x517cc1b727220a95ULL) {}
    std::uint64_t next_u64() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    std::uint32_t uniform(std::uint32_t bound) noexcept {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(next_u64() % bound);
    }
    bool coin(std::uint32_t pct = 50) noexcept { return uniform(100) < pct; }
};

class AdminCap final : public CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        return principal == "rowan" && capability == "reserve.set";
    }
};

void check_reserve_invariants(ReservePool& pool) {
    const int cap = pool.capacity();
    const auto leases = pool.active_leases();
    int total_slots = 0;
    bool any_excl = false;
    for (const ReserveLease& l : leases) {
        if (l.exclusive) {
            any_excl = true;
            total_slots += cap;
        } else {
            total_slots += l.slots;
        }
    }
    if (any_excl && leases.size() > 1) {
        CHECK(false);
    }
    if (total_slots > cap) {
        CHECK(false);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t seeds = 10000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seeds") == 0 && i + 1 < argc) {
            seeds = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    static const char* const kOwners[] = {"emma", "rowan", "stella", "worker-1"};
    AdminCap caps;

    std::uint64_t completed = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        SimRng rng(seed);
        ManualClock sim_clock(1700000000);
        MemoryAuditSink audit_sink;
        AuditLog audit(sim_clock, &audit_sink);

        MemoryReserveStore rstore;
        MemoryTimerStore tstore;
        MemoryEndedWorkStore estore;
        MemoryOwnedStore ostore;

        auto pool = std::make_unique<ReservePool>(sim_clock, audit, &rstore, &caps);
        auto timers = std::make_unique<TimerWheel>(sim_clock, audit, &tstore);
        auto ended = std::make_unique<EndedWorkTracker>(sim_clock, audit, &estore);
        auto owned = std::make_unique<OwnedLedger>(sim_clock, audit, &ostore);
        if (!pool->load().ok() || !timers->load().ok() || !ended->load().ok() || !owned->load().ok()) {
            CHECK(false);
            break;
        }

        // Configure initial pool capacity 1..8
        {
            ReserveRequest set_req;
            set_req.action = "set";
            set_req.principal = "rowan";
            set_req.has_slots = true;
            set_req.slots = static_cast<int>(1 + rng.uniform(8));
            ReserveReply rep;
            if (!pool->execute(set_req, rep).ok()) {
                CHECK(false);
                break;
            }
        }

        // Post repeating timer to verify coalescing and open-turn gating across crash-restarts
        {
            TimerSpec ts;
            ts.owner = "emma";
            ts.key = "heartbeat";
            ts.target = "emma";
            ts.message = "tick";
            ts.every_seconds = 300;
            TimerEntry te;
            if (!timers->post(ts, te).ok()) {
                CHECK(false);
                break;
            }
        }

        ReserveReply rep;
        std::string last_token;
        std::string last_owner;

        for (int step = 0; step < 8; ++step) {
            sim_clock.advance(static_cast<std::int64_t>(rng.uniform(900)));

            const std::uint32_t op = rng.uniform(6);
            const char* who = kOwners[rng.uniform(4)];

            if (op == 0) {
                // Acquire shared or exclusive lease
                ReserveRequest req;
                req.action = "acquire";
                req.owner = who;
                req.has_minutes = true;
                req.minutes = static_cast<int>(1 + rng.uniform(30));
                if (rng.coin(25)) {
                    req.has_exclusive = true;
                    req.exclusive = true;
                } else {
                    req.has_slots = true;
                    req.slots = static_cast<int>(1 + rng.uniform(static_cast<std::uint32_t>(pool->capacity())));
                }
                const Status s = pool->execute(req, rep);
                if (s.ok() && rep.state == "held") {
                    last_token = rep.your_lease.token;
                    last_owner = who;
                }
            } else if (op == 1 && !last_token.empty()) {
                // Renew or stale-token renew fault
                ReserveRequest req;
                req.action = "renew";
                req.owner = last_owner;
                req.lease = rng.coin(20) ? (last_token + "-bad") : last_token;
                req.has_minutes = true;
                req.minutes = 15;
                (void)pool->execute(req, rep);
            } else if (op == 2 && !last_token.empty()) {
                // Release
                ReserveRequest req;
                req.action = "release";
                req.owner = last_owner;
                req.lease = last_token;
                if (pool->execute(req, rep).ok()) {
                    last_token.clear();
                }
            } else if (op == 3) {
                // Crash-restart mid-lease & mid-timer & mid-ended-notice!
                pool = std::make_unique<ReservePool>(sim_clock, audit, &rstore, &caps);
                timers = std::make_unique<TimerWheel>(sim_clock, audit, &tstore);
                ended = std::make_unique<EndedWorkTracker>(sim_clock, audit, &estore);
                owned = std::make_unique<OwnedLedger>(sim_clock, audit, &ostore);
                if (!pool->load().ok() || !timers->load().ok() ||
                    !ended->load().ok() || !ended->restore_after_restart().ok() || !owned->load().ok()) {
                    CHECK(false);
                    break;
                }
            } else if (op == 4) {
                // Timer evaluation: never delivers while turn_open == true; coalesces missed ticks into <= 1!
                const bool turn_open = rng.coin(40);
                std::vector<TimerEntry> fired;
                if (!timers->step("emma", turn_open, fired).ok()) {
                    CHECK(false);
                    break;
                }
                if (turn_open && !fired.empty()) {
                    CHECK(false);
                    break;
                }
                if (fired.size() > 1) {
                    CHECK(false);
                    break;
                }
            } else {
                // SSH job hook + ended-work 3-step lifecycle
                OwnedEntry oe;
                const std::string jid = "job-" + std::to_string(step);
                if (owned->note_ssh_job_started("emma", "vision", jid, "ninja", oe).ok()) {
                    if (rng.coin(60)) {
                        (void)owned->note_ssh_job_finished("emma", "vision", jid);
                    }
                }
                (void)ended->start_session("s1");
                if (rng.coin(50)) {
                    EndedWorkLine wl{"build", 1234, EndedOutcome::ended, sim_clock.now_seconds(), 0, false, "ok"};
                    (void)ended->note_session_ended("s1", {wl});
                    std::uint64_t nid = 0;
                    std::string blk;
                    bool has = false;
                    if (ended->write_notice("s1", nid, blk, has).ok() && has && rng.coin(50)) {
                        (void)ended->mark_pipe_arrived("s1");
                        (void)ended->confirm_notice("s1", nid);
                    }
                }
            }

            // Verify ReservePool invariants + check_slot consistency on every step
            check_reserve_invariants(*pool);
            int avail = -1;
            bool held_by = false;
            const bool can1 = pool->check_slot("emma", 1, false, avail, &held_by);
            if (!held_by && can1 != (avail >= 1)) {
                CHECK(false);
                break;
            }
        }
        ++completed;
    }

    CHECK(completed == seeds);
    std::printf("jobs_dst_test: %llu seeds passed\n", static_cast<unsigned long long>(completed));
    return check::finish("app_jobs_dst");
}
