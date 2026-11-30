// handover_walk: a seeded random walk of the real handover engine (src/server/handover.cpp) over real placed builds
// (`Builds`) and real POSIX files and OS locks (`PosixFs`), written as a trace for models/handover/HandoverTrace.tla.
//
// Two actors (a1, a2), each on its own thread with its own PosixFs and Handover instance, run `to(<build>)` and
// `resume()` against a real `<work>/builds` and `<work>/handover` directory. Every step parks at Options::hook (and on
// a busy lock retry) so the walk controls the interleaving, injects actor deaths (SIGKILL: unwinding closes the locked
// directory descriptor so the OS releases the flock) and machine crashes (all actors killed, simulated server down),
// and toggles open AI turns and drain deadlines on the simulated server. All read-only placed build folders under
// `<work>` are made writable and removed unconditionally before exit.
//
// With --agent a launchd agent whose job is `supervise` runs the server (server/launch_agent.h): a1's and a2's starts
// only kick it (StartReply::Delegated), and a third actor, `sup`, the agent's supervisor, runs `resume()` whenever the
// handover lock is free and `handover/state` is left or no server runs (Handover.tla Sup, SupStart), forking the server
// itself.
//
// Usage: handover_walk <seed> <steps> [--fault <no-lock|no-sync|in-memory-only|overwrite-prev|no-rollback|stop-cuts|
//                                               allow-untested|serve-broken|cut-at-deadline|agents-ignored|
//                                               defer-stops|hold-lock-start|stop-marks|
//                                               swap-to-older|swap-drops|swap-resends|swap-as-person>]
//                     [--agent] <out.tla>
//
// From seed 20 (and under the swap faults) builds 1 and 2 take a swap and 3 does not: a server of 1 or 2 is asked to
// swap, and the simulated server carries it out, gives it up, or crashes in the target (Handover.tla SrvSwap).

#include "server/builds.h"
#include "server/handover.h"
#include "server/supervise_state.h"
#include "server/swap.h"
#include "store/fs.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace nexus::server;
using namespace nexus::server::handover;

namespace {

struct Killed {};

constexpr int kLegacyBuild = 9;

std::uint64_t gRng = 0;
std::uint64_t nextRng() {
    std::uint64_t z = (gRng += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}
std::uint64_t below(std::uint64_t n) {
    return n == 0 ? 0 : nextRng() % n;
}

// Symlink-safe recursive removal that restores write bits on 0555/0444 placed build trees before unlinking.
void makeWritableTree(const fs::path& p) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (ec || st.type() == fs::file_type::not_found || st.type() == fs::file_type::symlink) {
        return;
    }
    if (st.type() == fs::file_type::directory) {
        fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
            makeWritableTree(it->path());
        }
    } else if (st.type() == fs::file_type::regular) {
        fs::permissions(p, fs::perms::owner_write, fs::perm_options::add, ec);
    }
}

void removeAllSafe(const fs::path& root) {
    std::error_code ec;
    if (fs::symlink_status(root, ec).type() == fs::file_type::not_found) {
        return;
    }
    makeWritableTree(root);
    fs::remove_all(root, ec);
}

// The formats file with its server-swap line taken out: a build from before the swap.
std::string withoutSwap(const std::string& formats) {
    std::istringstream in(formats);
    std::string out;
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind(std::string("format ") + kSwapFormatName + " ", 0) != 0) {
            out += line + "\n";
        }
    }
    return out;
}

void writeTreeFile(const fs::path& p, const std::string& content, bool exec) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << content;
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + p.string());
    }
    fs::permissions(p, exec ? fs::perms(0755) : fs::perms(0644));
}

struct SimServer {
    int b = 0;  // 0 (down), 1..3, or kLegacyBuild (9)
    bool draining = false;
    bool turn = false;
    bool agents = false;  // a background agent runs in some session (the driver's child-agents count)
    bool late = false;
    int to = 0;     // the build a swap was asked to and not yet carried out (0: none): Handover.tla srv.to
    int sent = 0;   // how many times the open turn's prompt was written to its driver (a ghost: PromptOnce)
};

