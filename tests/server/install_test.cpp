// Unit tests of install (src/server/install.h): the `processes` answer, the service managers' text, and the engine over
// a world of fakes (the manager's job, the process table, the control socket, the handover). No real time, files,
// processes, sockets or network.

#include "server/install.h"
#include "server/launch_agent.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace nexus;
using namespace nexus::server;
using namespace nexus::server::install;

namespace {

int gChecks = 0;

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        ++gChecks;                                                                             \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "install_test FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            std::exit(1);                                                                      \
        }                                                                                      \
    } while (0)

bool has(const std::vector<std::string>& lines, const std::string& part) {
    for (const std::string& l : lines) {
        if (l.find(part) != std::string::npos) return true;
    }
    return false;
}

void testProcesses() {
    Processes p;
    p.pid = 4242;
    p.session = "login";
    p.drivers = {{1, 501}, {7, 502}};
    p.services = {{"sprint-board", 600}};
    const std::string text = formatProcesses(p);
    CHECK(text == "pid 4242\nsession login\ndriver 1 501\ndriver 7 502\nservice sprint-board 600\nOK\n");
    Processes back;
    std::string why;
    CHECK(readProcesses(text, &back, &why));
    CHECK(back == p);
    CHECK(readProcesses("pid 1\nsession background\nOK\n", &back, &why) && back.session == "background");
    // Refused: no OK, a line that does not read, the same driver twice, a session it does not know, no pid.
    CHECK(!readProcesses("pid 1\nsession login\n", &back, &why) && why.find("OK") != std::string::npos);
    CHECK(!readProcesses("pid 1\nsession login\nwhat\nOK\n", &back, &why));
    CHECK(!readProcesses("pid 1\nsession login\ndriver 1 2\ndriver 1 3\nOK\n", &back, &why));
    CHECK(!readProcesses("pid 1\nsession elsewhere\nOK\n", &back, &why));
    CHECK(!readProcesses("session login\nOK\n", &back, &why));
    CHECK(!readProcesses("pid 1\nsession login\ndriver 1 2 3\nOK\n", &back, &why));
    CHECK(!readProcesses("pid 0\nsession login\nOK\n", &back, &why));
    CHECK(!readProcesses("pid 1\nsession login\nOK\nmore\n", &back, &why));
}

void testTools() {
    Job j;
    CHECK(readSystemdShow("LoadState=loaded\nMainPID=812\nExecStart={ path=/h/.nexus/server/current/bin/nexus-server ; "
                          "argv[]=/h/.nexus/server/current/bin/nexus-server supervise --dir /h/.nexus/server ; "
                          "ignore_errors=no ; start_time=[n/a] ; stop_time=[n/a] ; pid=0 ; code=(null) ; status=0/0 }\n",
                          &j));
    CHECK(j.loaded && j.pid == 812 && j.supervises);
    Job k;
    CHECK(readSystemdShow("LoadState=not-found\nMainPID=0\nExecStart=\n", &k));
    CHECK(!k.loaded && k.pid == 0 && !k.supervises);
    Job s;
    CHECK(readSystemdShow("LoadState=loaded\nMainPID=9\nExecStart={ path=/x/nexus-server ; argv[]=/x/nexus-server serve "
                          "--dir /d ; }\n", &s));
    CHECK(s.loaded && s.pid == 9 && !s.supervises);
    Job none;
    CHECK(!readSystemdShow("", &none));
    // The one program's unit (supervision.h systemdUnit): the server word before the verb.
    Job one;
    CHECK(readSystemdShow("LoadState=loaded\nMainPID=44\nExecStart={ path=/h/.nexus/server/current/bin/nexus ; "
                          "argv[]=/h/.nexus/server/current/bin/nexus server supervise --dir /h/.nexus/server ; }\n", &one));
    CHECK(one.loaded && one.pid == 44 && one.supervises);
    Job oneServe;
    CHECK(readSystemdShow("LoadState=loaded\nMainPID=45\nExecStart={ path=/x/nexus ; argv[]=/x/nexus server serve "
                          "--dir /d ; }\n", &oneServe));
    CHECK(!oneServe.supervises);

    CHECK(launch::parsePrintPid("gui/501/com.x = {\n\tactive count = 1\n\tpath = /p.plist\n\tstate = running\n\n\t"
                                "program = /x\n\tpid = 7311\n\timmediate reason = speculative\n}\n") == 7311);
    CHECK(launch::parsePrintPid("gui/501/com.x = {\n\tstate = not running\n}\n") == 0);
    CHECK(launch::parsePrintPid("\tpid = 12x\n") == 0);
    CHECK(launch::parsePrintPid("\tparent pid = 5\n") == 0);
}

// ---- the engine over fakes ----

const std::string kOld(64, '1');
const std::string kNew(64, '2');
constexpr pid_t kJobPid = 10;
constexpr pid_t kSupPid = 20;

struct World {
    // The manager's job.
    bool hasJob = true;
    bool loaded = true;
    bool supervises = true;
    int starts = 0;
    // The job's supervisor keeps a swapped server (its build states supervise-swap); one from before the swap is
    // ended only after its server drained, and the job's start brings one of the current build.
    bool keepsSwap = true;
    bool jobSupAlive = true;
    std::vector<int> jobSupSignals;
    bool jobSupEndedWhileServing = false;
    std::string jobSupBuild;   // the build the job's supervisor runs (its file under /srv/builds), empty: unread
    bool oldTakesSwap = true;   // the build before states server-swap
    // The server.
    bool serving = true;
    std::string build = kOld;
    pid_t pid = 100;
    pid_t parent = kJobPid;
    std::string session = "login";
    std::map<std::uint64_t, pid_t> drivers = {{1, 300}};
    std::map<std::string, pid_t> services = {{"sprint-board", 400}};
    bool knowsProcesses = true;
    // The swap's answer lost (the studio, 2026-11-30 21:41): the handover asks the engine's start while the server's
    // process execs the target, its socket away (inGap), as the handover before the fix did.
    bool gapLost = false;
    bool inGap = false;
    int startRefusals = 0;
    // An outside supervisor.
    bool sup = false;
    bool supIgnoresTerm = false;
    std::vector<int> supSignals;
    bool supEndedWhileServing = false;
    // The target's character, and what the handover does.
    std::string newSession = "login";
    bool newKeepsDrivers = true;
    bool work = false;
    int handoverExit = -1;   // -1: as the world goes
    int rollbackExit = 0;
    std::vector<std::pair<std::string, bool>> handovers;   // (hash, allowSwap)
    std::vector<bool> interrupts;                          // each handover's --interrupt
    std::vector<std::string> events;
};

struct FakeManager final : Manager {
    World& w;
    explicit FakeManager(World& world) : w(world) {}
    std::optional<Job> find(std::string*) override {
        if (!w.hasJob) return std::nullopt;
        Job j{"launchd", "gui/501/com.robotgamedevelopers.nexus-server", w.loaded, w.supervises, kJobPid, w.keepsSwap};
        return j;
    }
    bool start(std::string*) override {
        ++w.starts;
        w.events.push_back("job-start");
        w.keepsSwap = true;   // the job's supervisor now runs the current build
        w.jobSupAlive = true;
        w.jobSupBuild.clear();   // started fresh from current
        return true;
    }
};

struct FakeOs final : Os {
    World& w;
    explicit FakeOs(World& world) : w(world) {}
    pid_t parent(pid_t pid) override {
        if (pid == w.pid && w.serving) return w.parent;
        if (pid == kSupPid && w.sup) return 1;
        return 0;
    }
    bool alive(pid_t pid) override {
        if (pid == kSupPid) return w.sup;
        if (pid == kJobPid) return w.jobSupAlive;
        if (pid == w.pid) return w.serving || w.inGap;
        for (const auto& [id, p] : w.drivers) {
            if (p == pid) return w.serving;
        }
        for (const auto& [n, p] : w.services) {
            if (p == pid) return w.serving;
        }
        return false;
    }
    std::vector<std::string> args(pid_t pid) override {
        if (pid == kSupPid && w.sup) return {"/h/.nexus/server/builds/x/bin/nexus-server", "supervise", "--dir", "/srv"};
        if (pid == kJobPid && w.jobSupAlive) return {"/h/.local/bin/nexus-server", "supervise", "--launchd", "--dir", "/srv"};
        return {};
    }
    std::string exe(pid_t pid) override {
        if (pid == kJobPid && w.jobSupAlive && !w.jobSupBuild.empty()) return "/srv/builds/" + w.jobSupBuild + "/bin/nexus-server";
        return std::string();
    }
    bool signal(pid_t pid, int sig) override {
        if (pid == kJobPid && w.jobSupAlive) {
            w.jobSupSignals.push_back(sig);
            w.events.push_back("job-sup-term");
            if (w.serving || w.inGap) w.jobSupEndedWhileServing = true;
            w.jobSupAlive = false;
            return true;
        }
        if (pid != kSupPid || !w.sup) return false;
        w.supSignals.push_back(sig);
        w.events.push_back(sig == SIGTERM ? "sup-term" : "sup-kill");
        if (sig == SIGTERM && w.supIgnoresTerm) return true;
        if (w.serving) w.supEndedWhileServing = true;
        w.sup = false;
        return true;
    }
};

struct FakeControl final : Control {
    World& w;
    explicit FakeControl(World& world) : w(world) {}
    store::Status status(ServerSeen* out) override {
        *out = ServerSeen{};
        out->serving = w.serving;
        if (w.serving) {
            out->build = w.build;
            out->pid = w.pid;
        }
        return store::Status::ok();
    }
    bool processes(Processes* out, bool* known, std::string*) override {
        *known = w.knowsProcesses;
        if (!w.knowsProcesses) return false;
        out->pid = w.pid;
        out->session = w.session;
        out->drivers = w.drivers;
        out->services = w.services;
        return true;
    }
};

struct Rig {
    World w;
    FakeManager manager{w};
    FakeOs os{w};
    FakeControl control{w};
    std::unique_ptr<Engine> engine;

