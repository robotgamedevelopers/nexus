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
    // A driver the server retired at idle after the swap adopted it: its own line, after the services.
    Processes r;
    r.pid = 4242;
    r.session = "login";
    r.drivers = {{2, 503}};
    r.retired = {{2, 502}, {5, 504}};
    const std::string retiredText = formatProcesses(r);
    CHECK(retiredText == "pid 4242\nsession login\ndriver 2 503\nretired 2 502\nretired 5 504\nOK\n");
    CHECK(readProcesses(retiredText, &back, &why) && back == r);
    CHECK(!readProcesses("pid 1\nsession login\nretired 1 2\nretired 1 3\nOK\n", &back, &why));
    CHECK(!readProcesses("pid 1\nsession login\nretired 1\nOK\n", &back, &why) && why.find("retired") != std::string::npos);
    CHECK(!readProcesses("pid 1\nsession login\nretired 1 0\nOK\n", &back, &why));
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
    std::map<std::uint64_t, pid_t> retired;   // the drivers the server says it retired at idle (its `retired` lines)
    bool knowsProcesses = true;
    // An outside supervisor.
    bool sup = false;
    bool supIgnoresTerm = false;
    std::vector<int> supSignals;
    bool supEndedWhileServing = false;
    // The target's character, and what the handover does.
    std::string newSession = "login";
    bool newKeepsDrivers = true;
    // The target retires each adopted driver at idle as it adopts it (docs/builds.md, "An adopted driver retires at
    // idle"), and says so in `processes`; with a fresh pid, a prompt has since started one of its own build.
    bool newRetiresDrivers = false;
    pid_t freshDriver = 0;
    pid_t retiredNamesPid = 0;   // nonzero: the `retired` line names this process, not the one retired
    std::uint64_t loseInSwap = 0;   // nonzero: that session's driver ends in the swap, for no reason the target names
    bool work = false;
    int handoverExit = -1;   // -1: as the world goes
    int rollbackExit = 0;
    std::vector<std::pair<std::string, bool>> handovers;   // (hash, allowSwap)
    std::vector<bool> interrupts;                          // each handover's --interrupt
    std::vector<std::string> events;
    // The canary's port: each AI's readiness by the build whose drivers it starts, and the builds it was asked.
    std::map<std::string, std::vector<AIReady>> readyOn;
    std::vector<std::string> canaryAsked;
    bool canaryFails = false;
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
        if (pid == w.pid) return w.serving;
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
            if (w.serving) w.jobSupEndedWhileServing = true;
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
        out->retired = w.retired;
        return true;
    }
};

struct Rig {
    World w;
    FakeManager manager{w};
    FakeOs os{w};
    FakeControl control{w};
    std::unique_ptr<Engine> engine;

