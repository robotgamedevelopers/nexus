// Unit tests of drain and handover (src/server/drain.h, src/server/handover.h): pure logic and MemFs only — no real
// files, processes, sockets, sleeps or clock.

#include "server/drain.h"
#include "server/handover.h"
#include "server/supervise_state.h"
#include "store/fs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace nexus::server;
using namespace nexus::server::handover;
namespace store = nexus::store;

namespace {

int gChecks = 0;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        ++gChecks;                                                                              \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "handover_test FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while (0)

std::string makeHash(char fill) {
    return std::string(64, fill);
}

const std::string kB1 = makeHash('1');
const std::string kB2 = makeHash('2');
const std::string kB3 = makeHash('3');
const std::string kBad = makeHash('b');
const std::string kUntested = makeHash('d');

struct FakePlacement final : PlacementPort {
    std::string cur;
    std::string prev;
    std::set<std::string> placed;
    std::set<std::string> tested;
    std::set<std::string> badFormats;
    std::set<std::string> swaps;  // the builds whose formats state server-swap

    bool takesSwap(const std::string& hash) override { return swaps.count(hash) > 0; }

    FakePlacement() {
        cur = kB1;
        placed = {kB1, kB2, kB3, kBad, kUntested};
        tested = {kB1, kB2, kB3, kBad};
    }

    int active(std::string* current, std::string* previous, builds::Result& r) override {
        *current = cur;
        *previous = prev;
        r.exit = builds::kExitOk;
        return r.exit;
    }

    int checkSwitch(const std::string& hash, builds::Result& r, bool allowUntested) override {
        if (!builds::isHash(hash)) {
            r.err.push_back("not a hash");
            return r.exit = builds::kExitRefused;
        }
        if (placed.find(hash) == placed.end()) {
            r.err.push_back("build " + hash + " is not placed");
            return r.exit = builds::kExitRefused;
        }
        if (!allowUntested && tested.find(hash) == tested.end()) {
            r.err.push_back("build " + hash + " is untested");
            return r.exit = builds::kExitRefused;
        }
        if (!cur.empty() && hash != cur && badFormats.find(hash) != badFormats.end()) {
            r.err.push_back("build " + hash + " cannot read current formats");
            return r.exit = builds::kExitRefused;
        }
        return r.exit = builds::kExitOk;
    }

    int makeCurrent(const std::string& hash, builds::Result& r, bool allowUntested) override {
        const int c = checkSwitch(hash, r, allowUntested);
        if (c != builds::kExitOk) {
            return c;
        }
        if (cur != hash) {
            prev = cur;
            cur = hash;
        }
        return r.exit = builds::kExitOk;
    }
};

struct FakeServer final : ServerPort {
    FakePlacement& placement;
    std::uint64_t& now;
    std::set<std::string> broken = {kBad};
    bool down = false;
    bool legacy = false;
    bool unknownDrain = false;
    std::string build;
    bool draining = false;
    bool turnOpen = false;
    std::uint64_t turnEndsAt = 0;
    bool agents = false;           // a background agent runs (a driver's child-agents count above zero)
    std::uint64_t agentsEndAt = 0;
    int withdrawals = 0;
    std::uint64_t drainLimitMs = 1000;
    std::uint64_t drainDeadline = 0;
    int drainRequests = 0;
    int stopCalls = 0;
    int startCalls = 0;
    int aborts = 0;
    // The swap (docs/builds.md "The swap"): a server that takes one says its pid; asked `swap <hash>` for a build in
    // `swapTargets` it takes it, drains until its swap point (the next round), then execs: its socket is away for
    // `gapPolls` probes, the process alive, and it serves the target with its work as it was. Else it refuses and drains.
    bool takesSwap = false;
    std::set<std::string> swapTargets;
    pid_t pid = 4242;
    std::string swapTo;
    int gapPolls = 2;
    int gapLeft = 0;
    bool crashInGap = false;
    bool loseSwapAnswer = false;  // takes the swap, and its answer is lost (busy past the socket's timeout)
    int swapRequests = 0;
    int swaps = 0;
    // A loop held (busy; the studio, 2026-12-04): until `heldUntil` the server holds its socket and answers nothing, so
    // each probe connects and waits out the socket's timeout (kHeldProbeMs) for no answer (ServerSeen::held). With
    // `holdOnRequestMs` the loop is held from a `swap` or `drain` request on: the request is taken, its answer lost.
    std::uint64_t heldUntil = 0;
    std::uint64_t holdOnRequestMs = 0;
    static constexpr std::uint64_t kHeldProbeMs = 4000;
    int startedBeside = 0;  // starts asked while this server's process still runs
    std::set<std::string> starterUnreadable;  // builds the supervisor that would start them cannot read

    FakeServer(FakePlacement& p, std::uint64_t& clock) : placement(p), now(clock), build(kB1) {}

    bool starterReads(const std::string& hash, std::string* why) override {
        if (starterUnreadable.count(hash) > 0) {
            *why = "the supervisor cannot read " + hash;
            return false;
        }
        return true;
    }

    void tick() {
        if (gapLeft > 0) {
            return;
        }
        if (turnOpen && turnEndsAt > 0 && now >= turnEndsAt) {
            turnOpen = false;
        }
        if (agents && agentsEndAt > 0 && now >= agentsEndAt) {
            agents = false;
        }
        if (down) {
            return;
        }
        if (!swapTo.empty()) {
            gapLeft = gapPolls;  // at its swap point (the next round): the exec
            return;
        }
        // The server's own decision (server/drain.h), as its loop takes it.
        switch (drainVerdict(draining, turnOpen || agents, now >= drainDeadline)) {
        case DrainVerdict::Exit:
            down = true;
            draining = false;
            build.clear();
            break;
        case DrainVerdict::Withdraw:
            draining = false;
            ++withdrawals;
            break;
        case DrainVerdict::Serve:
            break;
        }
    }

    bool holding() {
        if (now >= heldUntil) {
            return false;
        }
        now += kHeldProbeMs;
        return true;
    }

    // The request is taken, then the loop is held past the socket's timeout: its answer is lost.
    bool holdAfterRequest() {
        if (holdOnRequestMs == 0) {
            return false;
        }
        heldUntil = now + holdOnRequestMs;
        now += kHeldProbeMs;
        return true;
    }

    store::Status probe(ServerSeen* out) override {
        *out = ServerSeen{};
        if (holding()) {
            out->held = true;
            return store::Status::ok();
        }
        tick();
        if (gapLeft > 0) {
            if (--gapLeft == 0) {
                if (crashInGap) {
                    down = true;
                    turnOpen = false;
                    agents = false;
                    build.clear();
                } else {
                    build = swapTo;
                    draining = false;
                    ++swaps;
                }
                swapTo.clear();
            }
            return store::Status::ok();
        }
        if (down) {
            return store::Status::ok();
        }
        out->serving = true;
        out->legacy = legacy;
        out->build = legacy ? std::string() : build;
        out->draining = legacy ? false : draining;
        if (takesSwap && !legacy) {
            out->pid = pid;
            out->swapping = swapTo;
        }
        return store::Status::ok();
    }

