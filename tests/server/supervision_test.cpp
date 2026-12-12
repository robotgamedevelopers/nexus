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
    explicit FakeHandoverGate(store::Fs& fs, std::string dir = "/handover") : fs_(fs), dir_(std::move(dir)) {}

    bool externalLocked = false;
    int resumeCalls = 0;
    bool lastResumeLockHeld = false;
    std::set<std::string> picks;

    bool isLockedByOther() override { return externalLocked; }

    store::Status tryLock(std::unique_ptr<store::FileLock>& out) override {
        if (externalLocked) {
            return store::Status::busy("external handover holds lock");
        }
        const store::Status s = fs_.private_dir(dir_);
        if (!s.is_ok()) {
            return s;
        }
        return fs_.lock(dir_, store::LockMode::Exclusive, out);
    }

    store::Status resumeIfNeeded(bool lockAlreadyHeld = false) override {
        ++resumeCalls;
        lastResumeLockHeld = lockAlreadyHeld;
        return store::Status::ok();
    }

    bool hasExplicitPick(const std::string& build) override { return picks.count(build) > 0; }
    void clearExplicitPick(const std::string& build) override { picks.erase(build); }

private:
    store::Fs& fs_;
    std::string dir_;
};

class FakeChildPort final : public ChildPort {
public:
    enum class Mode { Healthy, StartupFail, CrashOnWatch };