    explicit Rig(bool interrupt = false, Fault fault = Fault::None) {
        Options o;
        o.interrupt = interrupt;
        o.fault = fault;
        std::uint64_t t = 0;
        o.now_ms = [t]() mutable { return t += 100; };
        o.sleep_ms = [](std::uint64_t) {};
        o.hook = [this](const std::string& e) { w.events.push_back(e); };
        o.build_states = [this](const std::string& hash, const char*, std::uint32_t) {
            return hash != kOld || w.oldTakesSwap;
        };
        engine = std::make_unique<Engine>("/srv", "/h", manager, os, control,
            [this](const std::string& hash, bool allowSwap, bool interrupt, std::vector<std::string>* out,
                   std::vector<std::string>*) {
                w.handovers.emplace_back(hash, allowSwap);
                w.interrupts.push_back(interrupt);
                const bool rollingBack = w.handovers.size() > 1;
                if (rollingBack && w.rollbackExit != 0) return w.rollbackExit;
                if (!rollingBack && w.handoverExit >= 0) return w.handoverExit;
                if (w.serving && allowSwap && w.gapLost) {
                    // The exec's gap, the answer lost: the start asked while the process runs ends nothing.
                    w.serving = false;
                    w.inGap = true;
                    std::string why;
                    if (!engine->startThroughManager(&why)) {
                        ++w.startRefusals;
                    } else if (w.jobSupEndedWhileServing) {
                        // The supervisor ended took its child, the swapped server, with it: the job starts it cold.
                        w.inGap = false;
                        w.serving = true;
                        w.build = hash;
                        w.pid += 100;
                        w.drivers.clear();
                        out->push_back("serving " + hash);
                        return 0;
                    }
                    w.inGap = false;
                    w.serving = true;
                    w.build = hash;
                    out->push_back("serving " + hash);
                    return 0;
                }
                if (w.serving && allowSwap) {
                    // The swap: the same process, its drivers and services.
                    w.build = hash;
                    w.session = hash == kNew ? w.newSession : "login";
                    if (!w.newKeepsDrivers) w.drivers.clear();
                    out->push_back("serving " + hash);
                    return 0;
                }
                if (w.serving) {
                    if (w.work && !interrupt) return handover::kExitDeferred;
                    w.work = false;   // --interrupt: the work outlasting the grace is stopped
                    w.serving = false;   // drained at a quiet point
                    w.drivers.clear();
                }
                std::string why;
                if (!engine->startThroughManager(&why)) return handover::kExitFailed;
                w.serving = true;
                w.build = hash;
                w.pid += 100;
                w.parent = kJobPid;
                w.session = hash == kNew ? w.newSession : "login";
                out->push_back("serving " + hash);
                return 0;
            },
            o);
    }
    int run(Result& r) { return engine->run(kNew, r); }
};

void testSwapGap() {
    // The swap's answer lost and the job's supervisor of another build (the studio, 2026-11-30 21:41): a start asked in
    // the exec's gap ends no supervisor and starts nothing, the swap carries on, and the same process serves the target
    // with its drivers (Install.tla StopSup, LiveServes, SwapNeverCold).
    {
        Rig g;
        g.w.gapLost = true;
        g.w.jobSupBuild = "2a08793e";
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.startRefusals == 1);
        CHECK(g.w.jobSupSignals.empty() && !g.w.jobSupEndedWhileServing && g.w.jobSupAlive);
        CHECK(g.w.starts == 0);
        CHECK(has(r.out, "swapped in place: 1 drivers and 1 services went on"));
        CHECK(g.engine->before().otherSupervisor == kJobPid);
    }
    // Reversed (Fault::EndLiveSup, the code before): the supervisor is ended with the swapped server running, the job
    // starts the target cold, and the drivers did not go on.
    {
        Rig g(false, Fault::EndLiveSup);
        g.w.gapLost = true;
        g.w.jobSupBuild = "2a08793e";
        Result r;
        (void)g.run(r);
        CHECK(g.w.startRefusals == 0);
        CHECK(!g.w.jobSupSignals.empty() && g.w.jobSupEndedWhileServing);
        CHECK(g.w.starts == 1);
        CHECK(!has(r.out, "swapped in place"));
    }
    // serverStillRuns: the process seen before, alive with its socket away; after a drain's exit, gone.
    {
        Rig g;
        g.w.handoverExit = 0;
        Result r;
        (void)g.run(r);
        g.w.serving = false;
        g.w.inGap = true;
        CHECK(g.engine->serverStillRuns());
        std::string why;
        CHECK(!g.engine->startThroughManager(&why));
        CHECK(why.find("still runs") != std::string::npos);
        g.w.inGap = false;
        CHECK(!g.engine->serverStillRuns());
    }
}