    DrainReply requestDrain(std::string*) override {
        ++drainRequests;
        tick();
        if (down) {
            return DrainReply::Closed;
        }
        if (unknownDrain) {
            return DrainReply::UnknownRequest;
        }
        if (!draining) {
            draining = true;
            drainDeadline = now + drainLimitMs;
        }
        if (holdAfterRequest()) {
            return DrainReply::Closed;
        }
        tick();
        return DrainReply::Accepted;
    }

    SwapReply requestSwap(const std::string& hash, std::string* why) override {
        ++swapRequests;
        tick();
        if (down || gapLeft > 0) {
            return SwapReply::Closed;
        }
        if (!takesSwap) {
            return SwapReply::UnknownRequest;
        }
        if (swapTargets.count(hash) == 0) {
            if (!draining) {
                draining = true;
                drainDeadline = now + drainLimitMs;
            }
            *why = "build " + hash + " does not take a swap; draining instead";
            return SwapReply::Refused;
        }
        swapTo = hash;  // swapping, not draining (Handover.tla DrainStep)
        if (holdAfterRequest()) {
            return SwapReply::Closed;
        }
        return loseSwapAnswer ? SwapReply::Closed : SwapReply::Accepted;
    }

    bool alive(pid_t p) override { return p == pid && !down; }

    store::Status stop() override {
        ++stopCalls;
        down = true;
        legacy = false;
        draining = false;
        turnOpen = false;
        agents = false;
        build.clear();
        return store::Status::ok();
    }

    StartReply stepStart(const std::string& expectedBuild, std::uint64_t elapsed_ms, std::uint64_t limit_ms,
                         std::string* why) override {
        ++startCalls;
        if (!down) {
            ++startedBeside;
        }
        const std::string launch = placement.cur;
        if (broken.find(launch) != broken.end()) {
            if (elapsed_ms >= limit_ms) {
                *why = "build " + expectedBuild + " timed out before serving";
                return StartReply::Failed;
            }
            *why = "build " + expectedBuild + " exited with code 1 without serving";
            return StartReply::Failed;
        }
        down = false;
        legacy = false;
        draining = false;
        build = launch;
        return StartReply::Waiting;
    }

    void keepStarted() override {}
    void abortStarted() override { ++aborts; }
};

void testDrain() {
    Drain d(500);
    CHECK(!d.draining());
    CHECK(!d.late(0));
    CHECK(d.step(false, 0) == DrainVerdict::Serve);
    CHECK(!d.untilDeadline(0).has_value());

    // The verdict: exit only at a quiet point; work past the deadline withdraws, never exits (Handover.tla).
    CHECK(drainVerdict(false, false, false) == DrainVerdict::Serve);
    CHECK(drainVerdict(false, true, true) == DrainVerdict::Serve);
    CHECK(drainVerdict(true, false, false) == DrainVerdict::Exit);
    CHECK(drainVerdict(true, false, true) == DrainVerdict::Exit);
    CHECK(drainVerdict(true, true, false) == DrainVerdict::Serve);
    CHECK(drainVerdict(true, true, true) == DrainVerdict::Withdraw);

    d.request(100);
    CHECK(d.draining());
    CHECK(!d.late(599));
    CHECK(d.late(600));
    CHECK(d.untilDeadline(100) == std::optional<std::uint64_t>(500));
    CHECK(d.untilDeadline(599) == std::optional<std::uint64_t>(1));
    CHECK(d.untilDeadline(600) == std::optional<std::uint64_t>(0));
    CHECK(d.untilDeadline(900) == std::optional<std::uint64_t>(0));
    CHECK(d.step(true, 100) == DrainVerdict::Serve && d.draining());
    CHECK(d.step(true, 599) == DrainVerdict::Serve && d.draining());

    // A second request while draining preserves the first deadline.
    d.request(400);
    CHECK(d.late(600));

    // Busy at the deadline: withdrawn, and the server is no longer draining (nothing cut).
    CHECK(d.step(true, 600) == DrainVerdict::Withdraw);
    CHECK(!d.draining() && !d.late(600) && !d.untilDeadline(600).has_value());
    CHECK(d.step(true, 700) == DrainVerdict::Serve && d.step(false, 700) == DrainVerdict::Serve);

    // A request after a withdrawal starts a new deadline; quiet before it, the server exits.
    d.request(1000);
    CHECK(d.draining() && !d.late(1499) && d.late(1500));
    CHECK(d.step(true, 1200) == DrainVerdict::Serve);
    CHECK(d.step(false, 1300) == DrainVerdict::Exit);

    // Quiet at once: exit, also past the deadline.
    Drain q(500);
    q.request(0);
    CHECK(q.step(false, 9000) == DrainVerdict::Exit);

    CHECK(statusBuildLine("", false) == "build none");
    CHECK(statusBuildLine("", true) == "build none draining");
    CHECK(statusBuildLine(kB1, false) == "build " + kB1);
    CHECK(statusBuildLine(kB1, true) == "build " + kB1 + " draining");

    ServerSeen seen;
    CHECK(!parseStatusLines("STOPPING", "build none", true, &seen));
    CHECK(parseStatusLines("SERVING", "", false, &seen));
    CHECK(seen.serving && seen.legacy && seen.build.empty() && !seen.draining);

    CHECK(parseStatusLines("SERVING", "build none", true, &seen));
    CHECK(seen.serving && !seen.legacy && seen.build.empty() && !seen.draining);

    CHECK(parseStatusLines("SERVING", "build none draining", true, &seen));
    CHECK(seen.serving && !seen.legacy && seen.build.empty() && seen.draining);

    CHECK(parseStatusLines("SERVING", "build " + kB2, true, &seen));
    CHECK(seen.serving && !seen.legacy && seen.build == kB2 && !seen.draining);

    CHECK(parseStatusLines("SERVING", "build " + kB2 + " draining", true, &seen));
    CHECK(seen.serving && !seen.legacy && seen.build == kB2 && seen.draining);

    CHECK(!parseStatusLines("SERVING", "build not-a-hash", true, &seen));
    CHECK(!parseStatusLines("SERVING", "build " + kB2 + " extra", true, &seen));
    CHECK(!parseStatusLines("SERVING", "other", true, &seen));
}

void testState() {
    for (Stage st : {Stage::Switching, Stage::Draining, Stage::Starting, Stage::RollingBack}) {
        for (const std::string& prev : {std::string(), kB1}) {
            const StateRecord rec{kB2, prev, st};
            const std::string text = formatState(rec);
            StateRecord back;
            std::string why;
            CHECK(readState(text, &back, &why));
            CHECK(back == rec);
        }
    }

    StateRecord bad;
    std::string why;
    CHECK(!readState("", &bad, &why));
    CHECK(!readState("nexus-handover 2\ntarget " + kB2 + "\nprevious none\nstage switching\nend\n", &bad, &why));
    // Torn write missing `end`.
    CHECK(!readState("nexus-handover 1\ntarget " + kB2 + "\nprevious none\nstage switching\n", &bad, &why));
    // Trailing content past `end`.
    CHECK(!readState(formatState(StateRecord{kB2, kB1, Stage::Draining}) + "extra\n", &bad, &why));
    // Invalid target or previous hash.
    CHECK(!readState("nexus-handover 1\ntarget short\nprevious none\nstage switching\nend\n", &bad, &why));
    CHECK(!readState("nexus-handover 1\ntarget " + kB2 + "\nprevious bad\nstage switching\nend\n", &bad, &why));
    // Unknown stage or duplicate field.
    CHECK(!readState("nexus-handover 1\ntarget " + kB2 + "\nprevious none\nstage paused\nend\n", &bad, &why));
    CHECK(!readState("nexus-handover 1\ntarget " + kB2 + "\ntarget " + kB2 + "\nprevious none\nstage switching\nend\n",
                     &bad, &why));
    CHECK(!readState("nexus-handover 1\ntarget " + kB2 + "\nstage switching\nend\n", &bad, &why));
}

void testHandover() {
    // 1. Idle server drains immediately and hands over B1 -> B2.
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(pl.cur == kB2 && pl.prev == kB1);
        CHECK(!srv.down && srv.build == kB2 && !srv.draining);
        CHECK(srv.drainRequests == 1 && srv.stopCalls == 0);
        CHECK(!fs.has("handover/state"));

        // Already serving B2: second call is an immediate no-op.
        Result r2;
        CHECK(h.to(kB2, r2) == kExitOk);
        CHECK(!r2.out.empty() && r2.out[0] == "already serving " + kB2);
        CHECK(srv.drainRequests == 1);

        // Status reports idle and serving B2.
        Result st;
        CHECK(h.status(st) == kExitOk);
        CHECK(st.out.size() == 3);
        CHECK(st.out[0] == "handover idle");
        CHECK(st.out[2] == "server serving " + kB2);
    }