    std::map<std::string, Mode> modes{{kB1, Mode::Healthy}, {kB2, Mode::Healthy}, {kB3, Mode::Healthy}};
    std::map<std::string, int> crashQuota;  // optional transient crash count before becoming healthy
    ChildObs current;
    std::vector<std::string> spawned;
    int storeFailuresAtStart = 0;
    bool failSpawn = false;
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
        if (storeFailuresAtStart > 0) {
            --storeFailuresAtStart;
            current = ChildObs{ChildState::Exited, expectedBuild, kStoreExit};
            *out = current;
            return store::Status::ok();
        }
        if (failSpawn) return store::Status::failed("could not spawn the previous build");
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

SuperviseState loadStateFromMem(store::Fs& fs, const std::string& dir = "/supervise") {
    SuperviseState st;
    CHECK(loadEffectiveState(fs, dir, &st).is_ok());
    return st;
}

void testState() {
    SuperviseState st;
    st.build = kB2;
    st.crashes = 2;
    st.halted = false;
    st.stopped = true;
    st.picked = kB2;
    st.shunned = {kB1, kB3};

    const std::string encoded = formatState(st);
    SuperviseState parsed;
    std::string why;
    CHECK(readState(encoded, &parsed, &why));
    CHECK(parsed == st);

    // Empty build ("none") and no shunned/picked entries.
    SuperviseState empty;
    CHECK(readState(formatState(empty), &parsed, &why));
    CHECK(parsed == empty);

    // Reject damaged / malformed inputs.
    CHECK(!readState("", &parsed, &why));
    CHECK(!readState("nexus-supervise 99\nbuild none\ncrashes 0\nhalted 0\nstopped 0\nend\n", &parsed, &why));
    CHECK(!readState("nexus-supervise 1\nbuild none\ncrashes 0\nhalted 0\nstopped 0\n", &parsed, &why));  // no `end`
    CHECK(!readState("nexus-supervise 1\nbuild not-a-hash\ncrashes 0\nhalted 0\nstopped 0\nend\n", &parsed, &why));
    CHECK(!readState("nexus-supervise 1\nbuild none\ncrashes -1\nhalted 0\nstopped 0\nend\n", &parsed, &why));
    CHECK(!readState("nexus-supervise 1\nbuild none\ncrashes 0\nhalted 2\nstopped 0\nend\n", &parsed, &why));
    CHECK(!readState("nexus-supervise 1\nbuild none\ncrashes 0\nhalted 0\nstopped 0\nshun bad\nend\n", &parsed, &why));
    CHECK(!readState(encoded + "extra\n", &parsed, &why));

    // noteHandoverBegin / noteHandoverTarget / noteIntentionalStop are no-ops when /supervise does not exist.
    store::MemFs fs;
    const std::uint64_t callsBefore = fs.calls();
    CHECK(noteHandoverBegin(fs, "/supervise").is_ok());
    CHECK(noteHandoverTarget(fs, "/supervise", kB2).is_ok());
    CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
    CHECK(fs.calls() == callsBefore);

    // Once /supervise exists, updates persist atomically and unshun explicitly chosen target.
    CHECK(fs.private_dir("/supervise").is_ok());
    SuperviseState initial;
    initial.build = kB1;
    initial.crashes = 3;
    initial.halted = true;
    initial.shunned = {kB2, kB3};
    CHECK(writeStateFile(fs, "/supervise", initial).is_ok());

    CHECK(noteHandoverBegin(fs, "/supervise").is_ok());
    SuperviseState afterBegin = loadStateFromMem(fs);
    CHECK(!afterBegin.halted);
    CHECK(!afterBegin.stopped);
    CHECK(afterBegin.shunned.count(kB2) == 1);

    CHECK(noteHandoverTarget(fs, "/supervise", kB2).is_ok());
    SuperviseState afterTarget = loadStateFromMem(fs);
    CHECK(afterTarget.build == kB2);
    CHECK(afterTarget.picked == kB2);
    CHECK(afterTarget.crashes == 0);
    CHECK(afterTarget.shunned.count(kB2) == 0);
    CHECK(afterTarget.shunned.count(kB3) == 1);

    CHECK(noteIntentionalStop(fs, "/supervise").is_ok());
    CHECK(hasStoppedMarker(fs, "/supervise"));
    CHECK(hasPickedBuild(fs, "/supervise", kB2));
    CHECK(loadStateFromMem(fs).stopped);

    // Concurrent background `supervise/state` write (`stopped = false`, `picked = ""`) must not clobber the atomic
    // `supervise/stopped` or `supervise/picked` markers.
    SuperviseState bgWrite;
    bgWrite.build = kB1;
    bgWrite.crashes = 0;
    bgWrite.shunned = {kB2, kB3};
    CHECK(writeStateFile(fs, "/supervise", bgWrite).is_ok());
    const SuperviseState merged = loadStateFromMem(fs);
    CHECK(merged.stopped);
    CHECK(merged.picked == kB2);

    // A damaged state file is refused by every update and left as it is, never replaced by a default that would drop
    // the builds it shuns (audit SWAP-22).
    const std::string damaged = "nexus-supervise 1\nbuild none\ncrashes 0\nhalted 0\nstopped 0\nshun bad\nend\n";
    CHECK(fs.remove(std::string("/supervise/") + kStateFile).is_ok());
    CHECK(fs.write_new(std::string("/supervise/") + kStateFile,
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(damaged.data()), damaged.size())).is_ok());
    CHECK(!noteHandoverBegin(fs, "/supervise").is_ok());
    CHECK(!noteHandoverTarget(fs, "/supervise", kB3).is_ok());
    CHECK(!noteHandoverStart(fs, "/supervise").is_ok());
    CHECK(!noteExplicitStart(fs, "/supervise").is_ok());
    store::Bytes left;
    CHECK(fs.read_all(std::string("/supervise/") + kStateFile, left).is_ok());
    CHECK(std::string(left.begin(), left.end()) == damaged);
    SuperviseState refused;
    CHECK(!loadEffectiveState(fs, "/supervise", &refused).is_ok());

