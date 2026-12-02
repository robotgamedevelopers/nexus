// Unit tests for src/server/supervision.{h,cpp} and src/server/supervise_state.{h,cpp} (label `unit`: no real files,
// sockets, processes, or sleeps).

#include "server/supervision.h"
#include "store/fs.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace store = nexus::store;
using namespace nexus::server;
using namespace nexus::server::supervision;

namespace {

int gChecks = 0;

#define CHECK(cond)                                                                                      \
    do {                                                                                                 \
        ++gChecks;                                                                                       \
        if (!(cond)) {                                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
            std::exit(1);                                                                                \
        }                                                                                                \
    } while (0)

const std::string kB1(64, '1');
const std::string kB2(64, '2');
const std::string kB3(64, '3');

class FakePlacement final : public handover::PlacementPort {
public:
    std::string cur = kB1;
    std::string prev;
    std::set<std::string> placed{kB1, kB2, kB3};
    std::set<std::string> tested{kB1, kB2, kB3};
    std::set<std::string> unreadable;  // builds this supervisor cannot read or verify (damaged, or too new)
    int switchCount = 0;
    std::vector<std::string> history;

    int active(std::string* current, std::string* previous, builds::Result& r) override {
        r = {};
        *current = cur;
        *previous = prev;
        return builds::kExitOk;
    }

    int checkSwitch(const std::string& hash, builds::Result& r, bool allowUntested) override {
        r = {};
        if (unreadable.count(hash) > 0) {
            r.err.push_back("build " + hash + " is damaged");
            r.exit = builds::kExitFailed;
            return r.exit;
        }
        if (placed.count(hash) == 0) {
            r.err.push_back("build " + hash + " is not placed");
            r.exit = builds::kExitRefused;
            return r.exit;
        }
        if (!allowUntested && tested.count(hash) == 0) {
            r.err.push_back("build " + hash + " has no test evidence");
            r.exit = builds::kExitRefused;
            return r.exit;
        }
        return builds::kExitOk;
    }

    int makeCurrent(const std::string& hash, builds::Result& r, bool allowUntested) override {
        if (checkSwitch(hash, r, allowUntested) != builds::kExitOk) {
            return r.exit;
        }
        if (cur != hash) {
            prev = cur;
            cur = hash;
            ++switchCount;
            history.push_back(hash);
        }
        return builds::kExitOk;
    }
};

class FakeHandoverGate final : public HandoverGate {
public:
    explicit FakeHandoverGate(store::Fs&) {}

    bool externalLocked = false;
    int resumeCalls = 0;
    bool lastResumeLockHeld = false;

    bool isLockedByOther() override { return externalLocked; }

    store::Status resumeIfNeeded(bool lockAlreadyHeld = false) override {
        ++resumeCalls;
        lastResumeLockHeld = lockAlreadyHeld;
        return store::Status::ok();
    }
};

class FakeChildPort final : public ChildPort {
public:
    enum class Mode { Healthy, StartupFail, CrashOnWatch };

    std::map<std::string, Mode> modes{{kB1, Mode::Healthy}, {kB2, Mode::Healthy}, {kB3, Mode::Healthy}};
    std::map<std::string, int> crashQuota;  // optional transient crash count before becoming healthy
    ChildObs current;
    std::vector<std::string> spawned;
    int drainCalls = 0;
    int stopCalls = 0;
    int downLooks = 0;  // looks that answer as no server (a swap's exec, the control socket gone for a moment)

    store::Status inspect(ChildObs* out) override {
        if (downLooks > 0) {
            --downLooks;
            *out = ChildObs{};
            return store::Status::ok();
        }
        *out = current;
        return store::Status::ok();
    }

    store::Status spawn(const std::string& expectedBuild, std::uint64_t, ChildObs* out) override {
        spawned.push_back(expectedBuild);
        const Mode m = modes.count(expectedBuild) ? modes[expectedBuild] : Mode::Healthy;
        if (m == Mode::StartupFail) {
            current = ChildObs{ChildState::Exited, expectedBuild, 1};
            *out = current;
            return store::Status::ok();
        }
        current = ChildObs{ChildState::Serving, expectedBuild, 0};
        *out = current;
        return store::Status::ok();
    }

    store::Status drainToExit() override {
        ++drainCalls;
        current = ChildObs{ChildState::Exited, current.build, kDrainExit};
        return store::Status::ok();
    }