void testEngine() {
    // Under the job: a swap, the same process, every driver and service went on; the job is never started.
    {
        Rig g;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && g.w.handovers[0].second);
        CHECK(g.w.starts == 0);
        CHECK(has(r.out, "swapped in place: 1 drivers and 1 services went on"));
        CHECK(g.w.events.back() == "confirmed");
    }
    // Outside the job, under a supervisor of its own: no swap; the server drains, then the supervisor is ended, then the
    // job starts the target.
    {
        Rig g;
        g.w.parent = kSupPid;
        g.w.sup = true;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && !g.w.handovers[0].second);
        CHECK(g.w.supSignals == std::vector<int>{SIGTERM});
        CHECK(!g.w.supEndedWhileServing);
        CHECK(g.w.starts == 1);
        const auto at = [&](const std::string& e) {
            for (std::size_t i = 0; i < g.w.events.size(); ++i) if (g.w.events[i] == e) return i;
            return g.w.events.size();
        };
        CHECK(at("drained") < at("sup-term") && at("sup-term") < at("sup-ended") && at("sup-ended") < at("job-start"));
        CHECK(has(r.out, "runs outside gui/501/com.robotgamedevelopers.nexus-server"));
        CHECK(has(r.out, "handed over at a quiet point"));
    }
    // Its supervisor ignores SIGTERM: SIGKILL, still after the drain.
    {
        Rig g;
        g.w.parent = kSupPid;
        g.w.sup = true;
        g.w.supIgnoresTerm = true;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK((g.w.supSignals == std::vector<int>{SIGTERM, SIGKILL}));
        CHECK(!g.w.supEndedWhileServing);
    }
    // Outside, with work running: the drain defers, nothing is cut, the supervisor is never signalled, nothing started.
    {
        Rig g;
        g.w.parent = kSupPid;
        g.w.sup = true;
        g.w.work = true;
        Result r;
        CHECK(g.run(r) == kExitDeferred);
        CHECK(g.w.supSignals.empty() && g.w.starts == 0 && g.w.serving && g.w.build == kOld);
    }
    // Forked from ssh with no supervisor (its parent launchd): drained, the job starts the target.
    {
        Rig g;
        g.w.parent = 1;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(!g.w.handovers[0].second && g.w.starts == 1 && g.w.supSignals.empty());
    }
    // No server: the job starts the target.
    {
        Rig g;
        g.w.serving = false;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.starts == 1);
    }
    // No job, a job not loaded, a job that runs `serve`: refused, and no handover.
    for (int i = 0; i < 3; ++i) {
        Rig g;
        if (i == 0) g.w.hasJob = false;
        if (i == 1) g.w.loaded = false;
        if (i == 2) g.w.supervises = false;
        Result r;
        CHECK(g.run(r) == kExitRefused);
        CHECK(g.w.handovers.empty());
        CHECK(has(r.err, i == 0 ? "no service manager job" : i == 1 ? "is not loaded" : "runs `nexus-server serve`"));
    }
    // The target serves in a background session: not confirmed, rolled back by a swap back, exit 5.
    {
        Rig g;
        g.w.newSession = "background";
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(g.w.handovers.size() == 2 && g.w.handovers[1].first == kOld && g.w.handovers[1].second);
        CHECK(g.w.build == kOld);
        CHECK(has(r.err, "background session"));
        CHECK(has(r.out, "rolled back to " + kOld));
    }
    // A driver lost through the swap: not confirmed, rolled back.
    {
        Rig g;
        g.w.newKeepsDrivers = false;
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(has(r.err, "session 1's driver (process 300) did not go on through the swap"));
    }
    // A target that does not answer `processes`: not confirmed.
    {
        Rig g;
        g.w.knowsProcesses = false;
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(has(r.err, "does not answer `processes`"));
    }
    // The job's supervisor is from before the swap (the studio, 2026-11-30: it drained the swapped server as stale, the
    // confirm refused a server serving the target, and the rollback ended every turn): no swap. The server drains at a
    // quiet point, then that supervisor is ended, never while its server serves, and the job starts the target under a
    // supervisor of the current build.
    {
        Rig g;
        g.w.keepsSwap = false;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && !g.w.handovers[0].second);
        CHECK(g.w.jobSupSignals == std::vector<int>{SIGTERM});
        CHECK(!g.w.jobSupEndedWhileServing);
        CHECK(g.w.starts == 1 && g.w.build == kNew);
        CHECK(has(r.out, "not swapped: gui/501/com.robotgamedevelopers.nexus-server's supervisor"));
        CHECK(has(r.out, "handed over at a quiet point"));
    }
    // The job's supervisor runs another build than the target (the studio, 2026-11-30: an older supervisor found the
    // target damaged, stopped it and halted). A swap keeps it (nothing is started); a server replaced by a drain has it
    // ended once the server has gone, and the job starts the target under a supervisor of its own build.
    {
        Rig g;
        g.w.jobSupBuild = kOld;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && g.w.handovers[0].second);
        CHECK(g.w.jobSupSignals.empty() && g.w.starts == 0);
    }
    {
        Rig g;
        g.w.jobSupBuild = kOld;
        g.w.parent = 1;   // outside the job: drained, not swapped
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && !g.w.handovers[0].second);
        CHECK(g.w.jobSupSignals == std::vector<int>{SIGTERM});
        CHECK(!g.w.jobSupEndedWhileServing);
        CHECK(g.w.starts == 1 && g.w.build == kNew);
        CHECK(has(r.out, "it runs build " + kOld + ", not the target"));
    }
    // Of the target's own build: kept.
    {
        Rig g;
        g.w.jobSupBuild = kNew;
        g.w.parent = 1;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.jobSupSignals.empty() && g.w.starts == 1);
    }
    // --interrupt: never a swap, even where one would be taken; the work is stopped by the handover's --interrupt, the
    // job's supervisor (of the current build too) ended once the server has gone, and the job starts the target. The
    // rollback is never --interrupt.
    {
        Rig g(true);
        g.w.work = true;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && !g.w.handovers[0].second && g.w.interrupts[0]);
        CHECK(g.w.jobSupSignals == std::vector<int>{SIGTERM});
        CHECK(!g.w.jobSupEndedWhileServing);
        CHECK(g.w.starts == 1 && g.w.build == kNew);
        CHECK(has(r.out, "--interrupt: no swap"));
    }
    {
        Rig g(true);
        g.w.newSession = "background";
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(g.w.interrupts.size() == 2 && g.w.interrupts[0] && !g.w.interrupts[1]);
    }
    // The same with work running: deferred, nothing cut, nothing signalled or started.
    {
        Rig g;
        g.w.keepsSwap = false;
        g.w.work = true;
        Result r;
        CHECK(g.run(r) == kExitDeferred);
        CHECK(g.w.handovers.size() == 1 && !g.w.handovers[0].second);
        CHECK(g.w.jobSupSignals.empty() && g.w.starts == 0 && g.w.serving && g.w.build == kOld);
    }
    // A confirm that fails where the build before takes no swap: no rollback at all. The target serves on with its
    // work, nothing stopped or started, and install says so (exit 1).
    {
        Rig g;
        g.w.newSession = "background";
        g.w.oldTakesSwap = false;
        g.w.work = true;
        Result r;
        CHECK(g.run(r) == kExitFailed);
        CHECK(g.w.handovers.size() == 1);
        CHECK(g.w.serving && g.w.build == kNew && g.w.starts == 0 && g.w.drivers.size() == 1);
        CHECK(has(r.err, "not rolled back: the server (process 100) serves " + kNew));
        CHECK(has(r.err, "a rollback never stops work"));
    }
    // The rollback fails: exit 1, said.
    {
        Rig g;
        g.w.newSession = "background";
        g.w.rollbackExit = handover::kExitFailed;
        Result r;
        CHECK(g.run(r) == kExitFailed);
        CHECK(has(r.err, "the rollback to " + kOld + " did not finish"));
    }
    // The handover's own outcomes: rolled back (the target never served), busy, refused.
    for (const int hc : {handover::kExitRolledBack, handover::kExitBusy, handover::kExitRefused, handover::kExitFailed}) {
        Rig g;
        g.w.handoverExit = hc;
        Result r;
        CHECK(g.run(r) == hc);
        CHECK(g.w.handovers.size() == 1);
    }
}