// The swap's ghosts (Handover.tla asPerson, orphan): something shown as the person's act, a driver left unowned.
struct SwapGhosts {
    bool asPerson = false;
    bool orphan = false;
};

constexpr pid_t kSimPid = 4242;

class WalkServerPort final : public ServerPort {
public:
    SimServer& srv;
    const std::map<std::string, int>& idByHash;
    const std::map<int, std::string>& hashById;
    const std::set<int>& broken;
    Fault fault;
    bool throughAgent = false;  // starts kick the launch agent, whose supervisor (`sup`) forks the server
    bool kicked = false;
    std::string superviseDir;   // <server dir>/supervise: an old server's `stop` writes supervise/stopped there
    std::string serverDir;      // the server's directory: the server's own check of a swap's target (server/swap.h)
    std::set<int> swaps;        // the builds that take a swap (TSwaps: their formats state server-swap)
    std::set<int> supReads;     // the builds the launch agent's running supervisor can read (TSupReads)

    WalkServerPort(SimServer& s, const std::map<std::string, int>& toId, const std::map<int, std::string>& toHash,
                   const std::set<int>& brk, Fault f, bool agent)
        : srv(s), idByHash(toId), hashById(toHash), broken(brk), fault(f), throughAgent(agent) {}

    bool starterReads(const std::string& hash, std::string* why) override {
        const auto it = idByHash.find(hash);
        if (!throughAgent || it == idByHash.end() || supReads.count(it->second) > 0) {
            return true;
        }
        *why = "the launch agent's supervisor cannot read " + hash;
        return false;
    }

    nexus::store::Status probe(ServerSeen* out) override {
        *out = ServerSeen{};
        if (srv.b == 0) {
            return nexus::store::Status::ok();
        }
        out->serving = true;
        if (srv.b == kLegacyBuild) {
            out->legacy = true;
            return nexus::store::Status::ok();
        }
        const auto it = hashById.find(srv.b);
        out->build = (it == hashById.end()) ? std::string() : it->second;
        out->draining = srv.draining;
        if (swaps.count(srv.b) > 0) {
            out->pid = kSimPid;
            out->swapping = srv.to == 0 ? std::string() : hashById.at(srv.to);
        }
        return nexus::store::Status::ok();
    }

    // `swap <hash>`: a server of a build that takes a swap checks the target as server.cpp does (server/swap.h
    // swapTarget, over the real placed builds); taken, it swaps (srv.to), not draining (Handover.tla DrainStep).
    // Refused, it drains. Under swap-to-older its check of the target's formats is gone, as before the swap had one.
    SwapReply requestSwap(const std::string& hash, std::string* why) override {
        if (srv.b == 0) {
            return SwapReply::Closed;
        }
        if (srv.b == kLegacyBuild || swaps.count(srv.b) == 0) {
            return SwapReply::UnknownRequest;
        }
        std::string binary;
        bool ok = swapTarget(serverDir, hashById.at(srv.b), hash, &binary, why);
        if (!ok && fault == Fault::SwapToOlder && why->find("does not take a swap") != std::string::npos) {
            ok = true;
        }
        if (!ok) {
            if (!srv.draining) {
                srv.draining = true;
                srv.late = false;
            }
            return SwapReply::Refused;
        }
        srv.to = idByHash.at(hash);
        srv.draining = false;
        srv.late = false;
        return SwapReply::Accepted;
    }

    bool alive(pid_t pid) override { return pid == kSimPid && srv.b != 0; }

    DrainReply requestDrain(std::string*) override {
        if (srv.b == 0) {
            return DrainReply::Closed;
        }
        if (srv.b == kLegacyBuild) {
            return DrainReply::UnknownRequest;
        }
        srv.draining = true;
        srv.late = false;  // Drain::request: a new deadline
        return DrainReply::Accepted;
    }

    // The server's answer to a handover's stop: `handover-stop` leaves supervise/stopped alone; under stop-marks, plain
    // `stop` (the code before 2026-11-29) writes it.
    nexus::store::Status stop() override {
        if (fault == Fault::StopMarks) {
            nexus::server::supervision::noteIntentionalStopAt(superviseDir);
        }
        srv = SimServer{};
        return nexus::store::Status::ok();
    }