    // `supervise --start` handed to the launch agent (noteExplicitStart): `nexus-server stop` wrote the marker and
    // `stopped 1` in the state, and a halt `halted 1` with its crashes. The agent's supervisor runs without --start and
    // reads the state, so both are cleared there, not only the marker, or it prints "stopped" and starts nothing.
    store::MemFs sfs;
    CHECK(noteExplicitStart(sfs, "/supervise").is_ok());   // no /supervise: nothing to clear
    CHECK(sfs.private_dir("/supervise").is_ok());
    SuperviseState stoppedHalted;
    stoppedHalted.build = kB1;
    stoppedHalted.crashes = 4;
    stoppedHalted.halted = true;
    stoppedHalted.stopped = true;
    stoppedHalted.shunned = {kB3};
    CHECK(writeStateFile(sfs, "/supervise", stoppedHalted).is_ok());
    CHECK(writeStoppedMarker(sfs, "/supervise").is_ok());
    CHECK(noteExplicitStart(sfs, "/supervise").is_ok());
    CHECK(!hasStoppedMarker(sfs, "/supervise"));
    SuperviseState started;
    CHECK(loadEffectiveState(sfs, "/supervise", &started).is_ok());
    CHECK(!started.stopped);
    CHECK(!started.halted);
    CHECK(started.crashes == 0);
    CHECK(started.build == kB1);
    CHECK(started.shunned == std::set<std::string>{kB3});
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
                CHECK(noteHandoverTarget(fs, "/supervise", kB2).is_ok());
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
    CHECK(loadStateFromMem(fs).stopped);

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
    CHECK(!loadStateFromMem(fs).stopped);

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
                CHECK(!loadStateFromMem(fs).stopped);
            } else {
                CHECK((child.spawned == std::vector<std::string>{kB1}));
                CHECK(loadStateFromMem(fs).stopped);
            }
        }
    }
}

// A disk failure on open or after serving cannot spend or erase the build's crash budget.
void testStoreFailure() {
    store::MemFs fs;
    FakePlacement placement;
    placement.cur = kB2;
    placement.prev = kB1;
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    child.storeFailuresAtStart = 2;
    std::uint64_t clock = 0;
    int watches = 0;
    int retries = 0;
    bool stop = false;
    Options opts;
    opts.max_crashes_before_rollback = 2;
    opts.max_restarts = 3;
    opts.now_ms = [&] { return clock; };
    opts.sleep_ms = [&](std::uint64_t ms) { clock += ms; };
    opts.stop_requested = [&] { return stop; };
    opts.hook = [&](const std::string& step) {
        if (step == "backoff") {
            ++retries;
            const auto state = loadStateFromMem(fs);
            CHECK(state.crashes == (watches == 0 ? 0u : 1u));
            CHECK(!state.stopped && !state.halted && state.shunned.empty());
        }
        if (step == "watch") {
            CHECK(child.current.build == kB2);
            if (++watches == 1) {
                child.current = ChildObs{ChildState::Exited, kB2, 1};  // one real crash
            } else if (watches <= 2) {
                child.current = ChildObs{ChildState::Exited, kB2, kStoreExit};
            } else {
                stop = true;
            }
        }
    };
    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result result;
    CHECK(loop.run(result) == kExitOk);
    CHECK(retries == 4 && clock == 8 * opts.backoff_ms);
    CHECK(placement.switchCount == 0 && child.spawned.size() == 5);
}

