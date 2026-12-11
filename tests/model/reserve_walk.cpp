// nexus_reserve's ledger (tools/reserve/reserve.cpp transition) and job-slot lifecycle driven through a seeded walk,
// each step recorded for ReserveTrace.tla, which checks it against Reserve.tla. No real time, no sockets, no files
// other than the output trace.
//
//   reserve_walk <seed> <steps> <out.tla> [--faulty-unbounded-drain]

#include "reserve.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::reserve;

constexpr int kCapacity = 3;
const std::array<std::string, 3> kOwners = {"s1", "s2", "s3"};

struct WalkState {
    std::map<std::string, Lease> leases;
    std::map<std::string, int> held_slots;
    std::map<std::string, std::string> proc;
    int cap = kCapacity;
    int said = kCapacity;
    std::int64_t now = 1000;
    std::uint64_t seq = 1;
};

std::string tla_int_map(const std::map<std::string, int>& m) {
    std::string s = "[";
    for (std::size_t i = 0; i < kOwners.size(); ++i) {
        if (i > 0) s += ", ";
        const auto it = m.find(kOwners[i]);
        s += kOwners[i] + " |-> " + std::to_string(it == m.end() ? 0 : it->second);
    }
    return s + "]";
}

std::string tla_bool_map(const std::map<std::string, Lease>& leases, bool field_job) {
    std::string s = "[";
    for (std::size_t i = 0; i < kOwners.size(); ++i) {
        if (i > 0) s += ", ";
        const auto it = leases.find(kOwners[i]);
        const bool v = (it != leases.end()) && (field_job ? it->second.job : it->second.exclusive);
        s += kOwners[i] + " |-> " + (v ? "TRUE" : "FALSE");
    }
    return s + "]";
}

