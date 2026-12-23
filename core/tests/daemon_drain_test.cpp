// Swap row 3.10 (t-sp-upgrade-keeps), core's half: a queued swap does not wait for ever on a server that refuses its
// drain. The daemon asks again while the server waits for open work (core/supervisor/daemon.cpp take_queued_swap,
// once a second), but it gives the swap up, cutting nothing, when the server says its drain was withdrawn, and it
// gives up by itself once a drain has been refused for longer than v1.0.80's handover waited.
//
// v1.0.80: a draining server withdraws its drain when work outlasts kDrainMs (10 minutes, src/server/drain.h:33) and
// serves on; the handover that asked is deferred, never retried by itself (src/server/handover.cpp:1210-1228, exit
// kExitDeferred = 6, handover.h:50), and the handover's own wait is kDrainMs + 30 s (kDrainWaitMs, handover.h:69).
//
// Unit test: a fake clock, a fake application peer whose drain answers are scripted, a headless window, and the record
// on files in the test's own working directory. No real time, no sockets, no processes.
//
// Two cases, chosen by the argument (withdrawn, refused-wait), each its own CTest. Each states core behaviour v2 lacks
// yet at one expected point (expect_v1): there, and only there, main prints "core-daemon-drain <case>: EXPECTED-FAIL
// row 3.10", which the test's PASS_REGULAR_EXPRESSION matches. Every other check is a hard failure that prints no
// such line.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "daemon_drain_rig.h"

using namespace daemon_drain;