    // 2. Open turn finishes before drain deadline: never cut by stop().
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.turnOpen = true;
        srv.turnEndsAt = 120;
        srv.drainLimitMs = 1000;
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(now >= 120 && now < 1000);
        CHECK(srv.stopCalls == 0);
        CHECK(!srv.turnOpen && srv.build == kB2);
    }

    // 3. A turn outlasting the server's drain deadline is never cut: the server withdraws the drain and serves on,
    //    current goes back to B1, nothing is stopped, and the handover ends deferred (Handover.tla NeverCutsWork).
    //    Then `--interrupt`, the operator's override, hands over and cuts it.
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.turnOpen = true;
        srv.turnEndsAt = 0; // never finishes on its own
        srv.drainLimitMs = 200;
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        std::vector<std::string> steps;
        opts.hook = [&](const std::string& step) { steps.push_back(step); };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitDeferred);
        CHECK(now >= 200 && now < opts.drain_wait_ms);
        CHECK(srv.withdrawals == 1 && srv.stopCalls == 0 && srv.startCalls == 0);
        CHECK(!srv.down && srv.build == kB1 && !srv.draining && srv.turnOpen);
        CHECK(pl.cur == kB1 && pl.prev == kB2);
        CHECK(!fs.has("handover/state"));
        CHECK(!r.err.empty() && r.err[0].find("withdrew the drain") != std::string::npos &&
              r.err[0].find("nothing was cut") != std::string::npos &&
              r.err[0].find("--interrupt") != std::string::npos);
        CHECK(!r.out.empty() && r.out.back() == "deferred: still serving " + kB1);
        // The steps: ask once ("drain"), then poll ("drain_wait"), then roll current back.
        CHECK(std::count(steps.begin(), steps.end(), "drain") == 1);
        CHECK(std::count(steps.begin(), steps.end(), "drain_wait") >= 1);
        CHECK(std::find(steps.begin(), steps.end(), "rollback") != steps.end());
        CHECK(std::find(steps.begin(), steps.end(), "start") == steps.end());

        Result ri;
        CHECK(command("unused", {kB2, "--interrupt", "extra"}, {}, ri) == kExitUsage);
        CHECK(command("unused", {"resume", "--interrupt"}, {}, ri) == kExitUsage);

        Result r2;
        const std::uint64_t began = now;
        CHECK(h.to(kB2, r2, true) == kExitOk);
        CHECK(now - began >= 200);
        CHECK(srv.withdrawals == 2 && srv.stopCalls == 1);
        CHECK(!srv.down && srv.build == kB2 && pl.cur == kB2);
    }

    // 4. Background agents hold the drain like an open turn: the handover waits for them, then hands over.
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.agents = true;
        srv.agentsEndAt = 150;
        srv.drainLimitMs = 1000;
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(now >= 150 && now < 1000);
        CHECK(srv.stopCalls == 0 && srv.withdrawals == 0);
        CHECK(srv.build == kB2);
    }

    // 5. Background agents that outlast the deadline: deferred like a turn, nothing stopped.
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.agents = true;
        srv.drainLimitMs = 300;
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitDeferred);
        CHECK(srv.stopCalls == 0 && srv.agents && srv.build == kB1 && pl.cur == kB1);
    }

    // 6. A server still draining when the handover's own wait ends (a server that never withdraws): deferred, nothing
    //    stopped, current left on the target for the server's own quiet point, no state left behind.
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.turnOpen = true;
        srv.drainLimitMs = 1'000'000;
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        opts.drain_wait_ms = 500;
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitDeferred);
        CHECK(srv.stopCalls == 0 && srv.draining && srv.turnOpen && srv.build == kB1);
        CHECK(pl.cur == kB2);
        CHECK(!fs.has("handover/state"));
        CHECK(!r.err.empty() && r.err[0].find("still draining") != std::string::npos);
    }

    // 7. Pre-drain legacy server (1-line status) and intermediate server (UnknownRequest on drain) use stop().
    for (int mode = 0; mode < 2; ++mode) {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.legacy = (mode == 0);
        srv.unknownDrain = (mode == 1);
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(srv.stopCalls == 1);
        CHECK(srv.build == kB2);
    }

    // 8. Cold start (`resume` when no server is running brings `current` up).
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.down = true;
        srv.build.clear();
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.resume(r) == kExitOk);
        CHECK(!srv.down && srv.build == kB1);
    }
}