    store::Status stopToExit() override {
        ++stopCalls;
        current = ChildObs{ChildState::Exited, current.build, 0};
        return store::Status::ok();
    }

    int consumeExit() override {
        const int c = current.exitCode;
        current = ChildObs{};
        return c;
    }

    void triggerWatchEvent() {
        if (current.state != ChildState::Serving) {
            return;
        }
        const std::string b = current.build;
        auto q = crashQuota.find(b);
        if (q != crashQuota.end() && q->second > 0) {
            --q->second;
            current = ChildObs{ChildState::Exited, b, 1};
            return;
        }
        if (modes[b] == Mode::CrashOnWatch) {
            current = ChildObs{ChildState::Exited, b, 139};  // simulated post-start SIGSEGV
        }
    }
};

void testState() {
    // noteHandoverStart / noteIntentionalStop are no-ops when /supervise does not exist.
    store::MemFs fs;
    const std::uint64_t callsBefore = fs.calls();
    CHECK(noteHandoverStart(fs, "/supervise").is_ok());
    CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
    CHECK(fs.calls() == callsBefore);

    // Once /supervise exists, a stop writes the marker and a handover's start clears it.
    CHECK(fs.private_dir("/supervise").is_ok());
    CHECK(!hasStoppedMarker(fs, "/supervise"));
    CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
    CHECK(hasStoppedMarker(fs, "/supervise"));
    CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
    CHECK(hasStoppedMarker(fs, "/supervise"));
    CHECK(noteHandoverStart(fs, "/supervise").is_ok());
    CHECK(!hasStoppedMarker(fs, "/supervise"));
    CHECK(noteHandoverStart(fs, "/supervise").is_ok());

    // A stop holds, except over an unfinished handover.
    CHECK(stopHolds(true, false));
    CHECK(!stopHolds(true, true));
    CHECK(!stopHolds(false, false));
}

void testUnits() {
    const ServiceUnitPaths def = serviceUnitPaths("/home/operator/.nexus/server/", "/home/operator/",
                                                  "/home/operator/.nexus/server");
    CHECK(def.launchdLabel == "com.robotgamedevelopers.nexus-server");
    CHECK(def.launchdPlistPath == "/home/operator/Library/LaunchAgents/com.robotgamedevelopers.nexus-server.plist");
    CHECK(def.systemdUnitName == "nexus-server");
    CHECK(def.systemdUnitPath == "/home/operator/.config/systemd/user/nexus-server.service");
    // The one program in the current build, which the server word puts in server mode (launch_mode.h).
    CHECK(def.launchdProgramPath == "/home/operator/.nexus/server/current/Nexus.app/Contents/MacOS/Nexus");
    CHECK(def.systemdProgramPath == "/home/operator/.nexus/server/current/bin/nexus");
    CHECK(def.logPath == "/home/operator/.nexus/server/server.log");

    const ServiceUnitPaths custom =
        serviceUnitPaths("/srv/nexus-staging", "/home/operator", "/home/operator/.nexus/server");
    CHECK(custom.launchdLabel != def.launchdLabel);
    CHECK(custom.launchdLabel.rfind("com.robotgamedevelopers.nexus-server.", 0) == 0);
    CHECK(custom.systemdUnitName.rfind("nexus-server-", 0) == 0);
    CHECK(custom.launchdProgramPath == "/srv/nexus-staging/current/Nexus.app/Contents/MacOS/Nexus");
    CHECK(custom.systemdProgramPath == "/srv/nexus-staging/current/bin/nexus");

    // XML escaping in launchd plist.
    const std::string plist = launchdPlist("com.robotgamedevelopers.nexus-server",
                                           "/opt/a&b/current/Nexus.app/Contents/MacOS/Nexus", "/opt/a&b",
                                           "/opt/a&b/server.log", "/Users/op<1>", "/usr/local/bin:/usr/bin");
    CHECK(plist.find("<string>/opt/a&amp;b/current/Nexus.app/Contents/MacOS/Nexus</string>\n"
                     "        <string>server</string>\n        <string>supervise</string>\n") != std::string::npos);
    CHECK(plist.find("<key>AssociatedBundleIdentifiers</key>\n    <string>com.robotgamedevelopers.nexus</string>") !=
          std::string::npos);
    CHECK(plist.find("<string>--launchd</string>") != std::string::npos);
    CHECK(plist.find("<string>--dir</string>") != std::string::npos);
    CHECK(plist.find("<key>SuccessfulExit</key>\n        <false/>") != std::string::npos);
    CHECK(plist.find("<string>/Users/op&lt;1&gt;</string>") != std::string::npos);

    // systemd specifier (`%`), spaces in WorkingDirectory, quote (`"`), backslash (`\`), and `KillMode=process`.
    const std::string unit = systemdUnit("/srv/with space/100%/current/bin/nexus", "/srv/with space/100%",
                                         "/home/op\"x\\y", "/usr/local/bin:/usr/bin");
    CHECK(unit.find("WorkingDirectory=/srv/with space/100%%\n") != std::string::npos);
    CHECK(unit.find("ExecStart=\"/srv/with space/100%%/current/bin/nexus\" server supervise --dir "
                    "\"/srv/with space/100%%\"") != std::string::npos);
    CHECK(unit.find("Environment=\"HOME=/home/op\\\"x\\\\y\"") != std::string::npos);
    CHECK(unit.find("KillMode=process\n") != std::string::npos);
    CHECK(unit.find("Restart=on-failure\n") != std::string::npos);
    CHECK(unit.find("RestartPreventExitStatus=3 78\n") != std::string::npos);
    CHECK(unit.find("WantedBy=default.target\n") != std::string::npos);
}

void testLifecycle() {
    store::MemFs fs;
    FakePlacement placement;
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    std::uint64_t clockMs = 1'000;

    // 1. Cold start -> drain (exit 75) to kB2 -> intentional stop (exit 0).
    int watchSeen = 0;
    Options opts;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.hook = [&](const std::string& step) {
        if (step == "watch") {
            ++watchSeen;
            if (watchSeen == 1) {
                CHECK(child.current.build == kB1);
                // Simulate external handover switching builds/active to kB2 and draining kB1.
                builds::Result br;
                CHECK(placement.makeCurrent(kB2, br, false) == builds::kExitOk);
                CHECK(noteHandoverStart(fs, "/supervise").is_ok());
                child.current = ChildObs{ChildState::Exited, kB1, kDrainExit};
            } else if (watchSeen == 2) {
                CHECK(child.current.build == kB2);
                // Simulate `nexus-server stop`.
                CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
                child.current = ChildObs{ChildState::Exited, kB2, 0};
            }
        }
    };

    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result r;
    CHECK(loop.run(r) == kExitOk);
    CHECK(watchSeen == 2);
    CHECK((child.spawned == std::vector<std::string>{kB1, kB2}));
    CHECK(hasStoppedMarker(fs, "/supervise"));

    // 2. Restarting supervisor while `stopped == true` exits 0 immediately without spawning.
    child.spawned.clear();
    Options restartOpts;
    restartOpts.now_ms = [&] { return clockMs; };
    restartOpts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    SupervisorLoop restarted(fs, placement, gate, child, "/supervise", restartOpts);
    CHECK(restarted.run(r) == kExitOk);
    CHECK(child.spawned.empty());

    // 3. `--start` (`clear_stopped_on_start = true`) clears `stopped` and starts kB2.
    bool stopSig = false;
    Options startOpts = restartOpts;
    startOpts.clear_stopped_on_start = true;
    startOpts.stop_requested = [&] { return stopSig; };
    startOpts.hook = [&](const std::string& step) {
        if (step == "watch") {
            CHECK(child.current.build == kB2);
            stopSig = true;  // SIGTERM to supervisor: stops cleanly WITHOUT setting `stopped = true` on disk!
        }
    };
    SupervisorLoop resumed(fs, placement, gate, child, "/supervise", startOpts);
    CHECK(resumed.run(r) == kExitOk);
    CHECK((child.spawned == std::vector<std::string>{kB2}));
    CHECK(!hasStoppedMarker(fs, "/supervise"));

    // 4. Busy lock returns kExitBusy (4).
    std::unique_ptr<store::FileLock> held;
    CHECK(fs.lock("/supervise", store::LockMode::Exclusive, held).is_ok());
    Options busyOpts = restartOpts;
    busyOpts.lock_wait_ms = 50;
    SupervisorLoop contender(fs, placement, gate, child, "/supervise", busyOpts);
    CHECK(contender.run(r) == kExitBusy);
    held.reset();

    // 5. Untested current build refuses with kExitRefused (3).
    placement.tested.erase(kB2);
    SupervisorLoop untested(fs, placement, gate, child, "/supervise", restartOpts);
    CHECK(untested.run(r) == kExitRefused);
}

// The studio, 2026-11-29: `handover --interrupt` stopped the old server with plain `stop`, which wrote
// supervise/stopped, and the supervisor then exited `stopped` with a handover unfinished and nothing serving. A stop
// holds only with no handover unfinished (stopHolds), and a server ended 0 while a handover holds its lock restarts as
// a drained one does. Fault::StopOverHandover puts back the code before 2026-11-29, which fails both.
void testHandoverStop() {
    CHECK(stopHolds(true, false));
    CHECK(!stopHolds(true, true));
    CHECK(!stopHolds(false, false) && !stopHolds(false, true));

    for (const Fault fault : {Fault::None, Fault::StopOverHandover}) {
        const bool fixed = fault == Fault::None;

        // 1. supervise/stopped and an unfinished handover/state: the supervisor clears the marker and starts current.
        {
            store::MemFs fs;
            FakePlacement placement;
            FakeHandoverGate gate(fs);
            FakeChildPort child;
            std::uint64_t clockMs = 1'000;
            CHECK(fs.private_dir("/supervise").is_ok());
            CHECK(fs.private_dir("/handover").is_ok());
            const std::string text = "nexus-handover 1\ntarget " + kB2 + "\nprevious " + kB1 + "\nstage starting\nend\n";
            CHECK(fs.write_new("/handover/state", std::span<const std::uint8_t>(
                                                      reinterpret_cast<const std::uint8_t*>(text.data()), text.size()))
                      .is_ok());
            CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
            placement.cur = kB2;
            placement.prev = kB1;
            bool stopSig = false;
            Options opts;
            opts.fault = fault;
            opts.now_ms = [&] { return clockMs; };
            opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
            opts.stop_requested = [&] { return stopSig; };
            opts.hook = [&](const std::string& step) {
                if (step == "watch") {
                    stopSig = true;
                }
            };
            SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
            Result r;
            CHECK(loop.run(r) == kExitOk);
            if (fixed) {
                CHECK(gate.resumeCalls >= 1);
                CHECK((child.spawned == std::vector<std::string>{kB2}));
                CHECK(!hasStoppedMarker(fs, "/supervise"));
            } else {
                CHECK(child.spawned.empty() && gate.resumeCalls == 0);
                CHECK(hasStoppedMarker(fs, "/supervise"));
            }
        }

        // 2. The server ends 0 while a handover holds the handover lock (an older server's `stop`): not an intentional
        //    stop; the supervisor waits for the lock and starts current again, and supervise/stopped stays clear.
        {
            store::MemFs fs;
            FakePlacement placement;
            FakeHandoverGate gate(fs);
            FakeChildPort child;
            std::uint64_t clockMs = 1'000;
            int watches = 0;
            int checksLocked = 0;
            bool stopSig = false;
            Options opts;
            opts.fault = fault;
            opts.now_ms = [&] { return clockMs; };
            opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
            opts.stop_requested = [&] { return stopSig; };
            opts.hook = [&](const std::string& step) {
                if (step == "watch" && ++watches == 1) {
                    gate.externalLocked = true;
                    child.current = ChildObs{ChildState::Exited, kB1, 0};
                } else if (step == "watch") {
                    stopSig = true;
                } else if (step == "check" && gate.externalLocked && ++checksLocked == 3) {
                    gate.externalLocked = false;
                }
            };
            SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
            Result r;
            CHECK(loop.run(r) == kExitOk);
            if (fixed) {
                CHECK((child.spawned == std::vector<std::string>{kB1, kB1}));
                CHECK(!hasStoppedMarker(fs, "/supervise"));
            } else {
                CHECK((child.spawned == std::vector<std::string>{kB1}));
                CHECK(hasStoppedMarker(fs, "/supervise"));
            }
        }
    }
}

// A `current` that keeps exiting is started again after each exit, after the backoff, and never anything else: nothing
// puts another build back by itself (Glenn, 2026-12-01: "i never asked for rollback"). It is said once. The records
// older builds kept (supervise/state, supervise/picked) are removed under the lock.
void testRestart() {
    store::MemFs fs;
    CHECK(fs.private_dir("/supervise").is_ok());
    const std::string old =
        "nexus-supervise 1\nbuild " + kB2 + "\ncrashes 3\nhalted 1\nstopped 0\nshun " + kB1 + "\nend\n";
    for (const char* name : {"/supervise/state", "/supervise/picked", "/supervise/.state-1-1"}) {
        CHECK(fs.write_new(name, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(old.data()),
                                                                old.size()))
                  .is_ok());
    }
    FakePlacement placement;
    placement.cur = kB2;
    placement.prev = kB1;
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    child.modes[kB2] = FakeChildPort::Mode::CrashOnWatch;

