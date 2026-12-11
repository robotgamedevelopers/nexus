// Randomized trace walk for LiveSwap.tla over the real C++ LiveSwap + Supervisor.
// Reads every trace field directly from Supervisor::snapshot(), record().shun,
// AppPeer::pair_alive(), and LiveSwap getters across multiple seeds (--seed / --steps).
//
// Real code-mutant negative controls:
//   --faulty noopabort     LiveSwap::abort skips sup.rollback_to("") -> Matches fails in TLC
//   --faulty earlypromote  Supervisor promotes at frame_switch before hold -> Matches fails in TLC
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "supervisor/live_swap.h"
#include "walk.h"

namespace nexus::core::supervisor {
struct WalkFaultAccess {
    static void set_early_promote(Supervisor& s, bool enable) { s.inject_early_promote_for_test(enable); }
};
struct LiveSwapFaultAccess {
    static void set_noop_abort(LiveSwap& l, bool enable) { l.inject_noop_abort_for_test(enable); }
};
}  // namespace nexus::core::supervisor

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

class WalkClock : public boot::Clock {
public:
    std::int64_t now = 10000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class NoHeld : public supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return {}; }
    platform::Status lend_to(supervisor::PairId) override { return {}; }
    platform::Status activate(supervisor::PairId) override { return {}; }
    void revoke(supervisor::PairId) override {}
};

class AcceptAll : public supervisor::PackageVerifier {
public:
    platform::Status verify(const std::string&, const supervisor::AppPackage&) override { return {}; }
};

class Peer : public supervisor::AppPeer {
public:
    std::map<supervisor::PairId, bool> live;
    std::vector<supervisor::AppEvent> inbox;

    platform::Status start_pair(supervisor::PairId pair, const std::string&, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        live[pair] = true;
        return {};
    }
    platform::Status stop_pair(supervisor::PairId pair) override {
        live.erase(pair);
        return {};
    }
    platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>& out) override {
        out.clear();
        return {};
    }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }
    bool pair_alive(supervisor::PairId pair) const override {
        auto it = live.find(pair);
        return it != live.end() && it->second;
    }
    void reset() {
        live.clear();
        inbox.clear();
    }
    void push(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind kind, std::uint64_t surf = 0) {
        supervisor::AppEvent ev;
        ev.pair = pair;
        ev.role = role;
        ev.kind = kind;
        ev.version = supervisor::SchemaVersion{1, 0};
        ev.surface_handle = surf;
        inbox.push_back(ev);
    }
    void pass_check(supervisor::PairId pair, std::uint64_t surf) {
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello);
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::ready);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::ready);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, surf);
    }
    void kill(supervisor::PairId pair) {
        live[pair] = false;
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
    }
};

const char* phase_name(supervisor::Phase p) {
    switch (p) {
        case supervisor::Phase::stopped: return "stopped";
        case supervisor::Phase::running: return "running";
        case supervisor::Phase::checking: return "checking";
        case supervisor::Phase::ready_to_switch: return "ready_to_switch";
        case supervisor::Phase::probation: return "probation";
        case supervisor::Phase::rollback_pending: return "rollback_pending";
        case supervisor::Phase::restarting_last_good: return "restarting_last_good";
        case supervisor::Phase::rescue: return "rescue";
    }
    return "unknown";
}