void testRollback() {
    // 1. Handover to broken build kBad rolls back to kB1, leaves kB1 serving, and exits kExitRolledBack.
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kBad, r) == kExitRolledBack);
        CHECK(pl.cur == kB1);
        CHECK(pl.prev == kBad); // builds/active pair is (kB1, kBad)
        CHECK(!srv.down && srv.build == kB1);
        CHECK(!fs.has("handover/state"));

        // Post-rollback crash with ~HasState: pl.prev is kBad (broken!), pl.cur is kB1 (working).
        // `resume` when server is down MUST NOT record pl.prev (kBad) as rprev in handover/state!
        srv.down = true;
        srv.build.clear();
        bool checkedState = false;
        opts.hook = [&](const std::string& step) {
            if (step == "start") {
                store::Bytes raw;
                CHECK(fs.read_all("handover/state", raw).is_ok());
                StateRecord rec;
                std::string why;
                CHECK(readState(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()), &rec, &why));
                CHECK(rec.target == kB1);
                CHECK(rec.previous.empty());
                checkedState = true;
            }
        };
        Handover h2(fs, pl, srv, "handover", opts);
        Result r2;
        CHECK(h2.resume(r2) == kExitOk);
        CHECK(checkedState);
        CHECK(!srv.down && srv.build == kB1);
    }

    // 2. First install (`previous` empty) to broken build fails cleanly and clears state.
    {
        store::MemFs fs;
        FakePlacement pl;
        pl.cur.clear();
        pl.prev.clear();
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.down = true;
        srv.build.clear();
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h(fs, pl, srv, "handover", opts);

        Result r;
        CHECK(h.to(kBad, r) == kExitFailed);
        CHECK(!fs.has("handover/state"));
    }

    // 3. `handover kB2` first resumes another's interrupted rollback (kBad -> kB1) whose rollback is refused (kB1
    //    cannot read the current formats): that refusal is not this run's outcome. Its own handover to kB2 serves, so
    //    it exits 0 (install reads any other exit as a failed install), and its own run is not a resume: a switch of
    //    its own refused clears the record it wrote, as any run's own does.
    for (const bool refuseOwnSwitch : {false, true}) {
        store::MemFs fs;
        FakePlacement pl;
        pl.cur = kBad;
        pl.prev = kB1;
        pl.badFormats.insert(kB1);
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.down = true;
        srv.build.clear();
        CHECK(fs.private_dir("handover").is_ok());
        const std::string text = formatState(StateRecord{kBad, kB1, Stage::RollingBack});
        CHECK(fs.write_new("handover/state", std::span<const std::uint8_t>(
                                                 reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))
                  .is_ok());
        Options opts;
        opts.now_ms = [&] { return now; };
        opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        if (refuseOwnSwitch) {
            opts.hook = [&](const std::string& step) {
                if (step == "switch") {
                    pl.badFormats.insert(kB2);
                }
            };
        }
        Handover h(fs, pl, srv, "handover", opts);
        Result r;
        const int code = h.to(kB2, r);
        CHECK(!fs.has("handover/state"));
        if (refuseOwnSwitch) {
            CHECK(code == kExitRefused);
            CHECK(pl.cur == kBad && srv.down);
        } else {
            CHECK(code == kExitOk);
            CHECK(pl.cur == kB2 && !srv.down && srv.build == kB2);
        }
    }
}

struct Cut {};

void testCrash() {
    // 1. Cut at EVERY hook step of both a good handover (kB1 -> kB2) and a broken handover (kB1 -> kBad -> kB1),
    //    then `resume()` finishes from what is on disk.
    for (const std::string& target : {kB2, kBad}) {
        std::vector<std::string> steps;
        {
            store::MemFs fs;
            FakePlacement pl;
            std::uint64_t now = 0;
            FakeServer srv(pl, now);
            Options opts;
            opts.now_ms = [&] { return now; };
            opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
            opts.hook = [&](const std::string& step) {
                if (step != "idle") {
                    steps.push_back(step);
                }
            };
            Handover h(fs, pl, srv, "handover", opts);
            Result r;
            (void)h.to(target, r);
        }
        CHECK(!steps.empty());

        for (std::size_t cutAt = 0; cutAt < steps.size(); ++cutAt) {
            store::MemFs fs;
            FakePlacement pl;
            std::uint64_t now = 0;
            FakeServer srv(pl, now);
            std::size_t seen = 0;
            Options opts;
            opts.now_ms = [&] { return now; };
            opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
            opts.hook = [&](const std::string& step) {
                if (step != "idle" && seen++ == cutAt) {
                    throw Cut{};
                }
            };
            {
                Handover h1(fs, pl, srv, "handover", opts);
                Result r1;
                bool cut = false;
                try {
                    (void)h1.to(target, r1);
                } catch (const Cut&) {
                    cut = true;
                }
                CHECK(cut);
                // Lock was released when h1's Run unwound.
                CHECK(fs.lock_holders("handover", store::LockMode::Exclusive) == 0);
            }

            // Simulate power-cut variant too: server down, then resume!
            for (bool powerCut : {false, true}) {
                store::MemFs fsCopy(fs);
                FakePlacement plCopy = pl;
                std::uint64_t nowCopy = now;
                FakeServer srvCopy(plCopy, nowCopy);
                srvCopy.down = powerCut ? true : srv.down;
                srvCopy.build = powerCut ? std::string() : srv.build;
                srvCopy.draining = powerCut ? false : srv.draining;
                if (powerCut) {
                    fsCopy.crash(fsCopy.plan_all(false));
                }

                Options resOpts;
                resOpts.now_ms = [&] { return nowCopy; };
                resOpts.sleep_ms = [&](std::uint64_t ms) { nowCopy += ms; };
                Handover h2(fsCopy, plCopy, srvCopy, "handover", resOpts);
                Result r2;
                CHECK(h2.resume(r2) == kExitOk);
                CHECK(!fsCopy.has("handover/state"));
                CHECK(!srvCopy.down && !srvCopy.draining);
                CHECK(srvCopy.build == plCopy.cur);
                CHECK(plCopy.cur == kB1 || plCopy.cur == kB2);
            }
        }
    }

    // 2. Unfinished handover to broken kBad cut at `switch` (so pl.cur == kBad!), followed by `handover kB3`
    //    (and kB3 is ALSO broken!): must first resume kBad -> rollback kB1, then try kB3 -> rollback kB1!
    {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv(pl, now);
        srv.broken = {kBad, kB3};

        Options cutOpts;
        cutOpts.now_ms = [&] { return now; };
        cutOpts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        cutOpts.hook = [&](const std::string& step) {
            if (step == "wdrain") {
                throw Cut{};
            }
        };
        {
            Handover h1(fs, pl, srv, "handover", cutOpts);
            Result r1;
            try {
                (void)h1.to(kBad, r1);
            } catch (const Cut&) {
            }
        }
        CHECK(pl.cur == kBad); // active is currently broken kBad!

        Options opts2;
        opts2.now_ms = [&] { return now; };
        opts2.sleep_ms = [&](std::uint64_t ms) { now += ms; };
        Handover h2(fs, pl, srv, "handover", opts2);
        Result r2;
        CHECK(h2.to(kB3, r2) == kExitRolledBack);
        // Because h2 resumed kBad -> kB1 before starting kB3, kB3's rollback restored working kB1, NEVER broken kBad!
        CHECK(pl.cur == kB1);
        CHECK(!srv.down && srv.build == kB1);
        CHECK(!fs.has("handover/state"));
    }

    // 3. Exhaustive MemFs::fail_at(k) + MemFs::crash sweep at every mutating call, followed by resume().
    for (const std::string& target : {kB2, kBad}) {
        std::uint64_t totalCalls = 0;
        {
            store::MemFs probeFs;
            FakePlacement pl;
            std::uint64_t now = 0;
            FakeServer srv(pl, now);
            Options opts;
            opts.now_ms = [&] { return now; };
            opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
            Handover h(probeFs, pl, srv, "handover", opts);
            Result r;
            (void)h.to(target, r);
            totalCalls = probeFs.calls();
        }
        CHECK(totalCalls > 0);

        store::Rng rng(42);
        for (std::uint64_t k = 1; k <= totalCalls; ++k) {
            store::MemFs fs;
            fs.fail_at(k);
            FakePlacement pl;
            std::uint64_t now = 0;
            FakeServer srv(pl, now);
            Options opts;
            opts.now_ms = [&] { return now; };
            opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
            {
                Handover h1(fs, pl, srv, "handover", opts);
                Result r1;
                (void)h1.to(target, r1);
            }
            // Crash with random subset of unsynced ops surviving, server down, then resume.
            fs.crash(fs.plan(rng));
            srv.down = true;
            srv.draining = false;
            srv.build.clear();

            // Leftover `.state-*` files, if any, must be cleaned by resume().
            Handover h2(fs, pl, srv, "handover", opts);
            Result r2;
            CHECK(h2.resume(r2) == kExitOk);
            CHECK(!fs.has("handover/state"));
            std::vector<std::string> leftNames;
            if (fs.list("handover", leftNames).is_ok()) {
                for (const std::string& n : leftNames) {
                    CHECK(n.rfind(kStateTmpPrefix, 0) != 0);
                }
            }
            CHECK(!srv.down && srv.build == pl.cur);
            CHECK(pl.cur == kB1 || pl.cur == kB2);
        }
    }
}