void testCommand() {
    Result r;
    CHECK(command("/nonexistent-install-test", "/h", {}, r) == kExitUsage);
    CHECK(command("/nonexistent-install-test", "/h", {"help"}, r) == kExitOk && has(r.out, "never starts a server"));
    CHECK(command("/nonexistent-install-test", "/h", {"no-such-build-or-hash"}, r) == kExitUsage);
    CHECK(command("/nonexistent-install-test", "/h", {"."}, r) == kExitRefused && has(r.err, "untested build"));
    CHECK(command("/nonexistent-install-test", "/h", {kNew, "--evidence", "e"}, r) == kExitUsage);
    CHECK(command("/nonexistent-install-test", "/h", {kNew, kOld}, r) == kExitUsage);
    // --interrupt reads as a flag, not the target.
    CHECK(command("/nonexistent-install-test", "/h", {kNew, "--interrupt"}, r) == kExitRefused && has(r.err, "is not placed"));
}

} // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : std::string();
    const struct {
        const char* name;
        void (*fn)();
    } groups[] = {
        {"processes", testProcesses},
        {"tools", testTools},
        {"engine", testEngine},
        {"swap-gap", testSwapGap},
        {"command", testCommand},
    };
    int ran = 0;
    for (const auto& g : groups) {
        if (only.empty() || only == g.name) {
            g.fn();
            ++ran;
        }
    }
    if (ran == 0) {
        std::fprintf(stderr, "install_test: unknown group `%s`\n", only.c_str());
        return 2;
    }
    std::printf("install_test (%s): %d checks passed\n", only.empty() ? "all" : only.c_str(), gChecks);
    return 0;
}