// A repeated 74 may also be a broken build reporting an I/O error. There is
// one attempt on a compatible previous build and no switch back on failure.
void testStoreLimit() {
    enum class Outcome { Recovered, NoPrevious, Refused, PreviousFailed, PreviousCrashed, SpawnFailed };
    for (const auto outcome : {Outcome::Recovered, Outcome::NoPrevious, Outcome::Refused,
                               Outcome::PreviousFailed, Outcome::PreviousCrashed, Outcome::SpawnFailed}) {
        store::MemFs fs;
        FakePlacement placement;
        placement.cur = kB2;
        if (outcome != Outcome::NoPrevious) placement.prev = kB1;
        if (outcome == Outcome::Refused) placement.tested.erase(kB1);
        FakeHandoverGate gate(fs);
        FakeChildPort child;
        child.storeFailuresAtStart = outcome == Outcome::PreviousFailed ? 5 : 4;
        child.failSpawn = outcome == Outcome::SpawnFailed;
        if (outcome == Outcome::PreviousCrashed) child.modes[kB1] = FakeChildPort::Mode::StartupFail;
        std::vector<std::uint64_t> delays;
        std::vector<std::string> lines;
        bool stop = false;
        Options opts;
        opts.now_ms = [] { return 0; };
        opts.sleep_ms = [&](std::uint64_t ms) { delays.push_back(ms); };
        opts.stop_requested = [&] { return stop; };
        opts.log_retry = [&](const std::string& line) { lines.push_back(line); };
        opts.hook = [&](const std::string& step) {
            CHECK(child.spawned.size() <= 5);
            if (step == "watch") {
                CHECK(outcome == Outcome::Recovered && child.current.build == kB1);
                stop = true;
            }
        };
        SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
        Result result;
        const bool recovered = outcome == Outcome::Recovered;
        CHECK(loop.run(result) == (recovered ? kExitOk : kExitHalted));
        CHECK((delays == std::vector<std::uint64_t>{500, 1000, 2000}));
        const bool switched = outcome != Outcome::NoPrevious && outcome != Outcome::Refused;
        CHECK(placement.switchCount == (switched ? 1 : 0));
        CHECK(lines.size() == (switched ? 4u : 3u));
        for (std::size_t i = 0; i < delays.size(); ++i) {
            CHECK(lines[i].find("74") != std::string::npos);
            CHECK(lines[i].find(std::to_string(delays[i]) + " ms") != std::string::npos);
        }
        const auto state = loadStateFromMem(fs);
        CHECK(state.halted == !recovered && state.crashes == 0 && state.shunned.empty());
        CHECK(recovered || (!result.err.empty() && result.err.front().find("store recovery failed") != std::string::npos));
    }
}

// Fail actual metadata writes after the first exit 74. The already-synced state
// is sufficient to retry the same build, never to start a different one.
class FullDisk final : public store::MemFs {
public:
    bool full = false;
    bool reasonsOnly = false;
    int refused = 0;
    store::Status write_new(const std::string& path, std::span<const std::uint8_t> bytes) override {
        if (full && (!reasonsOnly || path.find("/.reason-") != std::string::npos)) {
            ++refused;
            return store::Status::io_error("disk full");
        }
        return MemFs::write_new(path, bytes);
    }
};

void testStoreFullDisk() {
    enum class Case { Retry, SwitchWriteFails, HaltWriteFails, ReasonWriteFails, SavedReason };
    for (Case scenario : {Case::Retry, Case::SwitchWriteFails, Case::HaltWriteFails,
                          Case::ReasonWriteFails, Case::SavedReason}) {
        FullDisk fs;
        FakePlacement placement;
        placement.cur = kB2;
        placement.prev = kB1;
        FakeHandoverGate gate(fs);
        FakeChildPort child;
        child.storeFailuresAtStart = scenario == Case::Retry ? 1 : 5;
        int retries = 0;
        bool stop = false;
        Options opts;
        opts.now_ms = [] { return 0; };
        opts.sleep_ms = [](std::uint64_t) {};
        opts.stop_requested = [&] { return stop; };
        opts.hook = [&](const std::string& step) {
            CHECK(child.spawned.size() <= 5);
            if (step == "backoff") {
                ++retries;
                if (scenario == Case::Retry || scenario == Case::SwitchWriteFails) fs.full = true;
            }
            if (step == "reap" && child.current.build == kB1) {
                fs.full = scenario != Case::SavedReason;
                fs.reasonsOnly = scenario == Case::ReasonWriteFails;
            }
            if (step == "watch") stop = true;
        };
        const std::string dir = "/a server/supervise";
        SupervisorLoop loop(fs, placement, gate, child, dir, opts);
        Result r;
        const int code = loop.run(r);
        if (scenario == Case::Retry) {
            CHECK(code == kExitOk && retries == 1 && fs.refused == 0);
            CHECK(child.spawned.size() == 2 && placement.switchCount == 0);
            continue;
        }
        CHECK(code == kExitHalted && retries == 3 && placement.switchCount == 1);
        CHECK(child.spawned.size() == (scenario == Case::SwitchWriteFails ? 4u : 5u));
        CHECK((fs.refused > 0) == (scenario != Case::SavedReason));
        CHECK(!r.err.empty());
        const auto reason = r.err.front();
        CHECK(reason.find(kB1) != std::string::npos && reason.find(kB2) != std::string::npos);
        CHECK(reason.find("nexus-server supervise --start --dir '/a server'") != std::string::npos);
        CHECK(reason.find("nexus-server handover " + kB2 + " --dir '/a server'") != std::string::npos);
        fs.full = false;
        fs.crash(fs.plan_all(false));
        SupervisorLoop restarted(fs, placement, gate, child, dir, opts);
        Result status;
        CHECK(restarted.status(status) == kExitOk);
        CHECK((status.out.back() == reason) == (scenario == Case::SavedReason));
        const auto saved = loadStateFromMem(fs, dir);
        CHECK(saved.halted == (scenario == Case::SavedReason || scenario == Case::ReasonWriteFails));
        if (scenario == Case::SavedReason) {
            CHECK(noteExplicitStart(fs, dir).is_ok());
            CHECK(restarted.status(status) == kExitOk && status.out.back() != reason);
            CHECK(writeStateFile(fs, dir, saved).is_ok());
            CHECK(restarted.status(status) == kExitOk && status.out.back() != reason);
        }
    }
}