void testRefusals() {
    store::MemFs fs;
    FakePlacement pl;
    pl.badFormats.insert(kB3);
    std::uint64_t now = 0;
    FakeServer srv(pl, now);
    Options opts;
    opts.now_ms = [&] { return now; };
    opts.sleep_ms = [&](std::uint64_t ms) { now += ms; };
    Handover h(fs, pl, srv, "handover", opts);

    Result r;
    // Malformed hash.
    CHECK(h.to("not-a-hash", r) == kExitRefused);
    // Unplaced build.
    CHECK(h.to(makeHash('f'), r) == kExitRefused);
    // Untested build.
    CHECK(h.to(kUntested, r) == kExitRefused);
    // Incompatible formats.
    CHECK(h.to(kB3, r) == kExitRefused);
    CHECK(!fs.has("handover/state"));

    // A target the supervisor that would start it cannot read: refused before anything changes (Handover.tla Inspect).
    {
        srv.starterUnreadable.insert(kB2);
        const std::string curBefore = pl.cur;
        Result ru;
        CHECK(h.to(kB2, ru) == kExitRefused);
        CHECK(pl.cur == curBefore && srv.build == kB1 && !srv.down && !srv.draining);
        CHECK(srv.drainRequests == 0 && srv.stopCalls == 0 && srv.swapRequests == 0 && srv.startCalls == 0);
        CHECK(!fs.has("handover/state"));
        bool said = false;
        for (const std::string& e : ru.err) {
            said = said || e.find("the supervisor cannot read " + kB2) != std::string::npos;
        }
        CHECK(said);
        srv.starterUnreadable.clear();
    }

    // Lock busy for the entire lock_wait_ms (instant via fake clock).
    std::unique_ptr<store::FileLock> otherHold;
    CHECK(fs.private_dir("handover").is_ok());
    CHECK(fs.lock("handover", store::LockMode::Exclusive, otherHold).is_ok());
    const std::uint64_t before = now;
    CHECK(h.to(kB2, r) == kExitBusy);
    CHECK(now - before >= kLockWaitMs);
    otherHold.reset();

    // Resume when no build is current.
    pl.cur.clear();
    pl.prev.clear();
    CHECK(h.resume(r) == kExitRefused);

    // Corrupt handover/state on disk fails cleanly without overwriting anything.
    const std::string badText = "corrupt\n";
    CHECK(fs.write_new("handover/state",
                       std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(badText.data()),
                                                     badText.size()))
              .is_ok());
    CHECK(h.resume(r) == kExitFailed);
    CHECK(h.status(r) == kExitFailed);
}

// Where a launchd agent runs the server (server/launch_agent.h): a command's start is a `launchctl kickstart`, and the
// agent's supervisor resumes `handover/state` once the handover lock is free (Handover.tla Sup, Await, StartServes).
// AgentPort is the command's view of the server: everything as FakeServer, but a start only kicks the agent. The
// supervisor is a second Handover over the same MemFs that forks (FakeServer itself), run from the command's sleeps
// whenever `handover/state` is left (or no server runs) and no one holds the handover lock, as supervision.cpp's
// Check does.
struct AgentPort final : ServerPort {
    FakeServer& srv;
    int kicks = 0;
    bool kicked = false;
    store::MemFs* markOnStop = nullptr;   // set: the server's `stop` writes supervise/stopped (a server before 2026-11-29)

    explicit AgentPort(FakeServer& s) : srv(s) {}

    store::Status probe(ServerSeen* out) override { return srv.probe(out); }
    DrainReply requestDrain(std::string* why) override { return srv.requestDrain(why); }
    store::Status stop() override {
        if (markOnStop != nullptr) {
            CHECK(supervision::writeStoppedMarker(*markOnStop, "supervise").is_ok());
        }
        return srv.stop();
    }
    StartReply stepStart(const std::string& expectedBuild, std::uint64_t elapsed_ms, std::uint64_t limit_ms,
                         std::string* why) override {
        if (!kicked) {
            kicked = true;
            ++kicks;
            return StartReply::Delegated;
        }
        // Awaited under the lock (Fault::HoldLockStart): the supervisor cannot start it, so the start times out.
        if (elapsed_ms >= limit_ms) {
            *why = "build " + expectedBuild + " did not answer SERVING within " + std::to_string(limit_ms) + " ms";
            return StartReply::Failed;
        }
        return StartReply::Waiting;
    }
    void keepStarted() override { kicked = false; }
    void abortStarted() override { kicked = false; }
};

struct AgentRig {
    store::MemFs fs;
    FakePlacement pl;
    std::uint64_t now = 0;
    FakeServer srv{pl, now};
    AgentPort port{srv};
    bool supAlive = true;    // the agent's supervisor runs (launchd keeps it alive)
    bool inSup = false;
    int supRuns = 0;
    int supRolledBack = 0;
    std::vector<std::string> steps;
    bool lockHeldInAwait = false;
    std::function<void()> onAwait;  // called at each of the command's awaits, after the supervisor's turn
    std::unique_ptr<Handover> sup;
    std::unique_ptr<Handover> cli;

    bool stopMarks = false;   // the supervisor before 2026-11-29: supervise/stopped held over an unfinished handover

    explicit AgentRig(Fault fault = Fault::None) : stopMarks(fault == Fault::StopMarks) {
        CHECK(fs.private_dir("supervise").is_ok());
        Options so;
        so.fault = stopMarks ? fault : Fault::None;
        so.now_ms = [this] { return now; };
        so.sleep_ms = [this](std::uint64_t ms) { now += ms; };
        so.lock_wait_ms = 0;
        sup = std::make_unique<Handover>(fs, pl, srv, "handover", so);

        Options co;
        co.fault = fault;
        co.now_ms = [this] { return now; };
        co.sleep_ms = [this](std::uint64_t ms) {
            now += ms;
            supervise();
        };
        co.hook = [this](const std::string& step) {
            if (step != "idle") {
                steps.push_back(step);
            }
            if (step == "await" && cli->holdsLock()) {
                lockHeldInAwait = true;
            }
            if (step == "await" && onAwait) {
                onAwait();
            }
        };
        cli = std::make_unique<Handover>(fs, pl, port, "handover", co);
    }

