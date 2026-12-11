// nexus_reserve's ledger (tools/reserve/reserve.cpp transition) and real job-slot loop (tools/reserve/run.cpp
// run_project_loop) driven through a seeded walk, each step recorded for ReserveTrace.tla, which checks it against
// Reserve.tla. No real time, no sockets, no files other than the output trace.
//
//   reserve_walk <seed> <steps> <out.tla> [--faulty-unbounded-drain]

#include "internal.h"
#include "reserve.h"

#include <algorithm>
#include <array>
#include <cerrno>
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
    std::int64_t now_ms = 1000 * 1000;
    std::uint64_t seq = 1;
    int emitted = 0;

    std::int64_t now_sec() const { return now_ms / 1000; }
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
        ++st.emitted;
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

    // Advance st.now_ms to target_ms, sweeping any leases whose until*1000 <= target_ms one at a time.
    // A running active_job lease is left for run_project_loop's own renew failure; a draining active_job
    // lease IS swept here (which only happens if drain exceeds the lease TTL, e.g. under fault/mutant).
    auto advance_clock_to = [&](std::int64_t target_ms, const std::string& active_job, bool& drained_expired) {
        while (true) {
            const std::string target = earliest_owner();
            if (target.empty()) break;
            const std::int64_t exp_ms = st.leases[target].until * 1000;
            if (exp_ms > target_ms) break;
            if (target == active_job && st.proc[target] == "running") {
                break;
            }
            if (exp_ms > st.now_ms) st.now_ms = exp_ms;
            Request req;
            req.action = "status";
            const Outcome res = transition(req, target, st.leases, st.cap, st.now_sec(), make_random());
            st.held_slots[target] = 0;
            st.said = res.reply.available;
            record("expire", target, 1, st.cap);
            if (target == active_job && st.proc[target] == "draining") {
                drained_expired = true;
                return;
            }
        }
        if (target_ms > st.now_ms) st.now_ms = target_ms;
    };

    // Ensure acquiring/renewing `self` with `minutes` will not share an `until` timestamp with any other lease.
    auto ensure_unique_until = [&](const std::string& self, int minutes, const std::string& active_job) {
        for (int tries = 0; tries < 8; ++tries) {
            const std::int64_t cand = st.now_sec() + static_cast<std::int64_t>(minutes) * 60;
            bool clash = false;
            for (const auto& row : st.leases) {
                if (row.first != self && row.second.until == cand) {
                    clash = true;
                    break;
                }
            }
            if (!clash) return;
            bool ignored = false;
            advance_clock_to(st.now_ms + 1000, active_job, ignored);
        }
    };

    auto pick_minutes = [&](const std::string& self) -> int {
        const int start = 2 + static_cast<int>(rng() % 110);
        for (int off = 0; off < 115; ++off) {
            const int m = ((start - 2 + off) % 115) + 2;
            const std::int64_t u = st.now_sec() + static_cast<std::int64_t>(m) * 60;
            bool clash = false;
            for (const auto& row : st.leases) {
                if (row.first != self && row.second.until == u) {
                    clash = true;
                    break;
                }
            }
            if (!clash) return m;
        }
        return 2;
    };

    // Execute one non-job step (never touching active_job's state or expiring active_job).
    auto do_non_job_step = [&](const std::string& active_job) {
        const std::string& o = kOwners[rng() % kOwners.size()];
        if (o == active_job) return;
        const int action = static_cast<int>(rng() % 8);
        if (action == 0) {
            int c = 1 + static_cast<int>(rng() % kCapacity);
            if (c == st.cap) c = (c % kCapacity) + 1;
            st.cap = c;
            Request req;
            req.action = "status";
            const Outcome res = transition(req, o, st.leases, st.cap, st.now_sec(), make_random());
            st.said = res.reply.available;
            record("set_capacity", o, 1, c);
        } else if (action == 1 || action == 2) {
            if (st.leases.count(o) != 0) return;
            const int n = 1 + static_cast<int>(rng() % static_cast<unsigned>(st.cap));
            const int mins = pick_minutes(o);
            ensure_unique_until(o, mins, active_job);
            Request req;
            req.action = "acquire";
            req.minutes = mins;
            req.slots = n;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now_sec(), make_random());
            st.said = res.reply.available;
            if (res.reply.state == "held") {
                st.held_slots[o] = n;
                record("acquire", o, n, st.cap);
            } else {
                record("busy", o, n, st.cap);
            }
        } else if (action == 3) {
            if (st.leases.count(o) != 0) return;
            const int mins = pick_minutes(o);
            ensure_unique_until(o, mins, active_job);
            Request req;
            req.action = "acquire";
            req.minutes = mins;
            req.exclusive = true;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now_sec(), make_random());
            if (res.reply.state == "held") {
                st.held_slots[o] = st.cap;
                st.said = res.reply.available;
                record("acquire_exclusive", o, st.cap, st.cap);
            }
        } else if (action == 4) {
            auto it = st.leases.find(o);
            if (it == st.leases.end() || it->second.job) return;
            const int mins = pick_minutes(o);
            ensure_unique_until(o, mins, active_job);
            Request req;
            req.action = "renew";
            req.lease = it->second.token;
            req.minutes = mins;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now_sec(), make_random());
            if (res.status.ok()) {
                st.said = res.reply.available;
                record("renew", o, 1, st.cap);
            }
        } else if (action == 5) {
            auto it = st.leases.find(o);
            if (it == st.leases.end() || it->second.job) return;
            Request req;
            req.action = "release";
            req.lease = it->second.token;
            const Outcome res = transition(req, o, st.leases, st.cap, st.now_sec(), make_random());
            if (res.status.ok() && res.reply.state == "released") {
                st.held_slots[o] = 0;
                st.said = res.reply.available;
                record("release", o, 1, st.cap);
            }
        } else if (action == 6) {
            if (st.proc[o] != "orphaned") return;
            st.proc[o] = "idle";
            record("watchdog_kill", o, 1, st.cap);
        } else if (action == 7) {
            const std::string target = earliest_owner();
            if (target.empty() || target == active_job) return;
            const std::int64_t exp_ms = st.leases[target].until * 1000;
            if (!active_job.empty()) {
                const auto ait = st.leases.find(active_job);
                if (ait != st.leases.end() && exp_ms >= ait->second.until * 1000) return;
            }
            bool ignored = false;
            advance_clock_to(exp_ms, active_job, ignored);
        }
    };

    // Drive the REAL run_project_loop from tools/reserve/run.cpp for owner o.
    auto run_one_job = [&](const std::string& o) {
        if (st.leases.count(o) != 0 || st.proc[o] != "idle") return;
        const bool excl = (rng() % 3 == 0);
        const int n = 1 + static_cast<int>(rng() % static_cast<unsigned>(st.cap));
        Request req;
        req.action = "run";
        req.job = true;
        if (excl) req.exclusive = true;
        else req.slots = n;

        bool child_exited = false;
        bool pipe_eof = false;
        bool in_drain = false;
        bool crashed = false;
        bool drained_expired = false;
        bool hold_pipe_open = (rng() % 2 == 0);  // 50%: escaped grandchild holds stdout open during drain
        if (faulty_unbounded_drain) hold_pipe_open = true;

        JobLoopHooks hooks;
        hooks.faulty_unbounded_drain = faulty_unbounded_drain;
        hooks.now_ms = [&]() -> std::int64_t { return st.now_ms; };
        hooks.sleep_ms = [&](int ms) {
            bool exp = false;
            advance_clock_to(st.now_ms + ms, o, exp);
            if (exp) drained_expired = true;
        };
        hooks.operate = [&](Request op_req, Reply* reply) -> CallStatus {
            if (op_req.action == "acquire") {
                ensure_unique_until(o, op_req.minutes ? *op_req.minutes : 1, o);
                const Outcome res = transition(op_req, o, st.leases, st.cap, st.now_sec(), make_random());
                if (reply != nullptr) *reply = res.reply;
                st.said = res.reply.available;
                if (res.reply.state == "held") {
                    st.proc[o] = "running";
                    if (excl) {
                        st.held_slots[o] = st.cap;
                        record("job_start_exclusive", o, st.cap, st.cap);
                    } else {
                        st.held_slots[o] = n;
                        record("job_start", o, n, st.cap);
                    }
                } else if (res.reply.state == "busy") {
                    record("busy", o, excl ? st.cap : n, st.cap);
                }
                return res.status;
            }
            if (op_req.action == "renew") {
                ensure_unique_until(o, op_req.minutes ? *op_req.minutes : 1, o);
                const Outcome res = transition(op_req, o, st.leases, st.cap, st.now_sec(), make_random());
                if (reply != nullptr) *reply = res.reply;
                st.said = res.reply.available;
                if (res.status.ok()) {
                    record("job_renew", o, 1, st.cap);
                } else {
                    st.held_slots[o] = 0;
                }
                return res.status;
            }
            if (op_req.action == "release") {
                const Outcome res = transition(op_req, o, st.leases, st.cap, st.now_sec(), make_random());
                if (reply != nullptr) *reply = res.reply;
                if (st.proc[o] == "draining" && !drained_expired) {
                    st.held_slots[o] = 0;
                    st.said = res.reply.available;
                    st.proc[o] = "idle";
                    record("job_finish", o, 1, st.cap);
                }
                return res.status;
            }
            return CallStatus{"unexpected op", false};
        };
        hooks.stop_requested = []() { return false; };
        hooks.spawn = []() { return CallStatus{}; };
        hooks.drain_output = [&](bool& eof) {
            if (pipe_eof) eof = true;
        };
        hooks.wait_child_nohang = [&](int& status, bool& reaped, std::string&) {
            if (child_exited) {
                reaped = true;
                status = 0;
            }
        };
        hooks.kill_child = [&]() { child_exited = true; };
        hooks.wait_child_blocking = [&]() { child_exited = true; };
        hooks.helper_crashed = [&]() { return crashed; };
        hooks.on_enter_drain = [&]() {
            in_drain = true;
            st.proc[o] = "draining";
            record("job_enter_drain", o, 1, st.cap);
        };
        hooks.on_abort = [&](const std::string& reason) {
            if (reason == "reservation lost") {
                st.proc[o] = "idle";
                record("job_lease_expired", o, 1, st.cap);
            }
        };
        hooks.poll_output = [&](int wait_ms, short& revents) -> int {
            revents = 0;
            if (!in_drain) {
                if (child_exited) return 0;
                // Running phase: advance clock, optionally interleave another owner's step, then roll job event.
                const int ev = static_cast<int>(rng() % 100);
                if (ev < 10 && !faulty_unbounded_drain) {
                    // Simulate host stall past lease expiry so run_project_loop's renew fails.
                    const auto it = st.leases.find(o);
                    if (it != st.leases.end()) {
                        const std::int64_t exp_ms = it->second.until * 1000;
                        bool ignored = false;
                        advance_clock_to(exp_ms, o, ignored);
                        return 0;
                    }
                }
                if (ev >= 10 && ev < 18 && !faulty_unbounded_drain) {
                    // Simulate SIGKILL of helper process while running.
                    crashed = true;
                    st.proc[o] = "orphaned";
                    record("helper_crash", o, 1, st.cap);
                    return 0;
                }
                if (ev >= 18 && ev < 55) {
                    // Child exits cleanly; run_project_loop will reap and enter post-reap drain.
                    bool ignored = false;
                    advance_clock_to(st.now_ms + wait_ms, o, ignored);
                    child_exited = true;
                    pipe_eof = !hold_pipe_open;
                    return 0;
                }
                // Otherwise advance up to 15s (to trigger run_project_loop's 15s renew) and interleave one step.
                const std::int64_t step_ms = std::max<std::int64_t>(wait_ms, 15000);
                const auto it = st.leases.find(o);
                std::int64_t target_ms = st.now_ms + step_ms;
                if (it != st.leases.end() && target_ms >= it->second.until * 1000 - 10000) {
                    target_ms = it->second.until * 1000 - 10000;
                }
                if (target_ms > st.now_ms) {
                    bool ignored = false;
                    advance_clock_to(target_ms, o, ignored);
                }
                if (rng() % 2 == 0) do_non_job_step(o);
                return 0;
            }
            // Post-reap drain phase: advance clock by run_project_loop's exact wait_ms (capped at 120s per poll).
            // Under real 1s bound, wait_ms <= 1000ms so the 60s lease never expires.
            // Under unbounded drain (fault or mutant), wait_ms > 60000ms (or loops), expiring the lease during drain!
            const std::int64_t step_ms = std::min<std::int64_t>(wait_ms, 120000);
            advance_clock_to(st.now_ms + step_ms, o, drained_expired);
            if (drained_expired) {
                errno = EIO;
                return -1;
            }
            if (!faulty_unbounded_drain && (rng() % 12 == 0)) {
                crashed = true;
                st.proc[o] = "orphaned";
                record("helper_crash", o, 1, st.cap);
                return 0;
            }
            return 0;
        };

        (void)run_project_loop(req, /*seconds=*/600, /*wait=*/0, hooks);
    };

    while (st.emitted < steps) {
        if (rng() % 3 == 0) {
            const std::string& o = kOwners[rng() % kOwners.size()];
            run_one_job(o);
        } else {
            do_non_job_step("");
        }
    }

    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