    StartReply stepStart(const std::string& expectedBuild, std::uint64_t elapsed, std::uint64_t limit,
                         std::string* why) override {
        if (throughAgent) {
            if (!kicked) {
                kicked = true;
                return StartReply::Delegated;
            }
            // Awaited under the lock (hold-lock-start): nothing can start it.
            if (elapsed >= limit) {
                *why = "build " + expectedBuild + " did not answer SERVING";
                return StartReply::Failed;
            }
            return StartReply::Waiting;
        }
        const auto it = idByHash.find(expectedBuild);
        const int id = (it == idByHash.end()) ? 0 : it->second;
        if (id == 0 || (broken.count(id) > 0 && fault != Fault::ServeBroken)) {
            *why = "build failed to reach SERVING";
            return StartReply::Failed;
        }
        srv.b = id;
        srv.draining = false;
        srv.turn = false;
        srv.agents = false;
        srv.late = false;
        srv.to = 0;
        srv.sent = 0;
        return StartReply::Waiting;
    }

    void keepStarted() override { kicked = false; }
    void abortStarted() override { kicked = false; }
};

std::mutex gm;
std::condition_variable gcv;

struct Actor {
    std::string name;
    bool busy = false;
    bool parked = false;
    bool go = false;
    bool kill = false;
    bool quit = false;
    std::uint64_t events = 0;
    std::uint64_t clockMs = 0;
    std::string at = "idle";
    std::function<void()> job;
    bool hasJob = false;
    std::unique_ptr<nexus::store::Fs> fs;
    std::unique_ptr<PlacementPort> placement;
    std::unique_ptr<ServerPort> server;
    std::unique_ptr<Handover> handover;
    std::thread thread;
};

void park(Actor& a, const std::string& step) {
    if (step == "idle") {
        return;
    }
    std::unique_lock<std::mutex> lk(gm);
    a.at = step;
    a.parked = true;
    ++a.events;
    gcv.notify_all();
    gcv.wait(lk, [&] { return a.go; });
    a.go = false;
    a.parked = false;
    if (a.kill) {
        a.kill = false;
        throw Killed{};
    }
}

void actorMain(Actor& a) {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lk(gm);
            gcv.wait(lk, [&] { return a.hasJob || a.quit; });
            if (!a.hasJob) {
                return;
            }
            job = std::move(a.job);
            a.hasJob = false;
            a.busy = true;
        }
        try {
            job();
        } catch (const Killed&) {
        }
        std::unique_lock<std::mutex> lk(gm);
        a.busy = false;
        a.parked = false;
        a.at = "idle";
        ++a.events;
        gcv.notify_all();
    }
}

void advanceActor(Actor& a, bool start, std::function<void()> job = {}) {
    std::unique_lock<std::mutex> lk(gm);
    const std::uint64_t before = a.events;
    if (start) {
        a.job = std::move(job);
        a.hasJob = true;
    } else {
        a.go = true;
    }
    gcv.notify_all();
    gcv.wait(lk, [&] { return a.events != before; });
}

void killActor(Actor& a) {
    {
        std::unique_lock<std::mutex> lk(gm);
        if (!a.busy) {
            return;
        }
        a.kill = true;
    }
    advanceActor(a, false);
}

std::string setLiteral(const std::set<int>& s) {
    std::string out = "{";
    for (int x : s) {
        if (out.size() > 1) {
            out += ", ";
        }
        out += std::to_string(x);
    }
    out += "}";
    return out;
}

std::string boolLiteral(bool v) {
    return v ? "TRUE" : "FALSE";
}