    bool handoverLockFree() {
        std::unique_ptr<store::FileLock> peek;
        const store::Status ls = fs.lock("handover", store::LockMode::Shared, peek);
        return ls.is_ok() || ls.code() == store::Status::Code::NotFound;
    }

    // supervision.cpp Check: paused while another holds the handover lock; otherwise resumes what is left.
    void supervise() {
        if (!supAlive || inSup || !handoverLockFree()) {
            return;
        }
        // supervise/stopped holds only with no handover unfinished (supervise_state.h stopHolds), and an unfinished
        // handover clears it (yieldStopToHandover). The supervisor before 2026-11-29 exited `stopped` on the marker.
        const bool hasState = fs.has("handover/state");
        const bool marked = fs.has("supervise/stopped");
        const bool wants = stopMarks ? (!marked && (hasState || srv.down))
                                     : ((hasState || srv.down) && !supervision::stopHolds(marked, hasState));
        if (!wants) {
            return;
        }
        if (marked && hasState && !stopMarks) {
            CHECK(supervision::noteHandoverStart(fs, "supervise").is_ok());
        }
        inSup = true;
        Result r;
        const int rc = sup->resume(r);
        CHECK(rc != kExitBusy);
        ++supRuns;
        if (rc == kExitRolledBack) {
            ++supRolledBack;
        }
        inSup = false;
    }

    std::string stateStage() {
        store::Bytes raw;
        if (!fs.read_all("handover/state", raw).is_ok()) {
            return "none";
        }
        StateRecord rec;
        std::string why;
        if (!readState(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()), &rec, &why)) {
            return "damaged";
        }
        return stageName(rec.stage);
    }

    bool sawStep(const std::string& s) const { return std::find(steps.begin(), steps.end(), s) != steps.end(); }
};

void testAgent() {
    // 1. A working target: the command drains, records `starting`, kicks the agent once, hands the lock over and
    //    awaits; the supervisor starts kB2 and clears the state; the command reports it serving.
    {
        AgentRig g;
        Result r;
        CHECK(g.cli->to(kB2, r) == kExitOk);
        CHECK(g.port.kicks == 1);
        CHECK(g.supRuns >= 1);
        CHECK(g.pl.cur == kB2 && g.pl.prev == kB1);
        CHECK(!g.srv.down && g.srv.build == kB2 && !g.srv.draining);
        CHECK(!g.fs.has("handover/state"));
        CHECK(g.sawStep("start") && g.sawStep("await") && !g.lockHeldInAwait);
        CHECK(!g.sawStep("wrollback"));
        CHECK(std::find(r.out.begin(), r.out.end(), "serving " + kB2 + " (previous " + kB1 + ")") != r.out.end());
        CHECK(!g.cli->holdsLock());
    }

    // 2. A broken target: the supervisor's start fails and it rolls back to kB1 itself; the command reports the
    //    rollback (exit 5) and kB1 serves.
    {
        AgentRig g;
        Result r;
        CHECK(g.cli->to(kBad, r) == kExitRolledBack);
        CHECK(g.port.kicks == 1);
        CHECK(g.supRolledBack == 0);  // the supervisor resumes: its own exit is OK once kB1 serves
        CHECK(g.pl.cur == kB1);
        CHECK(!g.srv.down && g.srv.build == kB1);
        CHECK(!g.fs.has("handover/state"));
        CHECK(std::find(r.out.begin(), r.out.end(), "rolled back to " + kB1) != r.out.end());
        CHECK(!r.err.empty());
    }

    // 3. Reversed (the code before 2026-11-29, the studio's 2026-11-28 handover): awaited under the lock, the
    //    supervisor is paused on it, the target's start times out, the rollback's start times out the same way, and
    //    the command fails with no server; the supervisor finishes the rollback only once the command has ended.
    {
        AgentRig g(Fault::HoldLockStart);
        Result r;
        CHECK(g.cli->to(kB2, r) == kExitFailed);
        CHECK(g.port.kicks == 2);
        CHECK(g.supRuns == 0);
        CHECK(g.srv.down);
        CHECK(g.stateStage() == "rolling-back");
        CHECK(!r.err.empty() && r.err.back().find("rollback to " + kB1 + " failed") != std::string::npos);
        g.supervise();
        CHECK(g.supRuns == 1 && !g.srv.down && g.srv.build == kB1 && g.pl.cur == kB1);
        CHECK(!g.fs.has("handover/state"));
    }

    // 4. The agent never comes (its supervisor is not running): the command gives up after agent_wait_ms without the
    //    lock, `starting` stays durable, and a resume (the supervisor once launchd starts it) finishes it.
    {
        AgentRig g;
        g.supAlive = false;
        Result r;
        const std::uint64_t before = g.now;
        CHECK(g.cli->to(kB2, r) == kExitFailed);
        CHECK(g.now - before >= kAgentWaitMs);
        CHECK(g.stateStage() == "starting");
        CHECK(g.handoverLockFree());
        g.supAlive = true;
        g.supervise();
        CHECK(!g.srv.down && g.srv.build == kB2 && g.pl.cur == kB2);
        CHECK(!g.fs.has("handover/state"));
    }

    // 5. A handover left `starting` by a cut run (kB1 -> kB2): `handover kB3` resumes it first through the agent, takes
    //    the lock back once the supervisor has finished it, then hands over to kB3 the same way.
    {
        AgentRig g;
        g.supAlive = false;
        {
            Result r0;
            CHECK(g.cli->to(kB2, r0) == kExitFailed);  // its own run ends; the record stays `starting`
        }
        CHECK(g.stateStage() == "starting" && g.srv.down);
        g.supAlive = true;
        g.steps.clear();
        g.port.kicks = 0;
        Result r;
        CHECK(g.cli->to(kB3, r) == kExitOk);
        CHECK(g.port.kicks == 2);
        CHECK(g.pl.cur == kB3 && g.pl.prev == kB2);
        CHECK(!g.srv.down && g.srv.build == kB3);
        CHECK(!g.fs.has("handover/state"));
        CHECK(std::count(g.steps.begin(), g.steps.end(), "await") >= 2);
        CHECK(std::count(g.steps.begin(), g.steps.end(), "lock") == 2);
    }

    // 7. The supervisor finishes this command's handover to kB2, and another handover (to kB3) runs before the command
    //    looks: what serves then is kB3, current. The command's own handover did finish: it says so and that it has
    //    been superseded, and exits 0, never reporting a failure that is the later handover's doing.
    {
        AgentRig g;
        bool superseded = false;
        g.onAwait = [&] {
            if (!superseded && !g.fs.has("handover/state") && g.srv.build == kB2 && !g.srv.down) {
                superseded = true;
                g.pl.prev = kB2;
                g.pl.cur = kB3;
                g.srv.build = kB3;
            }
        };
        Result r;
        CHECK(g.cli->to(kB2, r) == kExitOk);
        CHECK(superseded);
        CHECK(r.err.empty());
        CHECK(std::find(r.out.begin(), r.out.end(), "build " + kB2 + " was put in place by the launch agent; a later "
                        "handover has since made " + kB3 + " current") != r.out.end());
    }

    // 6. `handover resume` of an interrupted rollback goes through the agent too: the supervisor starts previous.
    {
        AgentRig g;
        CHECK(g.fs.private_dir("handover").is_ok());
        const std::string text = formatState(StateRecord{kBad, kB1, Stage::RollingBack});
        CHECK(g.fs.write_new("handover/state", std::span<const std::uint8_t>(
                                                   reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))
                  .is_ok());
        g.pl.cur = kBad;
        g.pl.prev = kB1;
        g.srv.down = true;
        g.srv.build.clear();
        Result r;
        CHECK(g.cli->resume(r) == kExitOk);
        CHECK(g.port.kicks == 1);
        CHECK(g.pl.cur == kB1 && !g.srv.down && g.srv.build == kB1);
        CHECK(!g.fs.has("handover/state"));
    }

    // 7. `handover kB2 --interrupt` while a turn runs that would outlast the drain, with a server whose `stop` writes
    //    supervise/stopped (8379317, the studio's 2026-11-29 19:55 handover): the command stops it once the interrupt's
    //    grace passes (not at the drain's deadline), its start clears the marker, and the supervisor starts kB2.
    {
        AgentRig g;
        g.port.markOnStop = &g.fs;
        g.srv.drainLimitMs = kDrainMs;
        g.srv.turnOpen = true;
        const std::uint64_t before = g.now;
        Result r;
        CHECK(g.cli->to(kB2, r, true) == kExitOk);
        CHECK(g.srv.stopCalls == 1 && g.srv.withdrawals == 0);
        CHECK(g.now - before < kDrainMs);
        CHECK(g.supRuns >= 1);
        CHECK(!g.srv.down && g.srv.build == kB2 && g.pl.cur == kB2);
        CHECK(!g.fs.has("supervise/stopped"));
        CHECK(!g.fs.has("handover/state"));
    }

    // 8. Reversed (Fault::StopMarks, the code before 2026-11-29): the marker the stop wrote stays, the supervisor the
    //    start is handed to exits `stopped` without starting anything, the command gives up, and no build serves.
    {
        AgentRig g(Fault::StopMarks);
        g.port.markOnStop = &g.fs;
        g.srv.drainLimitMs = kDrainMs;
        g.srv.turnOpen = true;
        Result r;
        CHECK(g.cli->to(kB2, r, true) == kExitFailed);
        CHECK(g.supRuns == 0);
        CHECK(g.srv.down);
        CHECK(g.fs.has("supervise/stopped"));
        CHECK(g.stateStage() == "starting");
        CHECK(!r.err.empty() && r.err.back().find("supervise/stopped is set") != std::string::npos);
    }

    // 9. The person's `nexus-server stop` left supervise/stopped, and a handover is unfinished (`starting`, its
    //    command cut): the supervisor resumes it anyway and clears the marker; with no handover unfinished the stop
    //    holds and nothing starts.
    {
        AgentRig g;
        CHECK(g.fs.private_dir("handover").is_ok());
        const std::string text = formatState(StateRecord{kB2, kB1, Stage::Starting});
        CHECK(g.fs.write_new("handover/state", std::span<const std::uint8_t>(
                                                   reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))
                  .is_ok());
        CHECK(supervision::writeStoppedMarker(g.fs, "supervise").is_ok());
        g.pl.cur = kB2;
        g.pl.prev = kB1;
        g.srv.down = true;
        g.srv.build.clear();
        g.supervise();
        CHECK(g.supRuns == 1 && !g.srv.down && g.srv.build == kB2);
        CHECK(!g.fs.has("supervise/stopped") && !g.fs.has("handover/state"));

        CHECK(g.srv.stop().is_ok());
        CHECK(supervision::writeStoppedMarker(g.fs, "supervise").is_ok());
        g.supervise();
        CHECK(g.supRuns == 1 && g.srv.down);
    }
}

