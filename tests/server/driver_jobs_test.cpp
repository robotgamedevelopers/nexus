// Driver jobs (src/server/driver_jobs.h, Drivers::endTree, sweep; docs/continuity.md; models/DriverEnd.tla):
//
//   pure     the tree followed by parent id, an orphan kept by pid and start time, a reused pid dropped, the driver
//            never in it; the end plan (each pid, each group a tracked process leads, never the driver's); the line
//            that names what ended; holdsWork.
//   drivers  over a fake process table: a driver whose harness starts a background shell in a group of its own
//            (Claude Code does), the harness replaced so the shell is orphaned, then the server's stop: the shell and
//            its child are ended with the driver (SIGTERM, and SIGKILL after the grace for one that ignores it), the
//            session says what ended, the AI's next send is told, and a background task the driver reports shows the
//            AI working (never the grey idle) and holds the quiet point.
//   memory   an AI's memory directory (--memory-dir) and the notes in it, the same after its driver restarts and after
//            a new build's server starts over the same store: nexus's own place, and one ais.json names.
//
// In memory only: the store on store::MemFs, the driver and its processes a fake behind Drivers::Host, the time a
// constant the test moves.

#include <errno.h>
#include <signal.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/driver_jobs.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;
std::vector<std::string> lastLog;   // the last rig's log, shown when a check failed

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const Tracked& t, pid_t pid) {
    return std::any_of(t.begin(), t.end(), [&](const ProcRow& r) { return r.pid == pid; });
}

void pure() {
    // The server (50) runs the driver (100, its own group); the harness (101) is in the driver's group; a shell (102)
    // leads a group of its own, running sleep (103); another user's process tree (200) is not the driver's.
    std::vector<ProcRow> table{{100, 50, 100, 1, "node"}, {101, 100, 100, 2, "claude"}, {102, 101, 102, 3, "zsh"},
        {103, 102, 102, 4, "sleep"}, {200, 1, 200, 5, "other"}, {201, 200, 200, 6, "child"}};
    Tracked t = track({}, table, 100);
    CHECK(t.size() == 3 && has(t, 101) && has(t, 102) && has(t, 103) && !has(t, 100) && !has(t, 200));
    // The harness ends; the shell is orphaned to init (ppid 1) and starts another child: still followed.
    table = {{100, 50, 100, 1, "node"}, {102, 1, 102, 3, "zsh"}, {103, 102, 102, 4, "sleep"}, {104, 102, 102, 7, "tail"},
        {200, 1, 200, 5, "other"}};
    t = track(t, table, 100);
    CHECK(t.size() == 3 && has(t, 102) && has(t, 103) && has(t, 104) && !has(t, 101) && !has(t, 200));
    // A pid used again by another process (a new start time) is not the one followed.
    table = {{100, 50, 100, 1, "node"}, {102, 1, 102, 3, "zsh"}, {103, 1, 103, 99, "reused"}};
    t = track(t, table, 100);
    CHECK(t.size() == 1 && has(t, 102));
    // A shell starts in the driver's group and leaves it (setsid) a moment later. A look in that moment sees no job;
    // the next look that sees it lead its group does, and the end then takes it. Kept no job for good, it ran on after
    // the driver (CI, 2026-12-03, drivers_functional_jobs_end; models/DriverEnd.tla Lead).
    Tracked early = track({}, {{100, 50, 100, 1, "node"}, {101, 100, 100, 2, "sh"}}, 100);
    CHECK(early.size() == 1 && !early[0].job);
    early = track(early, {{100, 50, 100, 1, "node"}, {101, 100, 101, 2, "sleep"}}, 100);
    CHECK(early.size() == 1 && early[0].job);
    CHECK((planEnd(early, 100).groups == std::vector<pid_t>{101}));
    // Once a job, a job while it lives: orphaned to init, it is still ended with the driver.
    early = track(early, {{100, 50, 100, 1, "node"}, {101, 1, 101, 2, "sleep"}}, 100);
    CHECK(early.size() == 1 && early[0].job);
    // The plan: the group of each background job the harness started, nothing else of the tree. The harness (101)
    // started two shells (102, 107), each leading its own group. In 102's group: a sleep (103), and an install the AI
    // ran (104, nexus-server), which started the new server (105, a group of its own). 102 also started a daemon that
    // left its group (106, setsid: an ssh ControlMaster, a build server). 107 runs a tail (108).
    const std::vector<ProcRow> tree{{100, 50, 100, 1, "node"}, {101, 100, 100, 2, "claude"}, {102, 101, 102, 3, "zsh"},
        {103, 102, 102, 4, "sleep"}, {104, 102, 102, 5, "nexus-server"}, {105, 104, 105, 6, "nexus-server"},
        {106, 102, 106, 7, "ssh"}, {107, 101, 107, 8, "zsh"}, {108, 107, 107, 9, "tail"}};
    const Tracked full = track({}, tree, 100);
    CHECK(full.size() == 8);
    for (const ProcRow& r : full) CHECK(r.job == (r.pid == 102 || r.pid == 107));
    const EndPlan plan = planEnd(full, 100);
    // 102's group holds the install: its other members one by one; 107's whole group; never 104, 105, 106 or 101.
    CHECK((plan.groups == std::vector<pid_t>{107}));
    CHECK((plan.pids == std::vector<pid_t>{102, 103}));
    CHECK(describeEnded(plan.targets) == "4 processes: zsh (2), sleep, tail");
    // Still running, by pid and start: a reused pid is not the one hit.
    const Tracked left = stillRunning(plan.targets, {{102, 1, 102, 3, "zsh"}, {103, 1, 103, 99, "reused"}});
    CHECK(left.size() == 1 && left[0].pid == 102);
    CHECK(nexusProgram(ProcRow{1, 0, 1, 0, "nexus"}) && !nexusProgram(ProcRow{1, 0, 1, 0, "nexus-sandbox"}));
    CHECK(describeEnded({}).empty());
    CHECK(describeEnded({{1, 0, 1, 0, "zsh"}, {2, 0, 2, 0, "zsh"}, {3, 0, 3, 0, "sleep"}}) ==
          "3 processes: zsh (2), sleep");
    // Work a quiet point waits for: a background task counts like an open turn.
    CHECK(!holdsWork(WorkSeen{}));
    CHECK(holdsWork(WorkSeen{false, false, 1, false}));
    CHECK(holdsWork(WorkSeen{true, false, 0, false}));
    CHECK(holdsWork(WorkSeen{false, true, 0, false}));
    CHECK(holdsWork(WorkSeen{false, false, 0, true}));
}