Fault parseFault(const std::string& name) {
    if (name == "no-lock") {
        return Fault::NoLock;
    }
    if (name == "no-sync") {
        return Fault::NoSync;
    }
    if (name == "in-memory-only") {
        return Fault::InMemoryOnly;
    }
    if (name == "overwrite-prev") {
        return Fault::OverwritePrev;
    }
    if (name == "no-rollback") {
        return Fault::NoRollback;
    }
    if (name == "stop-cuts") {
        return Fault::StopCuts;
    }
    if (name == "allow-untested") {
        return Fault::AllowUntested;
    }
    if (name == "serve-broken") {
        return Fault::ServeBroken;
    }
    if (name == "cut-at-deadline") {
        return Fault::CutAtDeadline;
    }
    if (name == "agents-ignored") {
        return Fault::AgentsIgnored;
    }
    if (name == "defer-stops") {
        return Fault::DeferStops;
    }
    if (name == "hold-lock-start") {
        return Fault::HoldLockStart;
    }
    if (name == "stop-marks") {
        return Fault::StopMarks;
    }
    if (name == "swap-to-older") {
        return Fault::SwapToOlder;
    }
    if (name == "swap-drops") {
        return Fault::SwapDrops;
    }
    if (name == "swap-resends") {
        return Fault::SwapResends;
    }
    if (name == "swap-as-person") {
        return Fault::SwapAsPerson;
    }
    if (name == "interrupt-swaps") {
        return Fault::InterruptSwaps;
    }
    if (name == "starter-unread") {
        return Fault::StarterUnread;
    }
    throw std::runtime_error("unknown fault `" + name + "`");
}