void testRollback() {
    store::MemFs fs;
    FakePlacement placement;
    placement.cur = kB2;
    placement.prev = kB1;
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    // kB2 starts SERVING cleanly, then crashes on watch (post-start failure!).
    child.modes[kB2] = FakeChildPort::Mode::CrashOnWatch;
    child.modes[kB1] = FakeChildPort::Mode::Healthy;
    // Also give kB1 one transient crash so we verify stability window resets `crashes` without clearing `shunned`!
    child.crashQuota[kB1] = 1;

    std::uint64_t clockMs = 10'000;
    bool sawHandoverLockOnRollback = false;
    bool sawResumeWithHeldLock = false;
    bool stopSig = false;
    int b1HealthyWatches = 0;

    SupervisorLoop* loopPtr = nullptr;
    Options opts;
    opts.max_crashes_before_rollback = 2;
    opts.max_restarts = 5;
    opts.stable_ms = 60'000;
    opts.backoff_ms = 500;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.stop_requested = [&] { return stopSig; };
    opts.hook = [&](const std::string& step) {
        if (step == "rollback") {
            sawHandoverLockOnRollback = loopPtr->holdsHandoverLock();
        }
        if (step == "rb_unlock") {
            sawResumeWithHeldLock = gate.lastResumeLockHeld;
        }
        if (step == "watch") {
            if (child.current.build == kB2 || child.crashQuota[kB1] > 0) {
                child.triggerWatchEvent();
            } else if (child.current.build == kB1) {
                ++b1HealthyWatches;
                if (b1HealthyWatches == 1) {
                    // Advance past stability window; next watch iteration persists `crashes = 0`.
                    clockMs += 60'000;
                } else if (b1HealthyWatches == 3) {
                    const SuperviseState st = loadStateFromMem(fs);
                    CHECK(st.build == kB1);
                    CHECK(st.crashes == 0);
                    CHECK(st.shunned.count(kB2) == 1);
                    stopSig = true;
                }
            }
        }
    };

    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    loopPtr = &loop;
    Result r;
    CHECK(loop.run(r) == kExitOk);
    CHECK(sawHandoverLockOnRollback);
    CHECK(sawResumeWithHeldLock);
    CHECK(placement.cur == kB1);
    CHECK(placement.prev == kB2);
    // kB2 spawned twice (post-start crash x2 -> rollback), kB1 spawned twice (1 transient crash -> stable!).
    CHECK((child.spawned == std::vector<std::string>{kB2, kB2, kB1, kB1}));
}