std::string tla_str_map(const std::map<std::string, std::string>& m) {
    std::string s = "[";
    for (std::size_t i = 0; i < kOwners.size(); ++i) {
        if (i > 0) s += ", ";
        const auto it = m.find(kOwners[i]);
        s += kOwners[i] + " |-> \"" + (it == m.end() ? std::string("idle") : it->second) + "\"";
    }
    return s + "]";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: reserve_walk <seed> <steps> <out.tla> [--faulty-unbounded-drain]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    bool faulty_unbounded_drain = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-unbounded-drain") == 0) {
            faulty_unbounded_drain = true;
        } else {
            return 2;
        }
    }

    WalkState st;
    for (const auto& o : kOwners) {
        st.held_slots[o] = 0;
        st.proc[o] = "idle";
    }

    auto make_random = [&]() {
        return [&](unsigned char* dst, std::size_t n) {
            const std::uint64_t v = st.seq++;
            for (std::size_t i = 0; i < n; ++i) {
                dst[i] = static_cast<unsigned char>((v >> ((i % 8) * 8)) ^ (i * 17u));
            }
            return true;
        };
    };

    out << "---- MODULE ReserveTraceData ----\nTrace == <<\n";
    bool first = true;
    const auto record = [&](const char* op, const std::string& o, int n, int c) {
        if (!first) out << ",\n";
        first = false;
        out << "  [op |-> \"" << op << "\", o |-> \"" << o << "\", n |-> " << n << ", c |-> " << c
            << ", held |-> " << tla_int_map(st.held_slots)
            << ", excl |-> " << tla_bool_map(st.leases, false)
            << ", job |-> " << tla_bool_map(st.leases, true)
            << ", proc |-> " << tla_str_map(st.proc)
            << ", cap |-> " << st.cap
            << ", said |-> " << st.said << "]";
    };

    // Row 1: initial state.
    record("init", "s1", 1, st.cap);

    auto pick_minutes = [&](const std::string& self) -> int {
        const int start = 1 + static_cast<int>(rng() % 110);
        for (int off = 0; off < 120; ++off) {
            const int m = ((start - 1 + off) % 120) + 1;
            const std::int64_t u = st.now + static_cast<std::int64_t>(m) * 60;
            bool clash = false;
            for (const auto& row : st.leases) {
                if (row.first != self && row.second.until == u) {
                    clash = true;
                    break;
                }
            }
            if (!clash) return m;
        }
        return 1;
    };

    auto earliest_owner = [&]() -> std::string {
        std::string best;
        std::int64_t best_until = 0;
        for (const auto& row : st.leases) {
            if (best.empty() || row.second.until < best_until) {
                best = row.first;
                best_until = row.second.until;
            }
        }
        return best;
    };

    for (int step = 0; step < steps; ++step) {
        const std::string& o = kOwners[rng() % kOwners.size()];
        const int action = static_cast<int>(rng() % 13);

        if (action == 0) {
            // SetCapacity(c) to a different capacity in 1..kCapacity.
            int c = 1 + static_cast<int>(rng() % kCapacity);
            if (c == st.cap) c = (c % kCapacity) + 1;
            st.cap = c;
            Request req;
            req.action = "status";
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            st.said = res.reply.available;
            record("set_capacity", o, 1, c);
        } else if (action == 1 || action == 2) {
            // Acquire(o, n) or Busy(o, n) for non-job.
            if (st.leases.count(o) != 0) continue;
            const int n = 1 + static_cast<int>(rng() % static_cast<unsigned>(st.cap));
            Request req;
            req.action = "acquire";
            req.minutes = pick_minutes(o);
            req.slots = n;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            st.said = res.reply.available;
            if (res.reply.state == "held") {
                st.held_slots[o] = n;
                record("acquire", o, n, st.cap);
            } else {
                record("busy", o, n, st.cap);
            }
        } else if (action == 3) {
            // AcquireExclusive(o)
            if (st.leases.count(o) != 0) continue;
            Request req;
            req.action = "acquire";
            req.minutes = pick_minutes(o);
            req.exclusive = true;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            if (res.reply.state == "held") {
                st.held_slots[o] = st.cap;
                st.said = res.reply.available;
                record("acquire_exclusive", o, st.cap, st.cap);
            }
        } else if (action == 4) {
            // Renew(o) for non-job holder.
            auto it = st.leases.find(o);
            if (it == st.leases.end() || it->second.job) continue;
            Request req;
            req.action = "renew";
            req.lease = it->second.token;
            req.minutes = pick_minutes(o);
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            if (res.status.ok()) {
                st.said = res.reply.available;
                record("renew", o, 1, st.cap);
            }
        } else if (action == 5) {
            // Release(o) for non-job holder.
            auto it = st.leases.find(o);
            if (it == st.leases.end() || it->second.job) continue;
            Request req;
            req.action = "release";
            req.lease = it->second.token;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            if (res.status.ok() && res.reply.state == "released") {
                st.held_slots[o] = 0;
                st.said = res.reply.available;
                record("release", o, 1, st.cap);
            }
        } else if (action == 6) {
            // JobStart(o, n) or JobStartExclusive(o).
            if (st.leases.count(o) != 0 || st.proc[o] != "idle") continue;
            const bool excl = (rng() % 3 == 0);
            Request req;
            req.action = "acquire";
            req.minutes = pick_minutes(o);
            req.job = true;
            int n = 1 + static_cast<int>(rng() % static_cast<unsigned>(st.cap));
            if (excl) req.exclusive = true;
            else req.slots = n;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            if (res.reply.state == "held") {
                st.proc[o] = "running";
                st.said = res.reply.available;
                if (excl) {
                    st.held_slots[o] = st.cap;
                    record("job_start_exclusive", o, st.cap, st.cap);
                } else {
                    st.held_slots[o] = n;
                    record("job_start", o, n, st.cap);
                }
            }
        } else if (action == 7) {
            // JobRenew(o)
            auto it = st.leases.find(o);
            if (st.proc[o] != "running" || it == st.leases.end() || !it->second.job) continue;
            Request req;
            req.action = "renew";
            req.lease = it->second.token;
            req.minutes = pick_minutes(o);
            req.job = true;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
            if (res.status.ok()) {
                st.said = res.reply.available;
                record("job_renew", o, 1, st.cap);
            }
        } else if (action == 8) {
            // JobEnterDrain(o)
            auto it = st.leases.find(o);
            if (st.proc[o] != "running" || it == st.leases.end() || !it->second.job) continue;
            st.proc[o] = "draining";
            record("job_enter_drain", o, 1, st.cap);
        } else if (action == 9) {
            // JobFinish(o): bounded drain finishes and helper releases job lease.
            if (st.proc[o] != "draining") continue;
            auto it = st.leases.find(o);
            if (it != st.leases.end()) {
                Request req;
                req.action = "release";
                req.lease = it->second.token;
                req.job = true;
                const Outcome res = transition(req, o, st.leases, st.cap, st.now, make_random());
                st.said = res.reply.available;
            }
            st.held_slots[o] = 0;
            st.proc[o] = "idle";
            record("job_finish", o, 1, st.cap);
        } else if (action == 10) {
            // HelperCrash(o)
            if (st.proc[o] != "running" && st.proc[o] != "draining") continue;
            st.proc[o] = "orphaned";
            record("helper_crash", o, 1, st.cap);
        } else if (action == 11) {
            // WatchdogKill(o)
            if (st.proc[o] != "orphaned") continue;
            st.proc[o] = "idle";
            record("watchdog_kill", o, 1, st.cap);
        } else if (action == 12) {
            // Expire earliest-expiring lease via real transition() sweep.
            const std::string target = earliest_owner();
            if (target.empty()) continue;
            const auto it = st.leases.find(target);
            const bool is_job = it->second.job;
            const std::string pstate = st.proc[target];
            if (is_job && pstate == "draining" && !faulty_unbounded_drain) {
                // Bounded 1s drain finishes well before the 60s lease can expire.
                continue;
            }
            // Advance clock to target.until; because every acquire/renew bumped now by 1, target is the unique
            // lease with until <= now.
            const std::int64_t exp_at = it->second.until;
            bool unique = true;
            for (const auto& row : st.leases) {
                if (row.first != target && row.second.until <= exp_at) {
                    unique = false;
                    break;
                }
            }
            if (!unique) continue;
            st.now = exp_at;
            Request req;
            req.action = "status";
            const Outcome res = transition(req, target, st.leases, st.cap, st.now, make_random());
            st.held_slots[target] = 0;
            st.said = res.reply.available;
            if (is_job && pstate == "running") {
                // Helper's renewal fails and helper kills the child process group.
                st.proc[target] = "idle";
                record("job_lease_expired", target, 1, st.cap);
            } else {
                // Non-job lease, orphaned/idle job lease, or (under fault) unbounded-drain job lease!
                record("expire", target, 1, st.cap);
            }
        }
    }

    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
