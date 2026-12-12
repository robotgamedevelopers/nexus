// Unit tests for src/server/supervision.{h,cpp} and src/server/supervise_state.{h,cpp} (label `unit`: no real files,
// sockets, processes, or sleeps).

#include "server/supervision.h"
#include "store/fs.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fstream>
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
    pid_t pid = 0;
    pid_t watchedPid() const override { return pid; }
    bool sawDrain() const override { return true; } // stale external flag must never follow a direct child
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
    int attempts = 0;
    opts.stable_ms = opts.poll_ms;
    opts.image = kB1;
    opts.replace = [&](const Watch& w) {
        CHECK(w.build == kB2 && child.current.build == w.build);
        CHECK(clockMs - w.since == opts.stable_ms);
        CHECK(loadStateFromMem(fs).build == kB2);
        ++attempts;
        return store::Status::failed("simulated exec failure");
    };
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
            } else if (watches == 4) {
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
    CHECK(attempts == 1);
    CHECK((child.spawned == std::vector<std::string>{kB1}));
}

// The model job copies only this test binary into private placements. Its test child exits
// when exec closes the pipe. The new image takes the production command path and reaps it.
std::string placeProgram(const std::string& self, const std::string& root, const std::string& tag,
                         bool tested, bool compatible) {
    namespace fs = std::filesystem;
    const std::string stage = root + "/stage-" + tag;
    fs::create_directories(stage + "/bin");
    fs::create_directories(stage + "/drivers/claude/dist");
    fs::copy_file(self, stage + "/bin/nexus-server");
    fs::permissions(stage + "/bin/nexus-server", fs::perms(0755));
    std::ofstream(stage + "/drivers/claude/dist/main.js") << "// " << tag << "\n";
    std::string formats = builds::thisBuildFormats();
    if (!compatible) formats.erase(formats.find("format supervisor-exec "));
    std::ofstream(stage + "/formats") << formats;
    std::string hash;
    CHECK(builds::hashTree(stage, &hash).is_ok());
    const std::string evidence = root + "/evidence-" + tag;
    std::ofstream(evidence) << builds::evidenceText({hash, "pass", "reexec-trace"});
    builds::Result r;
    CHECK(builds::Builds(root, {}).place(stage, tested ? evidence : "", r) == builds::kExitOk);
    return hash;
}

struct Walk {
    std::string root, trace, oldBuild, target, fault;
    pid_t original = 0, child = 0;

    int id(const std::string& hash) const { return hash == oldBuild ? 1 : hash == target ? 2 : 0; }

    void sample(const std::string& phase, const std::string& image, pid_t pid) const {
        auto fs = store::make_posix_fs();
        std::unique_ptr<store::FileLock> other;
        const auto status = fs->lock(root + "/supervise", store::LockMode::Exclusive, other);
        CHECK(status.is_ok() || status.code() == store::Status::Code::Busy);
        const auto state = loadStateFromMem(*fs, root + "/supervise");
        std::ofstream out(trace, std::ios::app);
        out << (phase == "watch" ? "---- MODULE ReexecData ----\nRows == <<\n" : ",\n");
        out << " [phase |-> \"" << phase << "\", image |-> " << id(image)
            << ", child |-> " << (pid == child ? 73 : pid == 0 ? 0 : 99)
            << ", owners |-> " << (other ? 2 : 1) << ", crashes |-> " << state.crashes
            << ", shunned |-> " << (state.shunned.count(kB3) ? "TRUE" : "FALSE")
            << ", bad |-> " << (state.shunned.count(target) ? "TRUE" : "FALSE")
            << ", active |-> " << id(state.build) << "]";
        CHECK(out.good());
    }
};

void startTrace(const std::string& self, const std::string& path, const std::string& fault) {
    Walk w;
    w.root = path + ".fixture";
    w.trace = path;
    w.fault = fault;
    const std::string dir = w.root + "/supervise";
    auto fs = store::make_posix_fs();
    CHECK(fs->private_dir(w.root).is_ok() && fs->private_dir(dir).is_ok());
    w.oldBuild = placeProgram(self, w.root, "old", true, false);
    w.target = placeProgram(self, w.root, "target", true, true);
    builds::Builds placed(w.root, {});
    builds::Result br;
    CHECK(placed.makeCurrent(w.oldBuild, br) == builds::kExitOk);
    CHECK(placed.makeCurrent(w.target, br) == builds::kExitOk);
    SuperviseState disk;
    disk.build = w.target;
    disk.shunned = {kB3};
    disk.crashes = 1;
    CHECK(writeStateFile(*fs, dir, disk).is_ok());
    if (fault == "none") {
        Watch bad{3, 0, false, w.oldBuild, 0};
        CHECK(replaceSupervisor(w.root, bad, false).code() == store::Status::Code::Refused);
        bad.build = placeProgram(self, w.root, "untested", false, true);
        CHECK(replaceSupervisor(w.root, bad, false).code() == store::Status::Code::Refused);
        bad.build = kB3;
        CHECK(!replaceSupervisor(w.root, bad, false).is_ok());
        // An incompatible image and a child that is not ours fail before entering the loop.
        Options options;
        options.image = w.oldBuild;
        Result r;
        bad.build = w.target;
        CHECK(command(w.root, "", resumeArgs(bad), options, r) == kExitUsage);
        options.image = w.target;
        bad.child = ::getpid();
        CHECK(command(w.root, "", resumeArgs(bad), options, r) == kExitFailed);
        // An actual probe with the wrong directory must leave this image in charge.
        bad.child = 0;
        bad.lock = ::open(w.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        CHECK(bad.lock >= 0);
        CHECK(!replaceSupervisor(w.root, bad, true).is_ok());
        ::close(bad.lock);
    }

    int pipefd[2];
    CHECK(::pipe(pipefd) == 0);
    CHECK(::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC) == 0);
    w.original = ::getpid();
    w.child = ::fork();
    CHECK(w.child >= 0);
    if (w.child == 0) {
        ::close(pipefd[1]);
        char byte;
        while (::read(pipefd[0], &byte, 1) < 0 && errno == EINTR) {}
        ::_exit(77);
    }
    ::close(pipefd[0]);
    std::ofstream(w.root + "/walk") << w.original << " " << w.child << " " << w.oldBuild << " "
                                    << w.target << " " << fault << "\n";
    FakePlacement placement;
    placement.cur = w.target;
    placement.prev = w.oldBuild;
    placement.placed = placement.tested = {w.target, w.oldBuild};
    FakeHandoverGate gate(*fs, w.root + "/handover");
    FakeChildPort child;
    child.current = {ChildState::Serving, w.target, 0};
    child.pid = w.child;
    Options before;
    before.image = w.oldBuild;
    std::uint64_t clock = 42;
    before.now_ms = [&] { return clock; };
    before.sleep_ms = [&](std::uint64_t) { CHECK(clock == 42); clock += before.stable_ms; };
    before.replace = [&](const Watch& watch) -> store::Status {
        CHECK(clock == 42 + before.stable_ms);
        CHECK(watch.child == w.child && watch.build == w.target && !watch.draining);
        w.sample("watch", before.image, watch.child);
        return replaceSupervisor(w.root, watch, true);
    };
    SupervisorLoop loop(*fs, placement, gate, child, dir, before);
    Result r;
    (void)loop.run(r);
    CHECK(false);
}