void testDualFail() {
    store::MemFs fs;
    FakePlacement placement;
    placement.cur = kB2;
    placement.prev = kB1;
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    // BOTH kB2 and kB1 crash after reaching SERVING!
    child.modes[kB2] = FakeChildPort::Mode::CrashOnWatch;
    child.modes[kB1] = FakeChildPort::Mode::CrashOnWatch;

    std::uint64_t clockMs = 1'000;
    Options opts;
    opts.max_crashes_before_rollback = 2;
    opts.max_restarts = 3;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.hook = [&](const std::string& step) {
        if (step == "watch") {
            child.triggerWatchEvent();
        }
    };

    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result r;
    CHECK(loop.run(r) == kExitHalted);
    // Rolled back once from kB2 -> kB1; NEVER ping-ponged back to shunned kB2!
    CHECK(placement.switchCount == 1);
    CHECK(placement.cur == kB1);
    CHECK(placement.prev == kB2);
    CHECK((child.spawned == std::vector<std::string>{kB2, kB2, kB1, kB1, kB1}));

    const SuperviseState haltedSt = loadStateFromMem(fs);
    CHECK(haltedSt.halted);
    CHECK(haltedSt.crashes == 3);
    CHECK(haltedSt.shunned == std::set<std::string>{kB2});

    // A restarted supervisor sees `halted == true` on disk and exits kExitHalted (78) without spawning anything!
    child.spawned.clear();
    SupervisorLoop second(fs, placement, gate, child, "/supervise", opts);
    CHECK(second.run(r) == kExitHalted);
    CHECK(child.spawned.empty());

    // Under launchd (`launchd_mode = true`), a permanently halted supervisor still records the halt message and keeps
    // `halted == true` on disk, while exiting 0 so `KeepAlive.SuccessfulExit=false` stops respawning it every 10s.
    Options launchdOpts = opts;
    launchdOpts.launchd_mode = true;
    SupervisorLoop third(fs, placement, gate, child, "/supervise", launchdOpts);
    CHECK(third.run(r) == kExitOk);
    CHECK(child.spawned.empty());
    CHECK(loadStateFromMem(fs).halted);
}

void testCrashSweep() {
    // Measure total MemFs steps during a post-start rollback run, then inject fail_at(k) + crash() at every k.
    auto runOnce = [](store::MemFs& fs, bool inject, std::uint64_t failAt, bool* completedOk) {
        FakePlacement placement;
        placement.cur = kB2;
        placement.prev = kB1;
        FakeHandoverGate gate(fs);
        FakeChildPort child;
        child.modes[kB2] = FakeChildPort::Mode::CrashOnWatch;
        child.modes[kB1] = FakeChildPort::Mode::Healthy;
        std::uint64_t clockMs = 5'000;
        bool stopSig = false;

        if (inject) {
            fs.fail_at(failAt);
        }
        Options opts;
        opts.max_crashes_before_rollback = 2;
        opts.max_restarts = 4;
        opts.now_ms = [&] { return clockMs; };
        opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
        opts.stop_requested = [&] { return stopSig; };
        opts.hook = [&](const std::string& step) {
            if (step == "watch") {
                if (child.current.build == kB2) {
                    child.triggerWatchEvent();
                } else {
                    stopSig = true;
                }
            }
        };
        SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
        Result r;
        const int rc = loop.run(r);
        *completedOk = (rc == kExitOk && placement.cur == kB1);
        return placement.cur;
    };

    store::MemFs baseline;
    bool ok = false;
    (void)runOnce(baseline, false, 0, &ok);
    CHECK(ok);
    const std::uint64_t totalCalls = baseline.calls();
    CHECK(totalCalls >= 8);

    for (bool keepVolatile : {false, true}) {
        for (std::uint64_t k = 1; k <= totalCalls; ++k) {
            store::MemFs fs;
            bool firstOk = false;
            const std::string curAfterCrash = runOnce(fs, true, k, &firstOk);
            fs.crash(fs.plan_all(keepVolatile));

            // Now recover on the crashed filesystem: regardless of where power was lost, a fresh supervisor recovers to
            // SERVING kB1!
            FakePlacement recoveryPlacement;
            recoveryPlacement.cur = curAfterCrash;
            recoveryPlacement.prev = (curAfterCrash == kB2) ? kB1 : kB2;
            FakeHandoverGate gate(fs);
            FakeChildPort child;
            child.modes[kB2] = FakeChildPort::Mode::CrashOnWatch;
            child.modes[kB1] = FakeChildPort::Mode::Healthy;
            std::uint64_t clockMs = 20'000;
            bool stopSig = false;
            Options opts;
            opts.max_crashes_before_rollback = 2;
            opts.max_restarts = 4;
            opts.now_ms = [&] { return clockMs; };
            opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
            opts.stop_requested = [&] { return stopSig; };
            opts.hook = [&](const std::string& step) {
                if (step == "watch") {
                    if (child.current.build == kB2) {
                        child.triggerWatchEvent();
                    } else {
                        CHECK(child.current.build == kB1);
                        stopSig = true;
                    }
                }
            };
            SupervisorLoop recover(fs, recoveryPlacement, gate, child, "/supervise", opts);
            Result r;
            CHECK(recover.run(r) == kExitOk);
            CHECK(recoveryPlacement.cur == kB1);
        }
    }
}

} // namespace

