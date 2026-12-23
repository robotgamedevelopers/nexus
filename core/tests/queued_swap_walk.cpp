// The daemon's queued swap, walked for CoreQueuedSwapTrace.tla (swap row 3.10): the real Daemon and Supervisor on a
// fake clock (daemon_drain_rig.h), driven in a seeded walk. Each step is a frame (the clock a second on, then
// Daemon::step), a swap queued in swap.next for a placed build other than last_good, or the peer's answer to the next
// drain changed (busy, withdrawn, or handed over). After each step the record holds the queue's files, the daemon's
// claim, refusal time and retry time (DaemonWalkAccess), and whether the supervisor is idle, every time in whole
// seconds from the walk's start. --faulty-retryforever plants the daemon before row 3.10 (a busy refusal asked again
// for ever) and keeps the server busy with a swap queued, so the claim outlives the wait; the trace check must refuse
// it.
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "daemon_drain_rig.h"
#include "walk.h"

namespace nexus::core::supervisor {
struct DaemonWalkAccess {
    static void plant_retry_forever(Daemon& d) { d.fault_retry_forever_ = true; }
    static bool dispatched(const Daemon& d) { return d.queued_swap_dispatched_; }
    static std::int64_t refused_since_ms(const Daemon& d) { return d.queue_refused_since_ms_; }
    static std::int64_t retry_ms(const Daemon& d) { return d.queue_retry_ms_; }
};
}  // namespace nexus::core::supervisor

using namespace daemon_drain;
using nexus::core::supervisor::DaemonWalkAccess;

namespace {

const char* const kBusy = "draining: work is still running (an open turn or a background agent)";

std::string withdrawn_refusal() {
    return std::string(interface::kDrainWithdrawn) +
           ": work was still running when its deadline passed (an open turn or a background agent), so this build "
           "serves on; nothing was cut. Hand over again at a quiet point";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool retry_forever = args.faulty == "retryforever";
    if (!args.faulty.empty() && !retry_forever) return 2;
    try {
        Rig rig("queued_swap_walk", false);
        const std::string b = rig.place("b");
        const std::vector<std::string> builds{rig.a, b, rig.c};
        supervisor::Daemon daemon = rig.daemon();
        if (retry_forever) DaemonWalkAccess::plant_retry_forever(daemon);
        daemon.start();
        for (int i = 0; i < 10 && !rig.serving_a(); ++i) {
            rig.clock.now += 1000;
            daemon.step();
        }
        need(rig.serving_a(), "the last good build runs before the walk");
        const std::int64_t base = rig.clock.now;
        auto secs = [&](std::int64_t ms) { return ms <= base ? std::int64_t{0} : (ms - base) / 1000; };

        std::string answer = "busy";
        auto set_answer = [&](const std::string& a) {
            answer = a;
            rig.peer.accept = a == "handover";
            rig.peer.refusal = a == "withdrawn" ? withdrawn_refusal() : std::string(kBusy);
        };
        set_answer("busy");

        std::vector<std::string> records;
        auto emit = [&](const char* op) {
            const auto phase = rig.sup.snapshot().phase;
            const std::int64_t since = DaemonWalkAccess::refused_since_ms(daemon);
            records.push_back(
                std::string("[op |-> \"") + op + "\", answer |-> \"" + answer + "\", clock |-> " +
                std::to_string(secs(rig.clock.now)) +
                ", pending |-> " + walk::boolean(fs::exists(rig.root + "/swap.next")) +
                ", claimed |-> " + walk::boolean(fs::exists(rig.root + "/swap.inflight")) +
                ", dispatched |-> " + walk::boolean(DaemonWalkAccess::dispatched(daemon)) +
                ", since |-> " + (since < 0 ? std::string("-1") : std::to_string(secs(since))) +
                ", retryAt |-> " + std::to_string(secs(DaemonWalkAccess::retry_ms(daemon))) +
                ", swapping |-> " +
                walk::boolean(phase != supervisor::Phase::running && phase != supervisor::Phase::rescue) + "]");
        };
        emit("start");

        walk::Random random(args.seed);
        for (int step = 0; step < args.steps; ++step) {
            const bool queued = fs::exists(rig.root + "/swap.next");
            if (!queued && (retry_forever ? step == 0 : random.below(25) == 0)) {
                const std::string last_good = rig.sup.snapshot().last_good;
                std::vector<std::string> others;
                for (const auto& id : builds) {
                    if (id != last_good && !rig.sup.is_shunned(id)) others.push_back(id);
                }
                need(!others.empty(), "a build to swap to");
                rig.publish(others[random.below(static_cast<unsigned>(others.size()))]);
                emit("publish");
            } else if (!retry_forever && random.below(300) == 0) {
                // A change of answer, busy half the time: refusals run long enough to reach the wait.
                const unsigned pick = random.below(4);
                const std::string next = pick < 2 ? "busy" : pick == 2 ? "withdrawn" : "handover";
                if (next == answer) {
                    rig.clock.now += 1000;
                    daemon.step();
                    emit("frame");
                } else {
                    set_answer(next);
                    emit("answer");
                }
            } else {
                rig.clock.now += 1000;
                daemon.step();
                emit("frame");
            }
        }
        need(rig.peer.starts >= 1, "the last good build was started");
        return walk::write(args.out, "CoreQueuedSwapTraceData", records, "") ? 0 : 1;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "queued_swap_walk: %s\n", ex.what());
        return 1;
    }
}