    std::uint64_t clockMs = 1'000;
    int backoffs = 0;
    bool stopSig = false;
    Options opts;
    opts.backoff_ms = 500;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.stop_requested = [&] { return stopSig; };
    opts.hook = [&](const std::string& step) {
        if (step == "watch") {
            if (backoffs < 6) {
                child.triggerWatchEvent();
            } else {
                stopSig = true;
            }
        } else if (step == "backoff") {
            ++backoffs;
        }
    };
    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result r;
    CHECK(loop.run(r) == kExitOk);
    CHECK(backoffs == 6);
    CHECK(child.spawned.size() == 7);
    for (const std::string& b : child.spawned) {
        CHECK(b == kB2);
    }
    CHECK(placement.switchCount == 0 && placement.cur == kB2 && placement.prev == kB1);
    CHECK(clockMs >= 1'000 + 6 * 500);
    int said = 0;
    for (const std::string& e : r.err) {
        said += e.find("build " + kB2 + " exited 139; starting it again") == 0 ? 1 : 0;
    }
    CHECK(said == 1);
    std::vector<std::string> left;
    CHECK(fs.list("/supervise", left).is_ok());
    CHECK(left.empty());
}

// A `current` it cannot start is refused: exit 3, or 0 under launchd (`KeepAlive.SuccessfulExit=false` would start it
// again every 10 s); nothing is spawned, and a handover's start lets the next supervisor run.
void testRefuse() {
    store::MemFs fs;
    FakePlacement placement;
    placement.cur = kB2;
    placement.tested.erase(kB2);
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    std::uint64_t clockMs = 1'000;
    bool refused = false;
    Options opts;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.service_refused = &refused;
    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result r;
    CHECK(loop.run(r) == kExitRefused);
    CHECK(refused && child.spawned.empty());
    CHECK(!r.err.empty() && r.err.front().find("has no test evidence") != std::string::npos);

    Options launchdOpts = opts;
    launchdOpts.launchd_mode = true;
    SupervisorLoop underLaunchd(fs, placement, gate, child, "/supervise", launchdOpts);
    CHECK(underLaunchd.run(r) == kExitOk);
    CHECK(child.spawned.empty());

    // The same supervisor, once `current` is a build it can start, starts it: no refusal is remembered.
    placement.tested.insert(kB2);
    bool stopSig = false;
    Options startOpts = opts;
    startOpts.stop_requested = [&] { return stopSig; };
    startOpts.hook = [&](const std::string& step) { stopSig = stopSig || step == "watch"; };
    SupervisorLoop started(fs, placement, gate, child, "/supervise", startOpts);
    CHECK(started.run(r) == kExitOk);
    CHECK((child.spawned == std::vector<std::string>{kB2}));
}

void testCrashSweep() {
    // Measure total MemFs mutating calls during a run where current exits once, is started again, and is then stopped
    // by a person (supervise/stopped written), then inject fail_at(k) + crash() at every k: a fresh supervisor on the
    // crashed filesystem stays stopped when the marker survived, and otherwise starts current, and it serves.
    auto runOnce = [](store::MemFs& fs, bool inject, std::uint64_t failAt) {
        FakePlacement placement;
        FakeHandoverGate gate(fs);
        FakeChildPort child;
        child.crashQuota[kB1] = 1;
        std::uint64_t clockMs = 5'000;
        if (inject) {
            fs.fail_at(failAt);
        }
        Options opts;
        opts.now_ms = [&] { return clockMs; };
        opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
        opts.hook = [&](const std::string& step) {
            if (step == "watch") {
                if (child.crashQuota[kB1] > 0) {
                    child.triggerWatchEvent();
                } else if (child.current.state == ChildState::Serving) {
                    CHECK(noteIntentionalStop(fs, "/supervise").is_ok() || inject);
                    child.current = ChildObs{ChildState::Exited, kB1, 0};
                }
            }
        };
        SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
        Result r;
        return loop.run(r) == kExitOk && child.spawned.size() == 2;
    };

    store::MemFs baseline;
    CHECK(runOnce(baseline, false, 0));
    CHECK(hasStoppedMarker(baseline, "/supervise"));
    const std::uint64_t totalCalls = baseline.calls();
    CHECK(totalCalls >= 4);

    int stayedStopped = 0;
    int started = 0;
    for (bool keepVolatile : {false, true}) {
        for (std::uint64_t k = 1; k <= totalCalls; ++k) {
            store::MemFs fs;
            (void)runOnce(fs, true, k);
            fs.crash(fs.plan_all(keepVolatile));

            const bool marked = hasStoppedMarker(fs, "/supervise");
            FakePlacement placement;
            FakeHandoverGate gate(fs);
            FakeChildPort child;
            std::uint64_t clockMs = 20'000;
            bool stopSig = false;
            Options opts;
            opts.now_ms = [&] { return clockMs; };
            opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
            opts.stop_requested = [&] { return stopSig; };
            opts.hook = [&](const std::string& step) {
                if (step == "watch") {
                    CHECK(child.current.build == kB1);
                    stopSig = true;
                }
            };
            SupervisorLoop recover(fs, placement, gate, child, "/supervise", opts);
            Result r;
            CHECK(recover.run(r) == kExitOk);
            if (marked) {
                CHECK(child.spawned.empty());
                ++stayedStopped;
            } else {
                CHECK((child.spawned == std::vector<std::string>{kB1}));
                ++started;
            }
        }
    }
    CHECK(stayedStopped > 0 && started > 0);
}

} // namespace