    explicit Rig(bool interrupt = false, bool canary = false, bool force = false, Fault fault = Fault::None) {
        Options o;
        o.interrupt = interrupt;
        o.force = force;
        o.fault = fault;
        if (canary) {
            o.canary = [this](const std::string& build, std::vector<AIReady>* ais, std::string* why) {
                w.canaryAsked.push_back(build);
                if (w.canaryFails && build == kNew) {
                    *why = "the AIs in /srv/nexus-config do not read";
                    return false;
                }
                *ais = w.readyOn[build];
                return true;
            };
        }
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
                if (w.serving && allowSwap) {
                    // The swap: the same process, its drivers and services.
                    w.build = hash;
                    w.session = hash == kNew ? w.newSession : "login";
                    if (!w.newKeepsDrivers) w.drivers.clear();
                    if (w.loseInSwap != 0 && hash == kNew) w.drivers.erase(w.loseInSwap);
                    if (w.newRetiresDrivers && hash == kNew) {
                        for (const auto& [id, p] : w.drivers) w.retired[id] = w.retiredNamesPid ? w.retiredNamesPid : p;
                        w.drivers.clear();
                        if (w.freshDriver > 0) w.drivers[1] = w.freshDriver;
                    }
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
    // The studio, 2026-12-01: the target retired the adopted drivers at idle as it adopted them (they ran the build
    // before), and the confirm took each as lost in the swap and rolled the install back. A driver the target names as
    // retired, that very process, went through the swap: confirmed, and said.
    {
        Rig g;
        g.w.drivers = {{1, 300}, {2, 301}};
        g.w.newRetiresDrivers = true;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.handovers.size() == 1 && g.w.build == kNew);
        CHECK(has(r.out, "swapped in place: 0 drivers and 1 services went on"));
        CHECK(has(r.out, "session 1's driver (process 300) ran the build before: the new build retired it at idle"));
        CHECK(has(r.out, "session 2's driver (process 301) ran the build before: the new build retired it at idle"));
        CHECK(r.err.empty());
    }
    // Retired, and a prompt since started a fresh driver of the target's build: confirmed.
    {
        Rig g;
        g.w.newRetiresDrivers = true;
        g.w.freshDriver = 350;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(has(r.out, "session 1's driver (process 300) ran the build before"));
    }
    // A `retired` line that names another process: the driver before is lost, not retired. Rolled back.
    {
        Rig g;
        g.w.newRetiresDrivers = true;
        g.w.retiredNamesPid = 999;
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(has(r.err, "session 1's driver (process 300) did not go on through the swap"));
    }
    // One driver retired, the other lost in the swap: the lost one still fails the confirm.
    {
        Rig g;
        g.w.drivers = {{1, 300}, {2, 301}};
        g.w.newRetiresDrivers = true;
        g.w.loseInSwap = 2;
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(has(r.err, "session 2's driver (process 301) did not go on through the swap"));
        CHECK(!has(r.err, "session 1's driver"));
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

// The canary (install.h; models/Install.tla Canary, witnesses no-canary and canary-adopted): after the confirm, each
// AI's driver of the target, started from its build, against each AI's readiness on the build before.
void testCanary() {
    const std::vector<AIReady> ready = {{"emma", true, ""}, {"ada", true, ""}};
    // The breakage of 2026-12-01: a target whose drivers list a tool Antigravity refuses. Swapped in place, the
    // server's drivers are the adopted ones, of the build before, and still serve: the canary asks the target's own,
    // which fail, and the install rolls back by a swap, saying which AI and why in one line.
    {
        Rig g(false, true);
        g.w.readyOn[kOld] = ready;
        g.w.readyOn[kNew] = {{"emma", false, "tools: nexus_sprint: the pattern uses what Go's regexp lacks"},
                             {"ada", true, ""}};
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(g.w.handovers.size() == 2 && g.w.handovers[0].second && g.w.handovers[1].first == kOld &&
              g.w.handovers[1].second);
        CHECK(g.w.pid == 100 && g.w.drivers.count(1) == 1);   // swapped: the same process, its adopted driver alive
        CHECK((g.w.canaryAsked == std::vector<std::string>{kOld, kNew}));
        CHECK(g.w.build == kOld);
        int lines = 0;
        for (const std::string& l : r.err) {
            if (l.find("not kept") != std::string::npos) ++lines;
        }
        CHECK(lines == 1);
        CHECK(has(r.err, "not kept: the target stops emma: tools: nexus_sprint"));
        CHECK(!has(r.err, "ada:"));
        CHECK(has(r.out, "rolled back to " + kOld));
        const auto at = [&](const std::string& e) {
            for (std::size_t i = 0; i < g.w.events.size(); ++i) if (g.w.events[i] == e) return i;
            return g.w.events.size();
        };
        CHECK(at("handed") < at("canary") && at("canary") < at("rollback") && at("rollback") < at("rolled-back"));
    }
    // The reversed fault: the canary asks the drivers the server runs, after a swap the adopted ones of the build
    // before, which are fine; the broken target is kept. So the test above holds only because the target's own
    // drivers are asked.
    {
        Rig g(false, true, false, Fault::CanaryAdopted);
        g.w.readyOn[kOld] = ready;
        g.w.readyOn[kNew] = {{"emma", false, "tools"}, {"ada", true, ""}};
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK((g.w.canaryAsked == std::vector<std::string>{kOld, kOld}));
    }
    // --force: kept, saying which AI it stops.
    {
        Rig g(false, true, true);
        g.w.readyOn[kOld] = ready;
        g.w.readyOn[kNew] = {{"emma", false, "tools: nexus_sprint"}, {"ada", true, ""}};
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.build == kNew && g.w.handovers.size() == 1);
        CHECK(has(r.err, "kept with --force, though the canary found the target stops emma: tools: nexus_sprint"));
    }
    // Every AI ready before is ready after: kept. An AI not ready before (not signed in) and not after is not the
    // target's doing; one the target lists newly is not counted either.
    {
        Rig g(false, true);
        g.w.readyOn[kOld] = {{"emma", true, ""}, {"ada", false, "not signed in"}};
        g.w.readyOn[kNew] = {{"emma", true, ""}, {"ada", false, "not signed in"}, {"zed", false, "new"}};
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(has(r.out, "canary: every AI ready before is ready on " + kNew + " (3 checked"));
    }
    // Replaced at a quiet point (no swap: the server outside the job), the canary asks the target too, and a broken
    // one is swapped back to the build before.
    {
        Rig g(false, true);
        g.w.parent = 1;
        g.w.readyOn[kOld] = ready;
        g.w.readyOn[kNew] = {{"emma", true, ""}};   // ada's line gone from the target's check
        Result r;
        CHECK(g.run(r) != kExitOk);
        CHECK((g.w.canaryAsked == std::vector<std::string>{kOld, kNew}));
        CHECK(has(r.err, "not kept: the target stops ada: the target's check does not list it"));
    }
    // The canary cannot check the target at all: not kept.
    {
        Rig g(false, true);
        g.w.readyOn[kOld] = ready;
        g.w.canaryFails = true;
        Result r;
        CHECK(g.run(r) == kExitRolledBack);
        CHECK(has(r.err, "the canary could not check the target's drivers: the AIs in /srv/nexus-config do not read"));
    }
    // No server before: nothing to compare with, said, and kept; the planted no-canary never asks.
    {
        Rig g(false, true);
        g.w.serving = false;
        Result r;
        CHECK(g.run(r) == kExitOk);
        CHECK(g.w.canaryAsked.empty() && has(r.out, "canary: no build served before"));
        Rig n(false, true, false, Fault::NoCanary);
        n.w.readyOn[kNew] = {{"emma", false, "tools"}};
        CHECK(n.run(r) == kExitOk && n.w.canaryAsked.empty());
    }
    // lostReadiness and the drivers file pinned to a build.
    CHECK(lostReadiness({{"a", true, ""}}, {{"a", false, ""}}) == std::vector<std::string>{"a: not ready"});
    CHECK(lostReadiness({{"a", false, "x"}}, {{"a", false, "y"}}).empty());
    const std::string hash(64, 'c');
    CHECK(pinDriversToBuild("driver claude /n/venv/bin/node /srv/current/drivers/claude/dist/src/main.js\n"
                            "primary-driver codex [\"/srv/venv/bin/python\",\"/srv/current/bin/x\"]\n",
                            "/srv/", hash) ==
          "driver claude /n/venv/bin/node /srv/builds/" + hash + "/drivers/claude/dist/src/main.js\n"
          "primary-driver codex [\"/srv/venv/bin/python\",\"/srv/builds/" + hash + "/bin/x\"]\n");
    CHECK(pinDriversToBuild("/other/current/x /srv/currently", "/srv", hash) == "/other/current/x /srv/currently");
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
    // --force too.
    CHECK(command("/nonexistent-install-test", "/h", {kNew, "--force"}, r) == kExitRefused && has(r.err, "is not placed"));
    CHECK(command("/nonexistent-install-test", "/h", {"help"}, r) == kExitOk && has(r.out, "--force: kept even so"));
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
        {"canary", testCanary},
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