constexpr Millis kNow = 5000;
constexpr Millis kFar = 1000000000;
constexpr Millis kGrace = 1000;
constexpr pid_t kDriver = 100;
constexpr std::uint64_t kWall = 1796440320000;     // 2026-12-05T03:12:00Z, the wall clock every rig reads
const std::string kAt = "2026-12-05T03:12:00Z";

// The driver and every process it starts, in memory. Closing the driver's input ends it and its harness (the
// harness's group goes with the driver), and orphans its shells; signals end what they reach, but a process that
// ignores SIGTERM ends only by SIGKILL.
class FakeHost : public Drivers::Host {
public:
    struct Proc {
        pid_t ppid = 0;
        pid_t pgid = 0;
        std::uint64_t start = 0;
        std::string name;
        bool ignoresTerm = false;
        bool immortal = false;      // no signal ends it
    };
    std::map<pid_t, Proc> procs;
    bool alive = false;
    bool inOpen = true;
    std::string out;
    std::vector<std::string> signals;   // "group 102 15", "pid 103 9"

    std::vector<std::vector<std::string>> started;   // each driver's command line, in order

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* outFd, std::string*) override {
        *in = 10;
        *outFd = 11;
        alive = true;
        inOpen = true;
        started.push_back(argv);
        procs[kDriver] = Proc{50, kDriver, 1, "node"};
        return kDriver;
    }
    std::string written;    // every byte written to the drivers, in order
    ssize_t write(int fd, const char* data, std::size_t size, int* err) override {
        if (fd != 10 || !alive || !inOpen) {
            *err = EPIPE;
            return -1;
        }
        if (!swallow) written.append(data, size);
        *err = 0;
        return static_cast<ssize_t>(size);
    }
    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        if (fd != 11) {
            *err = EBADF;
            return -1;
        }
        if (!out.empty()) {
            const std::size_t n = std::min(size, out.size());
            std::memcpy(data, out.data(), n);
            out.erase(0, n);
            *err = 0;
            return static_cast<ssize_t>(n);
        }
        if (alive) {
            *err = EAGAIN;
            return -1;
        }
        *err = 0;
        return 0;
    }
    void close(int fd) override {
        if (fd != 10 || !inOpen) return;
        inOpen = false;
        // The driver quits: it and its group end; every process it started elsewhere is orphaned to init.
        endDriver();
    }
    void endDriver() {
        alive = false;
        for (auto it = procs.begin(); it != procs.end();) it = it->second.pgid == kDriver ? procs.erase(it) : std::next(it);
        for (auto& [pid, p] : procs)
            if (!procs.contains(p.ppid)) p.ppid = 1;
    }
    void signal(pid_t pid, int sig) {
        auto it = procs.find(pid);
        if (it == procs.end() || it->second.immortal || (sig == SIGTERM && it->second.ignoresTerm)) return;
        procs.erase(it);
    }
    void killGroup(pid_t pg, int sig) override {
        signals.push_back("group " + std::to_string(pg) + " " + std::to_string(sig));
        if (pg == kDriver) {
            endDriver();
            return;
        }
        std::vector<pid_t> members;
        for (const auto& [pid, p] : procs) if (p.pgid == pg) members.push_back(pid);
        for (pid_t pid : members) signal(pid, sig);
    }
    void killOne(pid_t pid, int sig) override {
        signals.push_back("pid " + std::to_string(pid) + " " + std::to_string(sig));
        if (pid == kDriver) {
            endDriver();
            return;
        }
        signal(pid, sig);
    }
    bool exited(pid_t) override { return !alive; }
    std::string reap(pid_t) override {
        procs.erase(kDriver);
        return "exited with status 0";
    }
    bool blind = false;     // the process table cannot be read (no rows)
    bool swallow = false;   // what is written is lost on its way (a crash between the store's commit and the pipe)
    std::vector<ProcRow> processes() override {
        if (blind) return {};
        std::vector<ProcRow> rows;
        for (const auto& [pid, p] : procs) rows.push_back(ProcRow{pid, p.ppid, p.pgid, p.start, p.name});
        return rows;
    }
    // Every process the driver started, gone.
    bool onlyOthers() const {
        return std::all_of(procs.begin(), procs.end(), [](const auto& p) { return p.second.name == "other"; });
    }
};