namespace {

// v1.0.80 src/server/drain.h:33 and src/server/handover.h:69.
constexpr std::int64_t kV1DrainMs = 10 * 60 * 1000;
constexpr std::int64_t kV1DrainWaitMs = kV1DrainMs + 30'000;

// Thrown only by expect_v1, at a case's single expected point.
struct V1NotMet {};

void expect_v1(bool met) {
    if (!met) throw V1NotMet{};
}

// While the server waits for open work the daemon asks again; once the server says its drain was withdrawn, the queued
// swap is given up: not asked again, the running build kept, the target not shunned (deferred is not its fault).
void case_withdrawn() {
    Rig rig("withdrawn");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    for (int i = 0; i < 4; ++i) {
        rig.clock.now += 100;
        daemon.step();
    }
    need(rig.peer.drains >= 1, "the queued swap asked for a drain");
    need(rig.serving_a(), "the running build serves");
    need(fs::exists(rig.root + "/swap.inflight"), "the swap is claimed");

    // Waiting on an open turn: asked again, about once a second.
    const int asked = rig.peer.drains;
    rig.run_for(daemon, 5000);
    need(rig.peer.drains >= asked + 4, "a busy drain is asked again about once a second");
    need(rig.serving_a() && fs::exists(rig.root + "/swap.inflight"), "the claim stands while the server waits");

    // The server withdraws its drain: the swap is deferred, once.
    rig.peer.refusal = std::string(interface::kDrainWithdrawn) +
                       ": work was still running when its deadline passed (alpha (an open turn)), so this build serves "
                       "on; nothing was cut";
    rig.run_for(daemon, 2000);
    const int at_withdrawal = rig.peer.drains;
    expect_v1(rig.queue_empty());
    rig.run_for(daemon, 60'000);
    need(rig.peer.drains == at_withdrawal, "a deferred swap is not asked again");
    need(rig.serving_a(), "the running build serves on");
    need(!rig.sup.is_shunned(rig.c), "the target is not shunned");
    need(rig.peer.starts == 1, "no candidate was started");
}

// A server that never says withdrawn (an older build) still does not hold a queued swap for ever: the daemon stops
// asking once its drain has been refused for longer than v1's handover waited (kDrainMs + 30 s).
void case_refused_wait() {
    Rig rig("refused-wait");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    for (int i = 0; i < 4; ++i) {
        rig.clock.now += 100;
        daemon.step();
    }
    need(rig.peer.drains >= 1, "the queued swap asked for a drain");
    rig.run_for(daemon, kV1DrainWaitMs - 5000);
    need(fs::exists(rig.root + "/swap.inflight") && rig.serving_a(), "inside v1's wait the claim stands");
    rig.run_for(daemon, 10'000);
    const int at_give_up = rig.peer.drains;
    expect_v1(rig.queue_empty());
    rig.run_for(daemon, 60'000);
    need(rig.peer.drains == at_give_up, "a deferred swap is not asked again");
    need(rig.serving_a(), "the running build serves on");
    need(!rig.sup.is_shunned(rig.c), "the target is not shunned");
}

// After a deferral the next queued swap gets a whole wait of its own: the refusal time is not carried over (a stale one
// would give the new swap up at its first refusal).
void case_fresh_wait() {
    Rig rig("fresh-wait");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    rig.run_for(daemon, 3000);
    need(rig.peer.drains >= 1, "the queued swap asked for a drain");
    rig.run_for(daemon, kV1DrainWaitMs + 2000);
    need(rig.queue_empty(), "the first swap was given up after the wait");
    const int at_give_up = rig.peer.drains;
    rig.publish(rig.c);
    rig.run_for(daemon, 3000);
    need(rig.peer.drains > at_give_up, "the second swap asked for a drain");
    need(fs::exists(rig.root + "/swap.inflight"), "the second swap is claimed, not given up at once");
    rig.run_for(daemon, kV1DrainWaitMs - 10'000);
    need(fs::exists(rig.root + "/swap.inflight") && rig.serving_a(), "inside its own wait the second claim stands");
    rig.run_for(daemon, 15'000);
    need(rig.queue_empty() && rig.serving_a(), "the second swap is given up after its own wait");
    need(!rig.sup.is_shunned(rig.c), "the target is not shunned");
}

// Refused while the server waits on work, then handed over: the swap starts, the claim is kept through the check and
// probation, and is removed once the new build runs. A later swap refused gets a whole wait (the refusals before the
// hand-over are not counted).
void case_handover() {
    Rig rig("handover");
    const std::string b = rig.place("b");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    rig.run_for(daemon, 120'000);
    need(rig.serving_a() && fs::exists(rig.root + "/swap.inflight"), "refused for two minutes, the claim stands");
    rig.peer.accept = true;
    rig.run_for(daemon, 1000);
    need(rig.sup.snapshot().phase != supervisor::Phase::running, "the handed-over swap started");
    need(fs::exists(rig.root + "/swap.inflight"), "the claim is kept while the swap runs");
    for (int i = 0; i < 30 && rig.sup.snapshot().phase != supervisor::Phase::running; ++i) rig.run_for(daemon, 1000);
    rig.run_for(daemon, 1000);
    const auto snap = rig.sup.snapshot();
    need(snap.phase == supervisor::Phase::running && snap.last_good == rig.c, "the swapped-to build runs as last_good");
    need(rig.queue_empty(), "the claim is removed once the supervisor is idle");
    rig.peer.accept = false;
    rig.publish(b);
    rig.run_for(daemon, kV1DrainWaitMs - 10'000);
    need(fs::exists(rig.root + "/swap.inflight"), "a later refused swap gets a whole wait");
    rig.run_for(daemon, 15'000);
    need(rig.queue_empty() && rig.sup.snapshot().last_good == rig.c, "the later swap is given up, the running build kept");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: core_daemon_drain_test <withdrawn|refused-wait|fresh-wait|handover>\n";
        return 2;
    }
    const std::string which = argv[1];
    try {
        if (which == "withdrawn") case_withdrawn();
        else if (which == "refused-wait") case_refused_wait();
        else if (which == "fresh-wait") case_fresh_wait();
        else if (which == "handover") case_handover();
        else {
            std::cerr << "unknown case\n";
            return 2;
        }
        std::cout << "core-daemon-drain " << which << ": PASS\n";
        return 0;
    } catch (const V1NotMet&) {
        std::cout << "core-daemon-drain " << which << ": EXPECTED-FAIL row 3.10\n";
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "core-daemon-drain " << which << ": FAIL: " << ex.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "core-daemon-drain " << which << ": FAIL: unknown exception\n";
        return 1;
    }
}