// A swap to a build this supervisor cannot read: its look during the exec answers as no server, it goes back to Check,
// and `current` (the build swapped to) fails its check. The child serves on and is kept; a stop is still answered
// (Supervision.tla SupCheck, witness SHaltStopsServing).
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
    CHECK(!loadStateFromMem(fs).halted);
    int kept = 0;
    for (const std::string& e : r.err) {
        kept += e.find("the server serving " + kB2 + " is kept running: build " + kB2 + " is damaged") == 0 ? 1 : 0;
    }
    CHECK(kept == 1);
}

// A child swapped in place to `current` (a build this supervisor did not start) is taken as the build it watches: its
// crash is counted against it, not against the build it was spawned as, which Check would then forgive because
// `current` moved (Supervision.tla SwapAdopted, witness SSwapNotAdopted).
void testSwapAdopted() {
    store::MemFs fs;
    FakePlacement placement;
    FakeHandoverGate gate(fs);
    FakeChildPort child;
    std::uint64_t clockMs = 1'000;
    int watches = 0;
    int backoffs = 0;
    bool stopSig = false;
    Options opts;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.stop_requested = [&] { return stopSig; };
    opts.hook = [&](const std::string& step) {
        if (step == "watch") {
            ++watches;
            if (watches == 1) {
                CHECK(child.current.build == kB1);
                // The handover swaps the child in place to kB2, makes kB2 current and picks it, and lets the lock go.
                child.current = ChildObs{ChildState::Serving, kB2, 0};
                placement.prev = kB1;
                placement.cur = kB2;
                gate.picks.insert(kB2);
            } else if (watches == 3) {
                // Then kB2 crashes, serving.
                child.current = ChildObs{ChildState::Exited, kB2, 139};
            }
        } else if (step == "backoff" && ++backoffs == 1) {
            const SuperviseState st = loadStateFromMem(fs);
            CHECK(st.build == kB2);
            CHECK(st.crashes == 1);
            stopSig = true;
        }
    };
    SupervisorLoop loop(fs, placement, gate, child, "/supervise", opts);
    Result r;
    CHECK(loop.run(r) == kExitOk);
    CHECK(backoffs == 1);
    CHECK((child.spawned == std::vector<std::string>{kB1}));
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
    if (group == "all" || group == "rollback") {
        testStoreFailure();
        testStoreLimit();
        testStoreFullDisk();
        testRollback();
    }
    if (group == "all" || group == "dual_fail") {
        testDualFail();
    }
    if (group == "all" || group == "crash") {
        testCrashSweep();
    }
    if (group == "all" || group == "unreadable") {
        testUnreadable();
    }
    if (group == "all" || group == "swap_adopted") {
        testSwapAdopted();
    }
    std::printf("supervision_test (%s): %d checks passed\n", group.c_str(), gChecks);
    return 0;
}