int finishTrace(const std::string& self, const std::string& root, std::vector<std::string> flags) {
    Options opts;
    opts.image = builds::buildOfProgram(self);
    Result r;
    if (flags[0] == "--check-watch") return command(root, "", flags, opts, r);
    Walk w;
    w.root = root;
    w.trace = root.substr(0, root.size() - std::string(".fixture").size());
    CHECK(std::ifstream(root + "/walk") >> w.original >> w.child >> w.oldBuild >> w.target >> w.fault);
    CHECK(w.original == ::getpid() && opts.image == w.target);
    siginfo_t info{};
    CHECK(::waitid(P_PID, static_cast<id_t>(w.child), &info, WEXITED | WNOWAIT) == 0);
    CHECK(info.si_pid == w.child && info.si_status == 77);
    Watch watch;
    CHECK(decodeResume({flags.begin(), flags.end() - 1}, &watch));
    CHECK(watch.since == 42 && watch.child == w.child);
    // Plant a real gap in the lock or damage the transferred watch, without changing any observation.
    if (w.fault == "unlock") CHECK(::flock(watch.lock, LOCK_UN) == 0);
    w.sample("handoff", w.oldBuild, watch.child);
    if (w.fault == "forget") flags[2] = "0";
    if (w.fault == "reset") {
        auto fs = store::make_posix_fs();
        auto disk = loadStateFromMem(*fs, root + "/supervise");
        disk.crashes = 0;
        CHECK(writeStateFile(*fs, root + "/supervise", disk).is_ok());
    }
    struct End {};
    opts.resumed = [&](pid_t pid) {
        sigset_t blocked;
        CHECK(::sigprocmask(SIG_SETMASK, nullptr, &blocked) == 0);
        CHECK(!sigismember(&blocked, SIGINT) && !sigismember(&blocked, SIGTERM));
        w.sample("resumed", opts.image, pid);
        if (w.fault != "none") throw End{};
    };
    opts.hook = [&](const std::string& step) {
        CHECK(step != "load" && step != "spawn" && step != "check");
        if (step == "rb_unlock") {
            w.sample("rollback", opts.image, 0);
            throw End{}; // End before the real launcher would start another build.
        }
    };
    try {
        (void)command(root, "", flags, opts, r);
        CHECK(false);
    } catch (const End&) {
        // PosixChildPort also reaps strays when the faulty continuation lost the child.
        CHECK(::waitpid(w.child, nullptr, WNOHANG) == -1 && errno == ECHILD);
        std::ofstream(w.trace, std::ios::app) << "\n>>\n====\n";
    }
    return 0;
}

void testContinuation() {
    for (const auto& w : {Watch{5, 73, false, kB2, 42}, Watch{6, 0, true, kB1, 0}}) {
        Watch decoded;
        CHECK(decodeResume(resumeArgs(w), &decoded) && w == decoded);
        for (const auto& bad : {"2", "3x", "-1", "99999999999999999999999"}) {
            auto args = resumeArgs(w);
            args[1] = bad;
            CHECK(!decodeResume(args, &decoded));
        }
    }
    Watch decoded;
    CHECK(!decodeResume(resumeArgs({5, 73, true, kB2, 42}), &decoded));
    CHECK(!decodeResume(resumeArgs({5, 73, false, "broken", 42}), &decoded));
    CHECK(!decodeResume({"--resume-watch"}, &decoded));
}

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "all";
    if (group == "reexec_trace" && argc == 4) {
        startTrace(argv[0], argv[3], argv[2]);
        return 0;
    }
    if (group == "supervise") {
        CHECK(argc == 11 && std::string(argv[2]) == "--dir" && std::string(argv[10]) == "--launchd");
        return finishTrace(argv[0], argv[3], {argv + 4, argv + 11});
    }
    if (group == "all" || group == "continuation") testContinuation();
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