struct Rig {
    store::MemFs ownFs;
    store::MemFs& fs;
    FakeHost host;
    DurableStore store;
    std::vector<std::string> logged;
    std::unique_ptr<Drivers> drivers;
    std::unique_ptr<sync::Hub> hub;
    sync::SessionId id = 0;
    Millis now = kNow;
    std::uint64_t num = 1;

    // Over `shared` (a server started again over the store another left), else a store of its own; `memory`: the AI's
    // "memory" in ais.json, none when empty; `home`: the home directory.
    explicit Rig(store::MemFs* shared = nullptr, std::string memory = {}, std::string home = "/home",
                 std::uint64_t firstAction = 1)
        : fs(shared != nullptr ? *shared : ownFs), num(firstAction) {
        std::string why;
        CHECK(store.open(fs, "/store", &why));
        Drivers::Options o;
        o.table = "/drivers";
        o.home = home;
        o.timing = Timing{kFar, kFar, kFar, kGrace};
        o.clock = [this] { return now; };
        o.wall = [] { return kWall; };
        o.machine = "box";
        o.host = &host;
        o.readTable = [](std::string* text, std::string*) {
            *text = "driver claude /fake/driver\nai ada claude /work\n";
            return true;
        };
        o.quiet = true;
        o.logged = [this](const std::string& line) {
            logged.push_back(line);
            lastLog = logged;
        };
        drivers = std::make_unique<Drivers>(store, std::move(o));
        hub = std::make_unique<sync::Hub>(store, sync::Limits{}, drivers.get());
        drivers->attach(*hub);
        accounts::Registry reg;
        // On an account, as every AI is now (a session on none is given no --memory-dir: Drivers::resolve).
        reg.accounts.push_back(accounts::Account{"claude-main", "claude"});
        reg.ais.push_back(accounts::AI{"ada", {"claude-main"}, "claude-main"});
        reg.ais.back().memory = memory;
        hub->useAccounts(reg, nullptr);
        CHECK(drivers->start(now));
        sync::Action ensure;
        ensure.num = num++;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(hub->apply(ensure, &why, "window"));
        serve();
        const std::vector<sync::SessionId> ids = store.ids();
        CHECK(ids.size() == 1);
        if (!ids.empty()) id = ids[0];
    }
    void serve() {
        bool changed = false;
        CHECK(drivers->serve(now, &changed));
    }
    void send(const std::string& text) {
        std::string why;
        sync::Action a;
        a.num = num++;
        a.kind = sync::ActionKind::Send;
        a.session = id;
        a.text = text;
        CHECK(hub->apply(a, &why, "window"));
        serve();
    }
    void driverSays(const driver::DriverMessage& m) {
        host.out += driver::encode(m).line;
        serve();
    }
    std::vector<std::string> notices() const {
        std::vector<std::string> out;
        if (const sync::StoredSession* s = store.find(id))
            for (const auto& e : s->transcript)
                if (e->kind == nexus::EntryKind::Notice) out.push_back(e->text);
        return out;
    }
};

bool contains(const std::vector<std::string>& lines, const std::string& part) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(part) != std::string::npos; });
}