// The swap from the handover's side (Handover.tla DrainStep, DrainWait, SrvSwap; docs/builds.md "The swap").
void testSwap() {
    struct Rig {
        store::MemFs fs;
        FakePlacement pl;
        std::uint64_t now = 0;
        FakeServer srv{pl, now};
        Options opts;
        Rig() {
            opts.now_ms = [this] { return now; };
            opts.sleep_ms = [this](std::uint64_t ms) { now += ms; };
            srv.takesSwap = true;
            srv.swapTargets = {kB2, kB3};
            pl.swaps = {kB2, kB3};
            srv.turnOpen = true;  // an AI at work: a turn open that never ends by itself, and a background agent
            srv.agents = true;
        }
    };

    // 1. A server that takes a swap, at work, is swapped: asked `swap`, never `drain`, never stopped, no target
    //    started beside it; it serves B2 with its turn and agents running (SwapKeepsWork), across the exec's gap.
    {
        Rig g;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.pl.cur == kB2 && g.pl.prev == kB1);
        CHECK(g.srv.build == kB2 && !g.srv.down && !g.srv.draining);
        CHECK(g.srv.turnOpen && g.srv.agents);
        CHECK(g.srv.swapRequests == 1 && g.srv.swaps == 1);
        CHECK(g.srv.drainRequests == 0 && g.srv.stopCalls == 0 && g.srv.startCalls == 0);
        CHECK(!r.out.empty() && r.out.back() == "serving " + kB2 + " (previous " + kB1 + ")");
        CHECK(r.err.empty());
        CHECK(!g.fs.has("handover/state"));
    }

    // 2. A target that does not take a swap (formats with no server-swap: HSwapToOlder) is never asked for: the server
    //    is drained, and the handover goes on as a drain's: the work outlasts the deadline, the drain is withdrawn,
    //    nothing is cut, and the handover is deferred.
    {
        Rig g;
        g.pl.swaps = {kB3};
        g.srv.drainLimitMs = 200;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitDeferred);
        CHECK(g.srv.swapRequests == 0 && g.srv.swaps == 0 && g.srv.drainRequests == 1);
        CHECK(g.srv.build == kB1 && g.srv.turnOpen && g.srv.agents && g.srv.stopCalls == 0 && g.srv.startCalls == 0);
        CHECK(g.pl.cur == kB1);
    }

    // 3. Refused by the server all the same (its own check of the target), and idle: it drains instead, the drain
    //    exits, and the target is started, as before the swap; the handover says why.
    {
        Rig g;
        g.srv.swapTargets = {};
        g.srv.turnOpen = false;
        g.srv.agents = false;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.build == kB2 && g.srv.swaps == 0 && g.srv.startCalls >= 1 && g.srv.stopCalls == 0);
        CHECK(g.srv.swapRequests == 1 && !r.err.empty() && r.err[0].find("did not swap to " + kB2) != std::string::npos);
    }

    // 4. A server from before the swap (no pid in its status) is drained, never asked to swap.
    {
        Rig g;
        g.srv.takesSwap = false;
        g.srv.turnOpen = false;
        g.srv.agents = false;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.swapRequests == 0 && g.srv.drainRequests == 1 && g.srv.build == kB2);
    }

    // 5. The exec's gap is never taken for a server gone: with the socket away longer than a few polls, nothing is
    //    started while the process runs; it serves B2 when it comes back.
    {
        Rig g;
        g.srv.gapPolls = 50;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.startCalls == 0 && g.srv.swaps == 1 && g.srv.build == kB2 && g.srv.turnOpen);
    }

    // 6. A process that never answers again within the start limit, still running: the handover fails saying so,
    //    and starts nothing beside it.
    {
        Rig g;
        g.srv.gapPolls = 1000000;
        g.opts.start_wait_ms = 2000;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) != kExitOk);
        CHECK(g.srv.startCalls == 0 && g.srv.stopCalls == 0);
        bool said = false;
        for (const std::string& e : r.err) {
            said = said || e.find("still runs, so nothing was started beside it") != std::string::npos;
        }
        CHECK(said);
    }

    // 7. The target crashes once exec'd (SwapCrashed): the process ends, and the handover starts B2 as for any target
    //    that is down.
    {
        Rig g;
        g.srv.crashInGap = true;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.swaps == 0 && g.srv.startCalls >= 1 && g.srv.build == kB2);
    }

    // 8. A swap asked by a command that ended before it was carried out is waited for, never asked again
    //    (DrainStep: srv.to # 0).
    {
        Rig g;
        g.srv.swapTo = kB2;
        g.pl.cur = kB2;
        g.pl.prev = kB1;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.swapRequests == 0 && g.srv.drainRequests == 0 && g.srv.swaps == 1 && g.srv.build == kB2);
        CHECK(g.srv.turnOpen && g.srv.agents);
    }

    // 10. `handover <build> --interrupt` never asks a swap, even of a server and a target that take one
    //     (InterruptNeverSwaps; the studio, 2026-11-30: the running build could not read the target and refused): it
    //     drains, the work outlasts the interrupt's grace and is stopped as the operator asked, and B2 is started.
    {
        Rig g;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r, true) == kExitOk);
        CHECK(g.srv.swapRequests == 0 && g.srv.swaps == 0 && g.srv.drainRequests == 1);
        CHECK(g.srv.stopCalls == 1 && g.srv.startCalls >= 1 && g.srv.build == kB2);
        CHECK(g.pl.cur == kB2 && g.pl.prev == kB1);
    }

    // 11. A swap taken whose answer is lost (the server busy past the socket's timeout; the studio's rollback,
    //     2026-12-02): the exec's gap is waited out as a swap's, nothing is started beside the process, and it serves
    //     B2 with its work. Before, the gap read as a server gone, and a start was asked mid-swap.
    {
        Rig g;
        g.srv.loseSwapAnswer = true;
        g.srv.gapPolls = 5;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.swapRequests == 1 && g.srv.swaps == 1 && g.srv.build == kB2);
        CHECK(g.srv.startCalls == 0 && g.srv.stopCalls == 0 && g.srv.drainRequests == 0);
        CHECK(g.srv.turnOpen && g.srv.agents);
    }

    // 12. The studio, 2026-12-04: the swap asked of a server whose loop is then held some 44 s (longer than the exec's
    //     30 s limit): the request is taken and its answer lost, every probe connects and gets no answer (held), then
    //     it swaps at its swap point and serves B2. Its silence is not the exec's gap: the install succeeds, nothing is
    //     started beside it. Before, the held loop was timed as a gap and the handover failed ("has not answered on its
    //     socket for 30 s") while the server went on to swap and serve the target.
    {
        Rig g;
        g.srv.holdOnRequestMs = 44000;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.swapRequests == 1 && g.srv.swaps == 1 && g.srv.build == kB2 && g.pl.cur == kB2);
        CHECK(g.srv.startCalls == 0 && g.srv.stopCalls == 0 && g.srv.drainRequests == 0);
        CHECK(g.srv.turnOpen && g.srv.agents);
        CHECK(r.err.empty());
        CHECK(!r.out.empty() && r.out.back() == "serving " + kB2 + " (previous " + kB1 + ")");
        CHECK(!g.fs.has("handover/state"));
    }

    // 13. A loop held past the drain's own deadline fails the handover loudly, naming the held loop and the process,
    //     and starts and stops nothing; the exec's limit is not what ends it.
    {
        Rig g;
        g.srv.holdOnRequestMs = 1000000000;
        g.opts.drain_wait_ms = 40000;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) != kExitOk);
        CHECK(g.srv.startCalls == 0 && g.srv.stopCalls == 0 && g.srv.swaps == 0);
        bool said = false;
        for (const std::string& e : r.err) {
            said = said || (e.find("process 4242") != std::string::npos &&
                            e.find("has not answered `status` for the drain's 40 s: its loop is held") !=
                                std::string::npos);
        }
        CHECK(said);
    }

    // 14. A server that takes no swap, held a while after `drain`: a held loop is never a server gone, so no start is
    //     asked while its process runs; it drains at its quiet point and the target starts. Before, the first
    //     unanswered probe went straight to the start, beside the running server.
    {
        Rig g;
        g.srv.takesSwap = false;
        g.srv.turnOpen = false;
        g.srv.agents = false;
        g.srv.holdOnRequestMs = 10000;
        Handover h(g.fs, g.pl, g.srv, "handover", g.opts);
        Result r;
        CHECK(h.to(kB2, r) == kExitOk);
        CHECK(g.srv.startedBeside == 0 && g.srv.startCalls >= 1 && g.srv.build == kB2);
        CHECK(g.srv.drainRequests == 1 && g.srv.stopCalls == 0);
    }

    // 9. Status lines: the third, `pid <n>` and ` swapping <hash>`, read and refused.
    {
        ServerSeen seen;
        CHECK(statusPidLine(77, "") == "pid 77");
        CHECK(statusPidLine(77, kB2) == "pid 77 swapping " + kB2);
        CHECK(parseStatusPid("pid 77", &seen) && seen.pid == 77 && seen.swapping.empty());
        CHECK(parseStatusPid("pid 77 swapping " + kB2, &seen) && seen.pid == 77 && seen.swapping == kB2);
        ServerSeen kept;
        kept.pid = 5;
        for (const std::string& bad : {std::string("pid"), std::string("pid "), std::string("pid 0"),
                                       std::string("pid 07"), std::string("pid -1"), std::string("pid 9999999999"),
                                       std::string("pid 3 swapping"), std::string("pid 3 swapping nothash"),
                                       std::string("pid 3 draining"), std::string("build " + kB2)}) {
            CHECK(!parseStatusPid(bad, &kept));
        }
        CHECK(kept.pid == 5);
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : std::string();
    const struct {
        const char* name;
        void (*fn)();
    } groups[] = {
        {"drain", testDrain},
        {"state", testState},
        {"handover", testHandover},
        {"rollback", testRollback},
        {"crash", testCrash},
        {"refusals", testRefusals},
        {"agent", testAgent},
        {"swap", testSwap},
    };
    int ran = 0;
    for (const auto& g : groups) {
        if (only.empty() || only == g.name) {
            g.fn();
            ++ran;
        }
    }
    if (ran == 0) {
        std::fprintf(stderr, "handover_test: unknown group `%s`\n", only.c_str());
        return 2;
    }
    std::printf("handover_test (%s): %d checks passed\n", only.empty() ? "all" : only.c_str(), gChecks);
    return 0;
}