// A swap to a build this supervisor cannot read: its look during the exec answers as no server, it goes back to Check,
// and `current` (the build swapped to) fails its check. The child serves on and is kept; a stop is still answered
// (Supervision.tla SupCheck, witness SRefuseStopsServing).
void testUnreadable() {
    store::MemFs fs;
    FakePlacement placement;
    placement.unreadable = {kB2};
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    std::uint64_t clockMs = 1'000;
    int watches = 0;
    int checksServing = 0;
    bool stopSig = false;
    Options opts;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.stop_requested = [&] { return stopSig; };
    opts.hook = [&](const std::string& step) {
        if (step == "watch" && ++watches == 1) {
            CHECK(child.current.build == kB1);
            // The handover swaps the child in place to kB2 and makes kB2 current; the look meanwhile misses it.
            child.current = ChildObs{ChildState::Serving, kB2, 0};
            child.downLooks = 1;
            placement.prev = kB1;
            placement.cur = kB2;
        } else if (step == "check" && watches == 1 && child.current.state == ChildState::Serving &&
                   ++checksServing == 3) {
            stopSig = true;
        }
    };
    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result r;
    CHECK(loop.run(r) == kExitOk);
    CHECK(checksServing == 3);
    CHECK(child.stopCalls == 1 && child.drainCalls == 0);
    CHECK((child.spawned == std::vector<std::string>{kB1}));
    int kept = 0;
    for (const std::string& e : r.err) {
        kept += e.find("the server serving " + kB2 + " is kept running: build " + kB2 + " is damaged") == 0 ? 1 : 0;
    }
    CHECK(kept == 1);
}

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "all";
    if (group == "all" || group == "state") {
        testState();
    }
    if (group == "all" || group == "units") {
        testUnits();
    }
    if (group == "all" || group == "lifecycle") {
        testLifecycle();
    }
    if (group == "all" || group == "handover_stop") {
        testHandoverStop();
    }
    if (group == "all" || group == "restart") {
        testRestart();
    }
    if (group == "all" || group == "refuse") {
        testRefuse();
    }
    if (group == "all" || group == "crash") {
        testCrashSweep();
    }
    if (group == "all" || group == "unreadable") {
        testUnreadable();
    }
    std::printf("supervision_test (%s): %d checks passed\n", group.c_str(), gChecks);
    return 0;
}