void endsEverythingItStarted() {
    Rig g;
    g.send("watch the profile");
    CHECK(g.drivers->pid(g.id) == kDriver);
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
    const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
    CHECK(turn != 0);
    // The harness (in the driver's group) starts a background shell in a group of its own, which runs a waiter that
    // ignores SIGTERM; the driver reports it (a monitor, a background shell) and ends the turn.
    g.host.procs[101] = FakeHost::Proc{kDriver, kDriver, 2, "claude"};
    g.host.procs[102] = FakeHost::Proc{101, 102, 3, "zsh"};
    g.host.procs[103] = FakeHost::Proc{102, 102, 4, "sleep", true};
    g.host.procs[200] = FakeHost::Proc{1, 200, 5, "other"};
    g.driverSays(driver::ChildAgents{1});
    g.driverSays(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
    // Waiting on its background work: the AI shows working (the glowing pip, never grey), and a quiet point waits.
    CHECK(g.drivers->supervisor(g.id)->state().openTurn == 0);
    CHECK(g.drivers->supervisor(g.id)->activity() == sync::Activity::Working);
    CHECK(g.drivers->busy());
    // The tree is looked at (kJobRefreshMs), then the harness is replaced: the shell is orphaned and keeps running.
    g.now += kJobRefreshMs;
    g.serve();
    g.host.procs.erase(101);
    g.host.procs[102].ppid = 1;
    g.now += kJobRefreshMs;
    g.serve();
    // The server stops (a restart, an install): the driver's input closed, the driver quits.
    CHECK(g.drivers->shutdown(g.now));
    for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
    CHECK(g.drivers->pid(g.id) == -1);
    // SIGTERM ended the shell; the waiter that ignores it runs until the grace has passed, then SIGKILL.
    CHECK(!g.host.procs.contains(102) && g.host.procs.contains(103));
    CHECK(g.drivers->alive());   // the server waits for the sweep before it exits
    g.now += kGrace;
    g.serve();
    // After the SIGKILL, one more read: the evidence that the waiter is gone.
    CHECK(g.drivers->alive());
    g.now += kKillLookMs;
    g.serve();
    CHECK(!g.drivers->alive());
    CHECK(g.host.onlyOthers());
    CHECK(g.host.procs.contains(200));   // never another tree's
    CHECK(contains(g.host.signals, "group 102 15") && contains(g.host.signals, "group 102 9"));
    CHECK(!contains(g.host.signals, "group 200") && !contains(g.host.signals, "pid 200"));
    // One line in the log for the driver, naming what ended; nothing in the session (AGENTS.md "The server writes
    // nothing of its own into a conversation"): red with the old notice planted back in Drivers::endTree.
    CHECK(contains(g.logged, "driver 100 ended: 2 processes: sleep, zsh of its background jobs ended with it"));
    CHECK(contains(g.logged, "1 process: sleep still running after the grace: SIGKILL"));
    CHECK(!contains(g.notices(), "background work") && !contains(g.notices(), "sleep, zsh"));
    // The AI's next send is told, once: each job by name and pid, "ended" only on a read that showed it gone (the
    // shell at the grace's read, the waiter at the read after its SIGKILL), and the background task its harness
    // reported, of which the driver's end is the only observation: unknown.
    CHECK((g.drivers->supervisor(g.id)->endedWork() == std::vector<std::string>{
        "zsh (pid 102): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt,
        "sleep (pid 103): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt,
        "1 unnamed sub-agent or task of your harness: nexus ended its driver at " + kAt + "; outcome unknown"}));
}

// An install the AI ran from its shell, and the server it started, outlive the driver's end; so does a daemon that
// left the shell's group. The shell and its other members end (cold review of #632, 2026-12-02: an AI's own
// `install --interrupt` was killed with its driver, leaving the handover lock behind).
void sparesNexusAndDaemons() {
    Rig g;
    g.send("upgrade nexus");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
    g.host.procs[101] = FakeHost::Proc{kDriver, kDriver, 2, "claude"};
    g.host.procs[102] = FakeHost::Proc{101, 102, 3, "zsh"};
    g.host.procs[103] = FakeHost::Proc{102, 102, 4, "sleep"};
    g.host.procs[104] = FakeHost::Proc{102, 102, 5, "nexus-server"};
    g.host.procs[105] = FakeHost::Proc{104, 105, 6, "nexus-server"};
    g.host.procs[106] = FakeHost::Proc{102, 106, 7, "ssh"};
    g.now += kJobRefreshMs;
    g.serve();
    CHECK(g.drivers->shutdown(g.now));
    for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
    g.now += kGrace;
    g.serve();
    CHECK(!g.drivers->alive());
    CHECK(!g.host.procs.contains(102) && !g.host.procs.contains(103));
    CHECK(g.host.procs.contains(104) && g.host.procs.contains(105) && g.host.procs.contains(106));
    CHECK(!contains(g.host.signals, "group 102") && contains(g.host.signals, "pid 102 15"));
    for (const char* spared : {"104", "105", "106"}) CHECK(!contains(g.host.signals, std::string(" ") + spared + " "));
}

void anIdleDriverWithNoJobsSaysSo() {
    Rig g;
    g.send("hello");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
    const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
    g.driverSays(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
    // Nothing in the background: grey idle, and quiet.
    CHECK(g.drivers->supervisor(g.id)->activity() == sync::Activity::Idle);
    CHECK(!g.drivers->busy());
    CHECK(g.drivers->shutdown(g.now));
    for (int i = 0; i < 4 && g.drivers->alive(); ++i) g.serve();
    CHECK(!g.drivers->alive());
    CHECK(contains(g.logged, "driver 100 ended: no background job it started was still running"));
    CHECK(g.notices().empty() || !contains(g.notices(), "nexus ended the background work"));
}

std::string memoryDirOf(const std::vector<std::string>& argv) {
    for (std::size_t i = 0; i + 1 < argv.size(); ++i)
        if (argv[i] == "--memory-dir") return argv[i + 1];
    return {};
}

// One turn of a started driver, to its end: the hello, the credential, the done.
void oneTurn(Rig& g, const std::string& prompt) {
    g.send(prompt);
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
    const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
    CHECK(turn != 0);
    g.driverSays(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
}

std::string readAll(const std::string& path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// An AI's memory (and the notes in it) is one directory, named to every driver by --memory-dir: the same after its
// driver restarts and after a new build's server starts over the same store, so what the AI wrote before is what it
// reads after (docs/continuity.md, "Memory"). For nexus's own place and for one ais.json names. In this test's working
// directory only.
void memoryIsTheSameAcrossRestarts() {
    namespace fs = std::filesystem;
    const std::string home = (fs::current_path() / "memory-home").string();
    for (const std::string& given : {std::string(), home + "/kept-memory"}) {
        fs::remove_all(home);
        fs::create_directories(home);
        if (!given.empty()) fs::create_directories(given);
        store::MemFs shared;
        std::string before, restarted, swapped;
        std::uint64_t next = 1;
        {
            Rig g(&shared, given, home);
            oneTurn(g, "remember this");
            before = memoryDirOf(g.host.started.back());
            CHECK(before == (given.empty() ? home + "/.nexus/server/ais/ada/memory" : given));
            fs::create_directories(before);
            std::ofstream(before + "/MEMORY.md") << "- ada's note: the profile ends at 16:40:30 UTC\n";
            // The driver ends (a restart: a crash, a retirement, an account's renewal); the next prompt starts another.
            g.host.endDriver();
            g.serve();
            CHECK(g.drivers->pid(g.id) == -1);
            oneTurn(g, "go on");
            CHECK(g.host.started.size() == 2);
            restarted = memoryDirOf(g.host.started.back());
            next = g.num;
        }
        {
            // A new build's server over the same store (an install, a swap whose old driver retired).
            Rig g(&shared, given, home, next);
            oneTurn(g, "after the new build");
            swapped = memoryDirOf(g.host.started.back());
        }
        CHECK(!before.empty() && before == restarted && restarted == swapped);
        CHECK(readAll(swapped + "/MEMORY.md") == "- ada's note: the profile ends at 16:40:30 UTC\n");
    }
    fs::remove_all(home);
}

// The lines of the prompt the drivers were written, from `from` on: each send's prompt is in the protocol's JSON, so the
// test reads the text it carries.
std::string writtenSince(const Rig& g, std::size_t from) { return g.host.written.substr(from); }

std::size_t count(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
    return n;
}

void dump(const char* what, const std::vector<std::string>& lines) {
    std::fprintf(stderr, "%s:\n", what);
    for (const auto& l : lines) std::fprintf(stderr, "  [%s]\n", l.c_str());
}

// Every turn the drivers have open, done, until the session is idle (the prompt to go on that a stop with work
// running owes comes first, then what was sent).
void finishAll(Rig& g) {
    for (int i = 0; i < 6; ++i) {
        const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
        if (turn == 0) return;
        g.driverSays(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
    }
}

// One turn with a background shell (102, a group of its own) running a waiter (103): "sleep", or "stubborn", which no
// signal ends.
void oneTurnWithShell(Rig& g, bool immortal) {
    g.send("start the shell");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
    g.host.procs[101] = FakeHost::Proc{kDriver, kDriver, 2, "claude"};
    g.host.procs[102] = FakeHost::Proc{101, 102, 3, "zsh"};
    g.host.procs[103] = FakeHost::Proc{102, 102, 4, immortal ? "stubborn" : "sleep", false, immortal};
    g.host.procs[200] = FakeHost::Proc{1, 200, 5, "other"};    // another tree's: a read is never empty but on failure
    finishAll(g);
    g.now += kJobRefreshMs;
    g.serve();
}

// A planned restart (docs/coming-back.md "What became of your previous driver's background work"; Stella, 2026-12-04,
// rough edges re-de245ee5 and re-2df00a28). The driver ran a background shell with a child (nexus ends both), a tail
// that finished on its own before the end, a JVM batch that left its shell's group (nexus leaves it running: unknown),
// and a sub-agent its harness named. The server stops cleanly; the facts are in the store. The server starts again:
// the AI's first prompt opens with them, once, each ended by nexus at its time, finished, or unknown, and says nothing
// was started again; the store then holds none. A second restart says nothing of them.
void aRestartTellsWhatEndedOnce() {
    store::MemFs shared;
    std::uint64_t next = 1;
    {
        Rig g(&shared);
        g.send("run the batch");
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
        g.host.procs[101] = FakeHost::Proc{kDriver, kDriver, 2, "claude"};
        g.host.procs[102] = FakeHost::Proc{101, 102, 3, "zsh"};
        g.host.procs[103] = FakeHost::Proc{102, 102, 4, "sleep"};
        g.host.procs[106] = FakeHost::Proc{102, 106, 5, "java"};
        g.host.procs[107] = FakeHost::Proc{101, 107, 6, "tail"};
        g.driverSays(driver::ChildAgents{1, {"review the PR"}});
        const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
        g.driverSays(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
        g.now += kJobRefreshMs;
        g.serve();
        g.host.procs.erase(107);    // the tail finishes on its own
        CHECK(g.drivers->shutdown(g.now));
        for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
        g.now += kGrace;
        g.serve();
        CHECK(!g.drivers->alive());
        CHECK(g.host.procs.contains(106));     // the JVM batch runs on
        const sync::StoredSession* s = g.store.find(g.id);
        CHECK(s != nullptr);
        if (s != nullptr) {
            CHECK(!s->driver.driverLive);
            dump("ended work kept", s->driver.endedWork);
            CHECK((s->driver.endedWork == std::vector<std::string>{
                "zsh (pid 102): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt,
                "sleep (pid 103): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt,
                "tail (pid 107): finished on its own before " + kAt,
                "java (pid 106): unknown: still running at " + kAt + ", left running by nexus (it left its job's group, "
                "or is nexus's own); check it before starting it again",
                "sub-agent or task \"review the PR\" of your harness: nexus ended its driver at " + kAt +
                "; outcome unknown"}));
            CHECK(s->driver.endedWorkId != 0 && s->driver.endedWorkTurn == 0 && s->driver.endedWorkRepeat == 0);
            // Nothing of it in the person's transcript.
            CHECK(!contains(g.notices(), "nexus asked it") && !contains(g.notices(), "java"));
        }
        next = g.num;
    }
    {
        Rig g(&shared, {}, "/home", next);
        const std::size_t from = g.host.written.size();
        g.send("what now?");
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
        const std::string sent = writtenSince(g, from);
        // Once, ahead of the prompt, every fact as it was kept; reading it starts nothing.
        CHECK(count(sent, "what became of your previous driver's background work") == 1);
        CHECK(contains({sent}, "nexus started none of it again for you, and reading this starts nothing"));
        CHECK(contains({sent}, "sleep (pid 103): ended: nexus asked it to stop at " + kAt));
        CHECK(contains({sent}, "tail (pid 107): finished on its own before " + kAt));
        CHECK(contains({sent}, "java (pid 106): unknown: still running at " + kAt));
        CHECK(contains({sent}, "\\\"review the PR\\\" of your harness: nexus ended its driver at " + kAt));
        CHECK(!contains({sent}, "possibly repeated"));
        CHECK(sent.find("what became of your previous driver") < sent.find("Please continue"));
        CHECK(!contains({sent}, "have ended") && !contains({sent}, "may be gone"));
        CHECK(g.host.started.size() == 1);    // the one driver for the prompt: nothing else was started
        // Written, not yet confirmed: still in the store, with the turn that carried it.
        const sync::StoredSession* s = g.store.find(g.id);
        CHECK(s != nullptr && s->driver.endedWork.size() == 5 && s->driver.endedWorkTurn != 0);
        // The stop found a sub-agent at work, so the first turn is the prompt to go on, and the block opens it; then
        // "what now?" goes, and neither it nor a later ordinary prompt says it again.
        finishAll(g);
        s = g.store.find(g.id);
        CHECK(s != nullptr && s->driver.endedWork.empty() && s->driver.endedWorkTurn == 0);   // confirmed: gone
        CHECK(count(writtenSince(g, from), "what became of your previous driver") == 1);
        CHECK(contains({writtenSince(g, from)}, "what now?"));
        const std::size_t later = g.host.written.size();
        g.send("and then?");
        CHECK(!contains({writtenSince(g, later)}, "what became of your previous driver"));
        CHECK(contains({writtenSince(g, later)}, "and then?"));
        finishAll(g);
        CHECK(g.drivers->shutdown(g.now));
        for (int i = 0; i < 4 && g.drivers->alive(); ++i) g.serve();
        CHECK(!g.drivers->alive());
        next = g.num;
    }
    {
        // A second restart: nothing ran in the background, and nothing is said of the first's.
        Rig g(&shared, {}, "/home", next);
        const std::size_t from = g.host.written.size();
        g.send("still there?");
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
        const std::string sent = writtenSince(g, from);
        if (!contains({sent}, "still there?")) dump("third server wrote", {sent, g.logged.empty() ? "" : g.logged.back()});
        CHECK(contains({sent}, "still there?"));
        CHECK(!contains({sent}, "what became of your previous driver") && !contains({sent}, "java"));
    }
}

// A crash, a kill or a failed swap: the server ended without seeing its driver end, so it has no evidence of how the
// driver's work ended. The next server says so, plainly, as unknown, once, and never that it ended.
void aCrashSaysUnknownOnce() {
    store::MemFs shared;
    std::uint64_t next = 1;
    {
        Rig g(&shared);
        oneTurn(g, "start the build");
        const sync::StoredSession* s = g.store.find(g.id);
        CHECK(s != nullptr && s->driver.driverLive);    // durable while the driver lives
        next = g.num;
        // The rig ends here with its driver alive, as a crash ends a server: no step of the store is taken after.
    }
    {
        Rig g(&shared, {}, "/home", next);
        const std::size_t from = g.host.written.size();
        g.send("back?");
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
        const std::string sent = writtenSince(g, from);
        CHECK(count(sent, "what became of your previous driver's background work") == 1);
        CHECK(contains({sent}, "your previous driver, and the background programs and sub-agents it ran: unknown. nexus "
                               "did not see that driver end"));
        CHECK(!contains({sent}, "ended by nexus") && !contains({sent}, "have ended"));
        finishAll(g);
        const std::size_t later = g.host.written.size();
        g.send("and now?");
        CHECK(!contains({writtenSince(g, later)}, "what became of your previous driver"));
        CHECK(contains({writtenSince(g, later)}, "and now?"));
    }
}

// "Ended" only on fresh evidence (Stella's review of #1015): a target that outlives both its SIGTERM and its SIGKILL
// stays unknown, said with what nexus did; a read of the process table that fails is no evidence and changes nothing.
void endedOnlyOnEvidence() {
    {
        Rig g;
        oneTurnWithShell(g, /*immortal=*/true);
        CHECK(g.drivers->shutdown(g.now));
        for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
        // Asked, not yet seen: unknown.
        CHECK(contains(g.drivers->supervisor(g.id)->endedWork(),
                       "stubborn (pid 103): nexus asked it to stop at " + kAt + " (SIGTERM); outcome unknown"));
        g.now += kGrace;
        g.serve();      // the first read: the shell gone, the waiter alive: SIGKILL
        g.now += kKillLookMs;
        g.serve();      // the second read: still alive
        CHECK(g.host.procs.contains(103));
        const auto& ended = g.drivers->supervisor(g.id)->endedWork();
        dump("after both reads", ended);
        CHECK(contains(ended, "zsh (pid 102): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt));
        CHECK(contains(ended, "stubborn (pid 103): unknown: still running at " + kAt + ", after nexus asked it to stop "
                              "at " + kAt + " and then killed it (SIGKILL)"));
        CHECK(!contains(ended, "stubborn (pid 103): ended"));
    }
    {
        Rig g;
        oneTurnWithShell(g, /*immortal=*/false);
        CHECK(g.drivers->shutdown(g.now));
        for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
        g.host.blind = true;     // the read at the grace fails
        g.now += kGrace;
        g.serve();
        const auto& ended = g.drivers->supervisor(g.id)->endedWork();
        CHECK(contains(ended, "zsh (pid 102): nexus asked it to stop at " + kAt + " (SIGTERM); outcome unknown"));
        CHECK(!contains(ended, ": ended:"));
        CHECK(contains(g.logged, "the process table could not be read; their outcome is unknown"));
    }
}

// A crash before the sweep's read: the next server says what nexus did, and that the outcome is unknown.
void aCrashBeforeTheSweepSaysUnknown() {
    store::MemFs shared;
    std::uint64_t next = 1;
    {
        Rig g(&shared);
        oneTurnWithShell(g, /*immortal=*/false);
        CHECK(g.drivers->shutdown(g.now));
        for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
        next = g.num;
        // The server ends here, before the grace: no read, no step of the store after it.
    }
    Rig g(&shared, {}, "/home", next);
    const std::size_t from = g.host.written.size();
    g.send("back");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    const std::string sent = writtenSince(g, from);
    CHECK(contains({sent}, "zsh (pid 102): nexus asked it to stop at " + kAt + " (SIGTERM); outcome unknown"));
    CHECK(!contains({sent}, ": ended:"));
}

// A crash between the store's commit of the send that carries the notice and its write to the pipe (Stella's review
// of #1015): the notice stays in the store until the driver confirms its turn, so the next server sends the original
// named lines again, labelled possibly repeated; meanwhile nexus_own list shows them.
void aCrashBetweenCommitAndPipeLosesNothing() {
    store::MemFs shared;
    std::uint64_t next = 1;
    std::string line;
    {
        Rig g(&shared);
        oneTurnWithShell(g, /*immortal=*/false);
        // The driver exits by itself; nexus ends its shell, and the grace's read sees it gone.
        g.host.endDriver();
        for (int i = 0; i < 8 && g.drivers->pid(g.id) != -1; ++i) {
            g.now += 10;
            g.serve();
        }
        CHECK(g.drivers->pid(g.id) == -1);
        g.now += kGrace;
        g.serve();
        const std::vector<std::string> owed = g.drivers->supervisor(g.id)->endedWork();
        dump("owed before the crash", owed);
        CHECK(owed.size() == 2);
        if (!owed.empty()) line = owed.front();
        CHECK(line == "zsh (pid 102): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt);
        // The next prompt: its step is committed, and then the bytes are lost on their way to the driver.
        g.send("and now?");
        g.host.swallow = true;
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        const sync::StoredSession* s = g.store.find(g.id);
        CHECK(s != nullptr && s->driver.endedWork == owed && s->driver.endedWorkTurn != 0);
        // Readable meanwhile.
        std::string why;
        sync::Hub::LedgerAsk ask;
        ask.action = "list";
        const std::string list = g.hub->ledgerAsk(g.id, ask, why);
        CHECK(contains({list}, "not yet confirmed received") && contains({list}, line));
        next = g.num;
        // The server crashes here.
    }
    Rig g(&shared, {}, "/home", next);
    const std::size_t from = g.host.written.size();
    g.send("still there?");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    const std::string sent = writtenSince(g, from);
    dump("sent after the crash", {sent});
    CHECK(contains({sent}, line));
    CHECK(contains({sent}, "possibly repeated (nexus restarted before it was confirmed)"));
    finishAll(g);
    const sync::StoredSession* s = g.store.find(g.id);
    CHECK(s != nullptr && s->driver.endedWork.empty());
}

// Newer evidence while a notice is in flight (Stella's review of #1015 at 4fab5a91): the notice "asked; outcome
// unknown" is written to a driver's turn, then the grace's read shows the process gone. The evidence is kept in the
// store in the sweep's own step, apart from the notice; a restart before the turn is confirmed loses nothing: nexus_own
// list shows the better evidence, and the next driver gets it once, over the line it supersedes, marked as an update.
void newerEvidenceSurvivesARestart() {
    store::MemFs shared;
    std::uint64_t next = 1;
    const std::string asked = "zsh (pid 102): nexus asked it to stop at " + kAt + " (SIGTERM); outcome unknown";
    const std::string ended = "zsh (pid 102): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt;
    {
        Rig g(&shared);
        oneTurnWithShell(g, /*immortal=*/false);
        g.host.endDriver();     // the driver exits by itself: nexus asks its shell to stop
        for (int i = 0; i < 8 && g.drivers->pid(g.id) != -1; ++i) {
            g.now += 10;
            g.serve();
        }
        CHECK(contains(g.drivers->supervisor(g.id)->endedWork(), asked));
        // The next prompt carries the notice, before the grace's read.
        g.send("go on");
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        CHECK(contains({g.host.written}, asked));
        const sync::StoredSession* s = g.store.find(g.id);
        CHECK(s != nullptr && s->driver.endedWorkTurn != 0);
        // The grace's read: gone. Kept in the store now, beside the notice in flight.
        g.now += kGrace;
        g.serve();
        s = g.store.find(g.id);
        CHECK(s != nullptr && s->driver.endedWorkTurn != 0 && contains(s->driver.endedWork, asked));
        CHECK(s != nullptr && contains(s->driver.endedWorkLater, ended));
        next = g.num;
        // The server ends here, before the driver confirms the turn.
    }
    Rig g(&shared, {}, "/home", next);
    std::string why;
    sync::Hub::LedgerAsk ask;
    ask.action = "list";
    const std::string list = g.hub->ledgerAsk(g.id, ask, why);
    CHECK(contains({list}, ended + std::string(sync::kEndedWorkUpdate)));
    CHECK(!contains({list}, asked));
    const std::size_t from = g.host.written.size();
    g.send("back");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    const std::string sent = writtenSince(g, from);
    dump("sent after the restart", {sent});
    CHECK(count(sent, "zsh (pid 102)") == 1);
    CHECK(contains({sent}, ended + std::string(sync::kEndedWorkUpdate)));
    CHECK(contains({sent}, "possibly repeated (nexus restarted before it was confirmed)"));
    finishAll(g);
    const sync::StoredSession* s = g.store.find(g.id);
    CHECK(s != nullptr && s->driver.endedWork.empty() && s->driver.endedWorkLater.empty());
}

// The same evidence when the turn is confirmed first: it is the next notice, marked as an update, once.
void newerEvidenceAfterConfirmationIsTheNextNotice() {
    Rig g;
    oneTurnWithShell(g, /*immortal=*/false);
    g.host.endDriver();
    for (int i = 0; i < 8 && g.drivers->pid(g.id) != -1; ++i) {
        g.now += 10;
        g.serve();
    }
    g.send("go on");
    g.driverSays(driver::Hello{1, "claude", {"limit"}});
    g.now += kGrace;
    g.serve();
    finishAll(g);       // confirmed: the update becomes the next notice
    const std::string ended = "zsh (pid 102): ended: nexus asked it to stop at " + kAt + ", and it was gone at " + kAt;
    CHECK(contains(g.drivers->supervisor(g.id)->endedWork(), ended + std::string(sync::kEndedWorkUpdate)));
    const std::size_t from = g.host.written.size();
    g.send("and?");
    const std::string sent = writtenSince(g, from);
    CHECK(count(sent, "zsh (pid 102)") == 1 && !contains({sent}, "possibly repeated"));
    finishAll(g);
    CHECK(g.drivers->supervisor(g.id)->endedWork().empty());
}

}  // namespace

// nexus_own list shows a notice of ended work not yet confirmed by its id, ended-work-<N>, and nexus_own release takes
// that id (Emma, 2026-12-08, rough edge 25: release refused it, "the schema accepts only own-<n>"). The release clears
// it as a confirmation does, through the session's supervisor, and its answer carries every line it cleared, so the AI
// has each (models/EndedWork.tla Release, ClearedWasReceived). An id with no such notice is refused in words and
// clears nothing.
void aReleaseByTheListedIdClearsTheNotice() {
    store::MemFs shared;
    std::uint64_t next = 1;
    {
        Rig g(&shared);
        g.send("run the batch");
        g.driverSays(driver::Hello{1, "claude", {"limit"}});
        g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
        g.host.procs[101] = FakeHost::Proc{kDriver, kDriver, 2, "claude"};
        g.host.procs[102] = FakeHost::Proc{101, 102, 3, "zsh"};
        const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
        g.driverSays(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
        g.now += kJobRefreshMs;
        g.serve();
        CHECK(g.drivers->shutdown(g.now));
        for (int i = 0; i < 4 && g.drivers->alive() && !g.host.inOpen; ++i) g.serve();
        g.now += kGrace;
        g.serve();
        next = g.num;
    }
    Rig g(&shared, {}, "/home", next);
    g.send("what now?");
    g.driverSays(driver::Hello{1, "claude", {"limit", "native-bus"}});
    g.driverSays(driver::Credential{driver::Billing::Subscription, "max"});
    const sync::StoredSession* s = g.store.find(g.id);
    CHECK(s != nullptr && !s->driver.endedWork.empty() && s->driver.endedWorkTurn != 0);
    if (s == nullptr || s->driver.endedWork.empty()) return;
    const std::string id = "ended-work-" + std::to_string(s->driver.endedWorkId);
    const std::vector<std::string> lines = s->driver.endedWork;
    const std::uint64_t turn = g.drivers->supervisor(g.id)->state().openTurn;
    // An id with no notice: refused, and the notice stays.
    std::size_t from = g.host.written.size();
    driver::LedgerQuery wrong{};
    wrong.turn = turn;
    wrong.nonce = "000000000000000000000000000000a1";
    wrong.action = "release";
    wrong.id = "ended-work-999999";
    g.driverSays(wrong);
    CHECK(contains({writtenSince(g, from)}, "No notice ended-work-999999 of yours waits"));
    s = g.store.find(g.id);
    CHECK(s != nullptr && s->driver.endedWork == lines);
    // The id list printed: released, its lines in the answer, and gone from the store.
    from = g.host.written.size();
    driver::LedgerQuery rel{};
    rel.turn = turn;
    rel.nonce = "000000000000000000000000000000a2";
    rel.action = "release";
    rel.id = id;
    g.driverSays(rel);
    const std::string answer = writtenSince(g, from);
    CHECK(contains({answer}, "Released " + id + ", conversation " + std::to_string(g.id)));
    CHECK(contains({answer}, "zsh (pid 102)"));
    s = g.store.find(g.id);
    CHECK(s != nullptr && s->driver.endedWork.empty() && s->driver.endedWorkId == 0 && s->driver.endedWorkTurn == 0);
    // Released twice: nothing waits under that id any more.
    from = g.host.written.size();
    rel.nonce = "000000000000000000000000000000a3";
    g.driverSays(rel);
    CHECK(contains({writtenSince(g, from)}, "No notice " + id + " of yours waits"));
    finishAll(g);
}

int main() {
    pure();
    endsEverythingItStarted();
    sparesNexusAndDaemons();
    anIdleDriverWithNoJobsSaysSo();
    memoryIsTheSameAcrossRestarts();
    aRestartTellsWhatEndedOnce();
    aCrashSaysUnknownOnce();
    endedOnlyOnEvidence();
    aCrashBeforeTheSweepSaysUnknown();
    aCrashBetweenCommitAndPipeLosesNothing();
    newerEvidenceSurvivesARestart();
    newerEvidenceAfterConfirmationIsTheNextNotice();
    aReleaseByTheListedIdClearsTheNotice();
    if (failures != 0) {
        for (const std::string& l : lastLog) std::fprintf(stderr, "log: %s\n", l.c_str());
        std::fprintf(stderr, "driver_jobs_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_jobs_test: every process a driver started ends with it; background work shows and holds\n");
    return 0;
}