const char* outcome_name(supervisor::LiveSwapOutcome o) {
    switch (o) {
        case supervisor::LiveSwapOutcome::idle: return "idle";
        case supervisor::LiveSwapOutcome::in_progress: return "in_progress";
        case supervisor::LiveSwapOutcome::promoted: return "promoted";
        case supervisor::LiveSwapOutcome::rolled_back: return "rolled_back";
        case supervisor::LiveSwapOutcome::rescue: return "rescue";
        case supervisor::LiveSwapOutcome::refused: return "refused";
    }
    return "unknown";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "noopabort" && args.faulty != "earlypromote") {
        std::fprintf(stderr, "unknown fault %s\n", args.faulty.c_str());
        return 2;
    }

    const std::string root = fs::absolute("live-swap-walk-" + std::to_string(args.seed)).string();
    fs::remove_all(root);
    fs::create_directories(root);

    WalkClock clock;
    AcceptAll verifier;
    NoHeld held;
    Peer peer;
    supervisor::FileRecordStore store(root);
    supervisor::Options options;
    options.headless = false;  // Exercise real display-mode frame boundaries (ready_to_switch / rollback_pending).
    options.probation_ms = 2000;
    options.heartbeat_timeout_ms = 50000;
    options.check_timeout_ms = 50000;
    options.max_frame_wait_ms = 50000;
    options.crash_loop_limit = 2;

    std::map<std::string, int> build_ids;
    std::vector<std::string> placed;
    int next_build_salt = 1;
    std::uint64_t next_surf = 100;

    auto id_num = [&](const std::string& id) -> int {
        if (id.empty()) return 0;
        auto it = build_ids.find(id);
        return it == build_ids.end() ? 0 : it->second;
    };

    auto place_new = [&]() -> std::string {
        supervisor::AppPackage pkg;
        const int s = next_build_salt++;
        pkg.server_bytes = "server-" + std::to_string(args.seed) + "-" + std::to_string(s);
        pkg.window_bytes = "window-" + std::to_string(args.seed) + "-" + std::to_string(s);
        std::string id;
        if (!supervisor::place_package(root, store, verifier, pkg, id).ok()) {
            std::fprintf(stderr, "place_package failed\n");
            std::exit(1);
        }
        const int num = static_cast<int>(build_ids.size()) + 1;
        build_ids[id] = num;
        placed.push_back(id);
        return id;
    };

    const std::string first = place_new();
    {
        supervisor::SupervisorRecord saved;
        saved.last_good = first;
        if (!store.save(saved).ok()) return 1;
    }

    auto sup = std::make_unique<supervisor::Supervisor>(root, store, held, peer, clock, options, verifier);
    if (!sup->start().ok()) return 1;
    peer.pass_check(sup->snapshot().last_good_pair, next_surf++);
    if (!sup->step().ok()) return 1;
    sup->on_frame_tick();
    if (sup->snapshot().phase != supervisor::Phase::running) return 1;

    supervisor::LiveSwap live;
    std::vector<std::string> records;

    auto record_state = [&](const char* op, int arg) {
        const supervisor::StatusSnapshot snap = sup->snapshot();
        std::vector<int> shun_nums;
        for (const auto& entry : sup->record().shun) {
            const int n = id_num(entry.id);
            if (n > 0) shun_nums.push_back(n);
        }
        std::sort(shun_nums.begin(), shun_nums.end());
        shun_nums.erase(std::unique(shun_nums.begin(), shun_nums.end()), shun_nums.end());
        std::string shun_set = "{";
        for (std::size_t i = 0; i < shun_nums.size(); ++i) {
            if (i > 0) shun_set += ", ";
            shun_set += std::to_string(shun_nums[i]);
        }
        shun_set += "}";
        const bool lg_alive = snap.last_good_pair != 0 && peer.pair_alive(snap.last_good_pair);
        records.push_back(
            std::string("[op |-> \"") + op + "\", arg |-> " + std::to_string(arg) +
            ", phase |-> \"" + phase_name(snap.phase) + "\"" +
            ", lastGood |-> " + std::to_string(id_num(snap.last_good)) +
            ", supCand |-> " + std::to_string(id_num(snap.candidate)) +
            ", shun |-> " + shun_set +
            ", lgAlive |-> " + (lg_alive ? "TRUE" : "FALSE") +
            ", open |-> " + (live.in_progress() ? "TRUE" : "FALSE") +
            ", outcome |-> \"" + outcome_name(live.outcome()) + "\"" +
            ", lkg |-> " + std::to_string(id_num(live.last_known_good())) +
            ", candidate |-> " + std::to_string(id_num(live.candidate())) + "]");
    };

    record_state("init", 0);

    // Real code-mutant negative controls:
    if (args.faulty == "noopabort") {
        const std::string cand = place_new();
        if (!live.begin(*sup, cand).ok()) return 1;
        record_state("begin_ok", id_num(cand));
        peer.pass_check(sup->snapshot().candidate_pair, next_surf++);
        if (!sup->step().ok()) return 1;
        live.observe(*sup);
        record_state("check_pass", 0);
        sup->on_frame_tick();
        live.observe(*sup);
        record_state("frame_switch", 0);
        // Inject the real code mutant: LiveSwap::abort skips sup.rollback_to("").
        supervisor::LiveSwapFaultAccess::set_noop_abort(live, true);
        (void)live.abort(*sup);
        record_state("abort", 0);
        const std::string defs = "TraceBuilds == 1.." + std::to_string(build_ids.size()) + "\n";
        return walk::write(args.out, "LiveSwapTraceData", records, defs) ? 0 : 1;
    }

    if (args.faulty == "earlypromote") {
        supervisor::WalkFaultAccess::set_early_promote(*sup, true);
        const std::string cand = place_new();
        if (!live.begin(*sup, cand).ok()) return 1;
        record_state("begin_ok", id_num(cand));
        peer.pass_check(sup->snapshot().candidate_pair, next_surf++);
        if (!sup->step().ok()) return 1;
        live.observe(*sup);
        record_state("check_pass", 0);
        sup->on_frame_tick();
        live.observe(*sup);
        record_state("frame_switch", 0);
        const std::string defs = "TraceBuilds == 1.." + std::to_string(build_ids.size()) + "\n";
        return walk::write(args.out, "LiveSwapTraceData", records, defs) ? 0 : 1;
    }

    walk::Random rng(args.seed);
    bool held_this_swap = false;

    while (static_cast<int>(records.size()) - 1 < args.steps) {
        const supervisor::StatusSnapshot snap = sup->snapshot();

        // Stale-view regression path: supervisor promoted while LiveSwap was still open.
        if (snap.phase == supervisor::Phase::running && live.in_progress()) {
            const platform::Status st = live.abort(*sup);
            if (st.ok()) {
                std::fprintf(stderr, "abort_stale unexpectedly succeeded\n");
                return 1;
            }
            record_state("abort_stale", 0);
            continue;
        }

        if (snap.phase == supervisor::Phase::running || snap.phase == supervisor::Phase::rescue) {
            if (!live.in_progress()) {
                // Occasionally test begin_refused (current last_good, shunned build, or invalid id).
                if (rng.below(5) == 0) {
                    std::string bad_id;
                    int arg = 0;
                    const unsigned pick = rng.below(3);
                    if (pick == 0 && !snap.last_good.empty()) {
                        bad_id = snap.last_good;
                        arg = id_num(bad_id);
                    } else if (pick == 1 && !sup->record().shun.empty()) {
                        bad_id = sup->record().shun.front().id;
                        arg = id_num(bad_id);
                    } else {
                        bad_id = "not-a-build";
                        arg = 0;
                    }
                    const platform::Status st = live.begin(*sup, bad_id);
                    if (st.ok()) {
                        std::fprintf(stderr, "begin_refused unexpectedly succeeded\n");
                        return 1;
                    }
                    record_state("begin_refused", arg);
                    continue;
                }

                // Pick an unshunned placed build != last_good, or place a new one.
                std::vector<std::string> candidates;
                for (const std::string& id : placed) {
                    if (id != snap.last_good && !sup->is_shunned(id) && store.is_placed(id)) candidates.push_back(id);
                }
                std::string target;
                if (candidates.empty() || rng.below(3) == 0) {
                    target = place_new();
                } else {
                    target = candidates[rng.below(static_cast<unsigned>(candidates.size()))];
                }
                const platform::Status st = live.begin(*sup, target);
                if (!st.ok()) {
                    std::fprintf(stderr, "begin_ok failed: %s\n", st.what.c_str());
                    return 1;
                }
                held_this_swap = false;
                record_state("begin_ok", id_num(target));
                continue;
            }
        }

        // Occasionally test begin_busy while a swap is open.
        if (live.in_progress() && snap.phase != supervisor::Phase::running && rng.below(14) == 0) {
            const std::string& some = placed[rng.below(static_cast<unsigned>(placed.size()))];
            const platform::Status st = live.begin(*sup, some);
            if (st.code != platform::Code::busy) {
                std::fprintf(stderr, "begin_busy did not return busy\n");
                return 1;
            }
            record_state("begin_busy", id_num(some));
            continue;
        }

        // Occasionally test restart mid-swap (process crash / daemon restart).
        if ((snap.phase == supervisor::Phase::checking || snap.phase == supervisor::Phase::ready_to_switch ||
             snap.phase == supervisor::Phase::probation || snap.phase == supervisor::Phase::rollback_pending) &&
            rng.below(18) == 0) {
            peer.reset();
            sup = std::make_unique<supervisor::Supervisor>(root, store, held, peer, clock, options, verifier);
            if (!sup->start().ok()) return 1;
            live = supervisor::LiveSwap{};
            held_this_swap = false;
            record_state("restart_mid_swap", 0);
            continue;
        }

        if (snap.phase == supervisor::Phase::checking) {
            const bool lg_alive = snap.last_good_pair != 0 && peer.pair_alive(snap.last_good_pair);
            const unsigned pick = rng.below(10);
            if (pick == 0) {
                (void)live.abort(*sup);
                record_state("abort", 0);
            } else if (pick == 1) {
                peer.kill(snap.candidate_pair);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("cand_crash_check", 0);
            } else if (pick == 2 && lg_alive) {
                peer.kill(snap.last_good_pair);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("lg_idle_crash", 0);
            } else {
                peer.pass_check(snap.candidate_pair, next_surf++);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("check_pass", 0);
            }
            continue;
        }

        if (snap.phase == supervisor::Phase::ready_to_switch) {
            const bool lg_alive = snap.last_good_pair != 0 && peer.pair_alive(snap.last_good_pair);
            const unsigned pick = rng.below(10);
            if (pick == 0) {
                (void)live.abort(*sup);
                record_state("abort", 0);
            } else if (pick == 1) {
                peer.kill(snap.candidate_pair);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("cand_crash_check", 0);
            } else if (pick == 2 && lg_alive) {
                peer.kill(snap.last_good_pair);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("lg_idle_crash", 0);
            } else {
                sup->on_frame_tick();
                live.observe(*sup);
                record_state("frame_switch", 0);
            }
            continue;
        }

        if (snap.phase == supervisor::Phase::probation) {
            const bool lg_alive = snap.last_good_pair != 0 && peer.pair_alive(snap.last_good_pair);
            const unsigned pick = rng.below(10);
            if (pick == 0) {
                (void)live.abort(*sup);
                record_state("abort", 0);
            } else if (pick == 1) {
                peer.kill(snap.candidate_pair);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("cand_crash_probation", 0);
            } else if (pick == 2 && lg_alive) {
                peer.kill(snap.last_good_pair);
                if (!sup->step().ok()) return 1;
                live.observe(*sup);
                record_state("lg_idle_crash", 0);
            } else if (!held_this_swap) {
                clock.now += 1000;
                if (!live.poll(*sup).ok()) return 1;
                held_this_swap = true;
                record_state("probation_hold", 0);
            } else if (pick == 3) {
                // Promote directly on supervisor without observe -> next step exercises abort_stale.
                clock.now += 1000;
                if (!sup->step().ok()) return 1;
                record_state("sup_promote_unobserved", 0);
            } else {
                clock.now += 1000;
                if (!live.poll(*sup).ok()) return 1;
                record_state("promote", 0);
            }
            continue;
        }

        if (snap.phase == supervisor::Phase::rollback_pending) {
            sup->on_frame_tick();
            live.observe(*sup);
            const supervisor::Phase next_p = sup->snapshot().phase;
            const char* op = (next_p == supervisor::Phase::restarting_last_good)
                                 ? "frame_rollback_restart"
                                 : (next_p == supervisor::Phase::rescue ? "frame_rollback_rescue" : "frame_rollback");
            record_state(op, 0);
            continue;
        }

        if (snap.phase == supervisor::Phase::restarting_last_good) {
            if (snap.good_ring.size() <= 1 && rng.below(3) == 0) {
                // Exhaust crash_loop_limit to enter rescue cleanly.
                for (int tries = 0; tries < 4 && sup->snapshot().phase == supervisor::Phase::restarting_last_good; ++tries) {
                    peer.kill(sup->snapshot().last_good_pair);
                    if (!sup->step().ok()) return 1;
                }
                live.observe(*sup);
                record_state("restart_lg_fail", 0);
            } else {
                peer.pass_check(snap.last_good_pair, next_surf++);
                if (!sup->step().ok()) return 1;
                sup->on_frame_tick();
                live.observe(*sup);
                record_state("restart_lg_succeed", 0);
            }
            continue;
        }

        std::fprintf(stderr, "unexpected phase %d\n", static_cast<int>(snap.phase));
        return 1;
    }

    const std::string defs = "TraceBuilds == 1.." + std::to_string(build_ids.size()) + "\n";
    return walk::write(args.out, "LiveSwapTraceData", records, defs) ? 0 : 1;
}