int runWalk(std::uint64_t seed, int maxSteps, Fault fault, bool agent, const fs::path& outPath, const fs::path& work) {
    gRng = seed;
    const std::string serverDir = (work / "server").string();
    const std::string buildsDir = serverDir + "/builds";
    const std::string handoverDir = serverDir + "/handover";
    const std::string superviseDir = serverDir + "/supervise";
    const fs::path stoppedPath = fs::path(superviseDir) / "stopped";
    fs::create_directories(handoverDir);
    fs::create_directories(superviseDir);
    fs::permissions(work, fs::perms(0700));
    fs::permissions(serverDir, fs::perms(0700));
    fs::permissions(handoverDir, fs::perms(0700));
    fs::permissions(superviseDir, fs::perms(0700));

    // Scenario per seed:
    //   seed 1 (and allow-untested): Tested = {1, 2}, Broken = {2}, 3 is untested; StartSrv = 1
    //   seed 3:                      Tested = {1, 2, 3}, Broken = {3}, StartSrv = LegacyBuild (9)
    //   other seeds:                 Tested = {1, 2, 3}, Broken = {3}, StartSrv = 1
    std::set<int> tested = (seed == 1 || fault == Fault::AllowUntested) ? std::set<int>{1, 2} : std::set<int>{1, 2, 3};
    std::set<int> broken = (seed == 1 || fault == Fault::AllowUntested) ? std::set<int>{2} : std::set<int>{3};
    const int initial = 1;
    const int startSrv = (seed == 3 && fault == Fault::None) ? kLegacyBuild : initial;
    // The swap (Handover.tla Swaps): from seed 20, and under the swap faults, builds 1 and 2 take a swap and 3 does not
    // (its formats state no server-swap). Below 20 none does, and every server is drained as before.
    const bool swapFault = fault == Fault::SwapToOlder || fault == Fault::SwapDrops || fault == Fault::SwapResends ||
                           fault == Fault::SwapAsPerson || fault == Fault::InterruptSwaps;
    const std::set<int> swaps = (seed >= 20 || swapFault) ? std::set<int>{1, 2} : std::set<int>{};
    // An odd swap seed has no broken build, so a swap to 3 (which takes none) runs it fresh beside the drivers it was
    // handed (HSwapToOlder); an even one keeps 3 broken, so a swap to it crashes in the target.
    if (!swaps.empty() && seed % 2 == 1) {
        broken.clear();
    }
    // Seed 11 (and starter-unread): the launch agent's running supervisor cannot read build 2 (Handover.tla SupReads).
    const std::set<int> supReads =
        (seed == 11 || fault == Fault::StarterUnread) ? std::set<int>{1, 3} : std::set<int>{1, 2, 3};

    std::map<int, std::string> hashOf;
    std::map<std::string, int> idOf;
    {
        builds::Builds setup(serverDir, {});
        const std::string formats = builds::thisBuildFormats();
        for (int b = 1; b <= 3; ++b) {
            const fs::path src = work / ("src-" + std::to_string(b));
            writeTreeFile(src / "bin/nexus-server", "#!/bin/sh\n# build " + std::to_string(b) + "\nexit 0\n", true);
            writeTreeFile(src / "drivers/claude/main.js", "// driver " + std::to_string(b) + "\n", false);
            writeTreeFile(src / "formats", swaps.count(b) > 0 ? formats : withoutSwap(formats), false);
            std::string h;
            const nexus::store::Status hs = builds::hashTree(src.string(), &h);
            if (!hs.is_ok()) {
                throw std::runtime_error("hashTree failed: " + hs.message());
            }
            std::string evPath;
            if (tested.count(b) > 0) {
                const fs::path ep = work / ("ev-" + std::to_string(b));
                writeTreeFile(ep, builds::evidenceText({h, "pass", "handover_walk"}), false);
                evPath = ep.string();
            }
            builds::Result r;
            if (setup.place(src.string(), evPath, r) != builds::kExitOk) {
                throw std::runtime_error("Builds::place failed for build " + std::to_string(b));
            }
            hashOf[b] = h;
            idOf[h] = b;
        }
        builds::Result r;
        if (setup.makeCurrent(hashOf[initial], r) != builds::kExitOk) {
            throw std::runtime_error("Builds::makeCurrent(initial) failed");
        }
    }

    SimServer srv;
    srv.b = startSrv;
    SwapGhosts ghosts;

    constexpr int kActors = 3;
    const int nActors = agent ? 3 : 2;
    Actor actors[kActors];
    actors[0].name = "a1";
    actors[1].name = "a2";
    actors[2].name = "sup";
    for (int i = 0; i < nActors; ++i) {
        Actor& a = actors[i];
        nexus::store::PosixOptions fsOpts;
        fsOpts.now_ms = [&a] { return a.clockMs; };
        fsOpts.sleep_ms = [&a](std::uint64_t ms) { a.clockMs += ms; };
        a.fs = nexus::store::make_posix_fs(fsOpts);
        a.placement = makeBuildsPlacement(serverDir, {});
        {
            auto port = std::make_unique<WalkServerPort>(srv, idOf, hashOf, broken, fault, agent && a.name != "sup");
            port->superviseDir = superviseDir;
            port->serverDir = serverDir;
            port->swaps = swaps;
            port->supReads = supReads;
            a.server = std::move(port);
        }

        Options hOpts;
        hOpts.fault = fault;
        hOpts.lock_wait_ms = 30;
        hOpts.start_wait_ms = 40;
        hOpts.drain_wait_ms = 100000;
        hOpts.poll_ms = 10;
        hOpts.interrupt_grace_ms = 30;
        hOpts.now_ms = [&a] { return a.clockMs; };
        hOpts.sleep_ms = [&a](std::uint64_t ms) {
            a.clockMs += ms;
            if (a.handover->phase() == "lock") {
                park(a, "lock");
            }
        };
        hOpts.hook = [&a](const std::string& step) { park(a, step); };
        a.handover = std::make_unique<Handover>(*a.fs, *a.placement, *a.server, handoverDir, hOpts);
        a.thread = std::thread(actorMain, std::ref(a));
    }

    struct StopThreads {
        Actor (&actors)[kActors];
        ~StopThreads() {
            for (Actor& a : actors) {
                if (a.thread.joinable()) {
                    killActor(a);
                    {
                        std::unique_lock<std::mutex> lk(gm);
                        a.quit = true;
                    }
                    gcv.notify_all();
                    a.thread.join();
                }
            }
        }
    } threadGuard{actors};

    auto lockHolder = [&]() -> std::string {
        const int fd = ::open(handoverDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) {
            return "none";
        }
        const bool free = (::flock(fd, LOCK_EX | LOCK_NB) == 0);
        if (free) {
            ::flock(fd, LOCK_UN);
        }
        ::close(fd);
        if (free) {
            return "none";
        }
        for (int i = 0; i < nActors; ++i) {
            const Actor& a = actors[i];
            if (a.busy && a.handover->holdsLock()) {
                return a.name;
            }
        }
        return "?";
    };

    // The build `current` names (0: none).
    auto curNow = [&]() -> int {
        std::error_code ec;
        const fs::path active = fs::path(buildsDir) / "active";
        std::string c;
        std::string pv;
        if (fs::is_symlink(fs::symlink_status(active, ec)) &&
            builds::readPairName(fs::read_symlink(active, ec).string(), &c, &pv)) {
            return idOf.count(c) ? idOf[c] : 0;
        }
        return 0;
    };

    std::vector<std::string> records;
    auto record = [&](const std::string& op, const std::string& p = "", const std::string& v = "", int t = 0) {
        int cur = 0;
        int prev = 0;
        std::error_code ec;
        const fs::path active = fs::path(buildsDir) / "active";
        if (fs::is_symlink(fs::symlink_status(active, ec))) {
            std::string c;
            std::string pv;
            const std::string pair = fs::read_symlink(active, ec).string();
            if (builds::readPairName(pair, &c, &pv)) {
                cur = idOf.count(c) ? idOf[c] : 0;
                prev = (!pv.empty() && idOf.count(pv)) ? idOf[pv] : 0;
            }
        }

        bool hasState = false;
        int stTgt = 0;
        int stPrev = 0;
        std::string stStage = "switching";
        int left = 0;
        for (fs::directory_iterator it(handoverDir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string n = it->path().filename().string();
            if (n.rfind(kStateTmpPrefix, 0) == 0) {
                ++left;
            } else if (n == kStateFile) {
                std::ifstream in(it->path(), std::ios::binary);
                std::ostringstream ss;
                ss << in.rdbuf();
                StateRecord rec;
                std::string why;
                if (readState(ss.str(), &rec, &why)) {
                    hasState = true;
                    stTgt = idOf.count(rec.target) ? idOf[rec.target] : 0;
                    stPrev = (!rec.previous.empty() && idOf.count(rec.previous)) ? idOf[rec.previous] : 0;
                    stStage = stageName(rec.stage);
                }
            }
        }

        std::string pcs = "<<";
        for (int i = 0; i < nActors; ++i) {
            pcs += std::string(i > 0 ? ", " : "") + "\"" + (actors[i].busy ? actors[i].at : std::string("idle")) + "\"";
        }
        pcs += ">>";
        const std::string srvRec = "[b |-> " + std::to_string(srv.b) + ", draining |-> " + boolLiteral(srv.draining) +
                                   ", turn |-> " + boolLiteral(srv.turn) + ", agents |-> " + boolLiteral(srv.agents) +
                                   ", late |-> " + boolLiteral(srv.late) + ", to |-> " + std::to_string(srv.to) +
                                   ", sent |-> " + std::to_string(srv.sent) + "]";

        std::ostringstream line;
        line << "[op |-> \"" << op << "\""
             << ", p |-> \"" << p << "\""
             << ", v |-> \"" << v << "\""
             << ", t |-> " << t
             << ", pcs |-> " << pcs
             << ", lock |-> \"" << lockHolder() << "\""
             << ", cur |-> " << cur
             << ", prev |-> " << prev
             << ", hasState |-> " << boolLiteral(hasState)
             << ", stTgt |-> " << stTgt
             << ", stPrev |-> " << stPrev
             << ", stStage |-> \"" << stStage << "\""
             << ", left |-> " << left
             << ", srv |-> " << srvRec
             << ", asPerson |-> " << boolLiteral(ghosts.asPerson)
             << ", orphan |-> " << boolLiteral(ghosts.orphan)
             << ", stopped |-> " << boolLiteral(fs::exists(stoppedPath, ec)) << "]";
        records.push_back(line.str());
    };

    record("init");

    for (int step = 0; step < maxSteps; ++step) {
        // Environment actions on the simulated server (open/close turns, start/end background agents, drain deadline,
        // and the server's own drain verdict: server/drain.h drainVerdict, as server.cpp's loop takes it). The faults
        // put back the server before no-interrupt: busy without agents, and an exit at the deadline.
        const std::uint64_t draw = below(100);
        // A swap asked is carried out at the end of a round of the server's loop (Handover.tla SrvSwap): exec'd in place
        // with its work as it was, or given up at its deadline (it drains instead, with a new deadline), or the target
        // crashes once exec'd. The faults put back a target that drops its drivers, writes the open turn's prompt
        // again, or re-applies each session's settings; and one with no swap, which starts fresh beside the drivers.
        if (srv.b != 0 && srv.to != 0 && draw < 50) {
            const int t = srv.to;
            if (broken.count(t) > 0) {
                srv = SimServer{};
            } else if (swaps.count(t) == 0) {
                srv = SimServer{};
                srv.b = t;
                ghosts.orphan = true;
            } else if (below(5) == 0) {
                srv.to = 0;
                srv.draining = true;
                srv.late = false;
            } else {
                srv.b = t;
                srv.to = 0;
                srv.draining = false;
                srv.late = false;
                if (fault == Fault::SwapDrops) {
                    srv.turn = false;
                    srv.agents = false;
                    srv.sent = 0;
                } else if (fault == Fault::SwapResends && srv.turn) {
                    ++srv.sent;
                }
                if (fault == Fault::SwapAsPerson) {
                    ghosts.asPerson = true;
                }
            }
            record("srv_swap");
            continue;
        }
        const bool busy = srv.turn || (srv.agents && fault != Fault::AgentsIgnored);
        DrainVerdict verdict = drainVerdict(srv.draining, busy, srv.late);
        if (fault == Fault::CutAtDeadline && verdict == DrainVerdict::Withdraw) {
            verdict = DrainVerdict::Exit;
        }
        if (srv.b != 0 && verdict == DrainVerdict::Exit && draw < 35) {
            srv = SimServer{};
            record("srv_exit");
            continue;
        }
        if (srv.b != 0 && verdict == DrainVerdict::Withdraw && draw < 35) {
            srv.draining = false;
            record("withdraw");
            continue;
        }
        if (srv.b != 0 && srv.draining && !srv.late && draw < 50) {
            srv.late = true;
            record("drain_late");
            continue;
        }
        if (srv.b != 0 && !srv.turn && draw < 12) {
            srv.turn = true;
            srv.sent = 1;
            record("turn_open");
            continue;
        }
        if (srv.turn && draw >= 12 && draw < 24) {
            srv.turn = false;
            srv.sent = 0;
            record("turn_end");
            continue;
        }
        if (srv.b != 0 && !srv.agents && draw >= 24 && draw < 30) {
            srv.agents = true;
            record("agents_start");
            continue;
        }
        if (srv.agents && draw >= 30 && draw < 40) {
            srv.agents = false;
            record("agents_end");
            continue;
        }
        if ((actors[0].busy || actors[1].busy || actors[2].busy) && draw >= 96) {
            for (int i = 0; i < nActors; ++i) {
                killActor(actors[i]);
            }
            srv = SimServer{};
            record("crash");
            continue;
        }

        const int idx = static_cast<int>(below(static_cast<std::uint64_t>(nActors)));
        Actor& a = actors[idx];
        if (!a.busy && a.name == "sup") {
            // The agent's supervisor polls: it resumes only with the handover lock free and `handover/state` left or
            // no server running (supervision.cpp Check; Handover.tla SupStart).
            std::error_code ec;
            const bool hasState = fs::exists(fs::path(handoverDir) / kStateFile, ec);
            // supervise/stopped holds only with no handover unfinished (supervise_state.h stopHolds); under stop-marks
            // it held over everything (the supervisor exited `stopped`).
            const bool marked = fs::exists(stoppedPath, ec);
            // One that cannot read `current` halts on it: it wants nothing (Handover.tla SupWants, SupReads).
            const bool reads = supReads.count(curNow()) > 0;
            const bool wants = reads && (fault == Fault::StopMarks
                                              ? (!marked && (hasState || srv.b == 0))
                                              : ((hasState || srv.b == 0) &&
                                                 !nexus::server::supervision::stopHolds(marked, hasState)));
            if (lockHolder() == "none" && wants) {
                a.clockMs = 0;
                const bool yield = marked && hasState && fault != Fault::StopMarks;
                advanceActor(a, true, [&a, yield, superviseDir] {
                    if (yield) {
                        // supervision.cpp yieldStopToHandover: the unfinished handover overrides the earlier stop.
                        (void)nexus::server::supervision::noteHandoverStart(*a.fs, superviseDir);
                    }
                    Result r;
                    (void)a.handover->resume(r);
                });
                record("sup_start", a.name);
            }
            continue;
        }
        if (!a.busy) {
            const bool resumeVerb = (below(4) == 0);
            if (resumeVerb) {
                a.clockMs = 0;
                advanceActor(a, true, [&a] {
                    Result r;
                    (void)a.handover->resume(r);
                });
                record("start", a.name, "resume", 0);
            } else {
                // Swap seeds aim mostly at the builds that take a swap (3, once serving, takes none and drains).
                const int target = swaps.empty() || below(6) == 0 ? static_cast<int>(below(3)) + 1
                                                                 : static_cast<int>(below(2)) + 1;
                const bool interrupt = (below(3) == 0);
                const std::string h = hashOf[target];
                a.clockMs = 0;
                advanceActor(a, true, [&a, h, interrupt] {
                    Result r;
                    (void)a.handover->to(h, r, interrupt);
                });
                record("start", a.name, interrupt ? "to!" : "to", target);
            }
            continue;
        }

        if (a.at != "lock" && below(18) == 0) {
            killActor(a);
            record("die", a.name);
            continue;
        }

        const std::string before = a.at;
        advanceActor(a, false);
        const std::string after = a.busy ? a.at : std::string("idle");
        std::string op = before;
        if (before == "lock" && after == "idle") {
            op = "giveup";
        } else if (before == "start") {
            op = "start_srv";
        } else if (before == "await" && after == "idle" && fs::exists(fs::path(handoverDir) / kStateFile)) {
            op = "await_giveup";
        }
        record(op, a.name);
    }

    std::ofstream out(outPath, std::ios::binary);
    out << "---- MODULE HandoverTraceData ----\n"
        << "TTested == " << setLiteral(tested) << "\n"
        << "TBroken == " << setLiteral(broken) << "\n"
        << "TInitial == " << initial << "\n"
        << "TStartSrv == " << startSrv << "\n"
        << "TAgent == " << boolLiteral(agent) << "\n"
        << "TSwaps == " << setLiteral(swaps) << "\n"
        << "TSupReads == " << setLiteral(supReads) << "\n"
        << "Trace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        out << "    " << records[i] << (i + 1 < records.size() ? "," : "") << "\n";
    }
    out << ">>\n====\n";
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write trace " + outPath.string());
    }
    std::printf("handover_walk seed %llu: %zu records written to %s\n", static_cast<unsigned long long>(seed),
                records.size(), outPath.string().c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const char* const usage = "usage: handover_walk <seed> <steps> [--fault <name>] [--agent] <out.tla>\n";
    if (argc < 4) {
        std::fputs(usage, stderr);
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    Fault fault = Fault::None;
    bool agent = false;
    std::string outArg;
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--fault") == 0 && i + 1 < argc) {
            try {
                fault = parseFault(argv[++i]);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "handover_walk: %s\n", e.what());
                return 2;
            }
        } else if (std::strcmp(argv[i], "--agent") == 0) {
            agent = true;
        } else if (outArg.empty() && i + 1 == argc) {
            outArg = argv[i];
        } else {
            std::fputs(usage, stderr);
            return 2;
        }
    }
    if (outArg.empty()) {
        std::fputs(usage, stderr);
        return 2;
    }

    const fs::path outPath = fs::absolute(outArg);
    if (outPath.has_parent_path()) {
        fs::create_directories(outPath.parent_path());
    }
    const fs::path work = outPath.parent_path() / ("walk-files-" + std::to_string(::getpid()));
    removeAllSafe(work);
    struct CleanWork {
        fs::path path;
        ~CleanWork() { removeAllSafe(path); }
    } cleanGuard{work};

    try {
        return runWalk(seed, steps, fault, agent, outPath, work);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "handover_walk: %s\n", e.what());
        return 1;
    }
}
