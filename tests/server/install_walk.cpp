// The install's trace walk (models/InstallTrace.tla): the real install engine (src/server/install.h Engine::run)
// driven over a world of the walk's own, and each step's state written for TLC to check against Install.tla.
//
//   install_walk <seed> <steps> <out.tla> [--faulty-swap-outside | --faulty-early-stop | --faulty-no-confirm |
//                                          --faulty-swap-stale | --faulty-rollback-stop |
//                                          --faulty-interrupt-swaps | --faulty-keep-unreader |
//                                          --faulty-no-canary | --faulty-canary-adopted |
//                                          --faulty-retired-lost | --faulty-rollback-restart |
//                                          --faulty-archived-lost]
//
// The seed picks the world's start (seeds 57 to 112 are 1 to 56 with the job's supervisor of another build than the
// target, which halts if it starts it; 113 to 168 with --interrupt; 169 to 224 with both; 1 to 56 go through every one: the server under the job, outside it under a
// supervisor of its own, outside it alone, or none; work running or not; a target that passes the confirm or not; the
// job's supervisor from before the swap or not; the build before taking a swap or not; 1 to 14 are the worlds before
// those two, a current supervisor and a build before that swaps) and the walk's choices (work starting and ending
// between the engine's steps, whether a handover the engine lets swap does, or drains, and whether a swap back reaches
// its swap point). The handover is the walk's: it swaps where the engine allows a swap and the running build takes
// one, else drains at a quiet point (and calls back the engine's start, as the real handover's wrapped port does) or
// defers while work runs. A swap under a supervisor from before the swap is drained by it (draining). In a rollback
// it swaps back, or the swap back is given up (the target serves on); a rollback the engine hands over with no swap
// stops the server, its work with it, as the studio's supervisor did on 2026-11-30. With --interrupt the handover
// stops work that would defer a drain.
// Seeds 225 to 448 are 1 to 224 with a target whose drivers leave an AI that was ready on the build before not ready
// (breaks: the canary's port answers so for the target's build, and every AI ready for the build before), wherever a
// server served before; 449 to 672 the same with --force. A swap keeps the server's drivers (adopted: they run the
// build before's code), and a server that goes takes its drivers with it. Wherever a server serves, a second driver may
// be idle at the swap (idle, from a generator of its own so the seeds' other choices are as they were): the target
// retires it at once (retired), and its `processes` names it retired rather than running. A swap back's answer may be
// lost (lost, from a generator of its own likewise): the server busy past the socket's timeout, a start is asked in its
// exec's gap, as the handover before 2026-12-02 did; the job's supervisor ended then stops the swapping server.
// <steps> bounds the records. Writes InstallTraceData.tla: one record per step, the state after it. Each --faulty-*
// runs the engine with that reversed fault (install.h Fault), and TLC must reject its trace.

#include "server/install.h"

#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace nexus;
using namespace nexus::server;

namespace {

const std::string kOld(64, 'a');
const std::string kNew(64, 'b');
constexpr pid_t kJob = 10;
constexpr pid_t kSup = 20;
constexpr pid_t kDriver = 300;
constexpr pid_t kIdleDriver = 301;
constexpr pid_t kArchDriver = 302;   // a third driver, whose session the person archives while the swap runs

struct World {
    std::string pc = "idle";
    std::string where = "manager";
    std::string build = "old";
    bool sup = false;
    bool stale = false;      // the job's supervisor is from before the swap
    bool oldSwaps = true;    // the build before takes a swap
    bool draining = false;
    bool work = false;
    bool repair = false;
    bool healthy = true;
    bool forked = false;
    bool cut = false;
    std::string result = "none";
    bool intr = false;       // install --interrupt
    bool reads = true;       // the job's supervisor is of the target's build
    bool halted = false;     // a supervisor that could not read the target started it, and halted
    bool breaks = false;     // the target's drivers leave an AI that was ready before not ready
    bool force = false;      // install --force
    bool adopted = false;    // the server's drivers were adopted through a swap: the build before's code
    bool idle = false;       // a second driver is idle at the swap (its harness retires at idle)
    bool retired = false;    // the swap's target retired it at once
    bool lost = false;       // a swap back's answer is lost: a start is asked in its gap
    bool arch = false;       // the person archives the third driver's session during the install
    bool archived = false;   // it is archived (at the swap): its driver ended by the close
    bool report = false;    // manager gives no verdict and the executable path is unavailable
    bool jobSup = true;      // the job's supervisor runs
    pid_t serverPid = 100;
    std::string pending;   // the build a start brings up
};

std::string boolean(bool b) { return b ? "TRUE" : "FALSE"; }

std::string record(const World& w) {
    return "[pc |-> \"" + w.pc + "\", where |-> \"" + w.where + "\", build |-> \"" + w.build + "\", sup |-> " +
           boolean(w.sup) + ", stale |-> " + boolean(w.stale) + ", oldSwaps |-> " + boolean(w.oldSwaps) +
           ", draining |-> " + boolean(w.draining) + ", work |-> " + boolean(w.work) + ", repair |-> " + boolean(w.repair) + ", healthy |-> " +
           boolean(w.healthy) + ", forked |-> " + boolean(w.forked) + ", cut |-> " + boolean(w.cut) +
           ", result |-> \"" + w.result + "\", intr |-> " + boolean(w.intr) + ", reads |-> " + boolean(w.reads) +
           ", halted |-> " + boolean(w.halted) + ", breaks |-> " + boolean(w.breaks) + ", force |-> " +
           boolean(w.force) + ", adopted |-> " + boolean(w.adopted) + ", idle |-> " + boolean(w.idle) +
           ", retired |-> " + boolean(w.retired) + ", lost |-> " + boolean(w.lost) + ", arch |-> " + boolean(w.arch) +
           ", archived |-> " + boolean(w.archived) + "]";
}

class Walk;

class FakeManager final : public install::Manager {
public:
    explicit FakeManager(World& w) : w_(w) {}
    std::optional<install::Job> find(std::string*) override {
        install::Job j{"launchd", "gui/501/walk", true, true, kJob, !w_.stale};
        if (w_.report) j.keepsSwap.reset();
        return j;
    }
    bool start(std::string*) override {
        w_.stale = false;   // the job's supervisor is now of the current build
        if (!w_.jobSup) {
            w_.jobSup = true;   // a fresh one, of the current build
            w_.reads = true;
        }
        if (w_.where == "none" && !w_.reads) {
            // A supervisor of another build starts the target, cannot read its files, stops it and halts.
            w_.halted = true;
            return true;
        }
        if (w_.where == "none") {
            w_.where = "manager";
            w_.serverPid += 100;
            w_.build = w_.pending;
        }
        return true;
    }

private:
    World& w_;
};

class FakeOs final : public install::Os {
public:
    explicit FakeOs(World& w) : w_(w) {}
    pid_t parent(pid_t pid) override {
        if (pid == w_.serverPid && w_.where != "none") {
            return w_.where == "manager" ? kJob : (w_.sup ? kSup : 1);
        }
        return pid == kSup && w_.sup ? 1 : 0;
    }
    bool alive(pid_t pid) override {
        return (pid == kJob && w_.jobSup) || (pid == kSup && w_.sup) || (pid == kDriver && w_.where != "none") ||
               (pid == kIdleDriver && w_.idle && !w_.retired && w_.where != "none") ||
               (pid == w_.serverPid && w_.where != "none");
    }
    std::vector<std::string> args(pid_t pid) override {
        if (pid == kSup && w_.sup) {
            return {"/walk/builds/x/bin/nexus-server", "supervise", "--dir", "/walk"};
        }
        if (pid == kJob && w_.jobSup) {
            return {"/home/.local/bin/nexus-server", "supervise", "--launchd", "--dir", "/walk"};
        }
        return {};
    }
    std::string supervisorBuild(const std::string& dir, pid_t pid) override {
        if (dir != "/walk" || pid != kJob || !w_.jobSup || w_.stale) return {};
        return w_.reads ? kNew : kOld;
    }
    std::string exe(pid_t pid) override {
        if (w_.report) return {};
        if (pid == kJob && w_.jobSup) {
            return "/walk/builds/" + (w_.reads ? kNew : kOld) + "/bin/nexus-server";
        }
        return std::string();
    }
    bool signal(pid_t pid, int) override {
        if (pid == kJob && w_.jobSup) {
            // The job's supervisor (from before the swap, of another build, or any under --interrupt), ended once its
            // server has gone; ended while its server runs (a swap back's gap, rollback-restart), its SIGTERM stops the
            // server and its work.
            if (w_.where != "none") {
                w_.cut = w_.cut || w_.work;
                w_.work = false;
                w_.where = "none";
                w_.adopted = false;
                w_.build = "none";
                w_.draining = false;
            }
            w_.jobSup = false;
            w_.stale = false;
            w_.reads = true;
            return true;
        }
        if (pid != kSup || !w_.sup) {
            return false;
        }
        // The outside supervisor ends, and with it the server it watches, if one still runs (its SIGTERM stops it).
        w_.sup = false;
        if (w_.where != "none") {
            w_.cut = w_.cut || w_.work;
            w_.work = false;
            w_.where = "none";
            w_.adopted = false;
            w_.build = "none";
        }
        return true;
    }

private:
    World& w_;
};

class FakeControl final : public install::Control {
public:
    explicit FakeControl(World& w) : w_(w) {}
    store::Status status(ServerSeen* out) override {
        *out = ServerSeen{};
        if (w_.where != "none") {
            out->serving = true;
            out->build = w_.build == "new" ? kNew : kOld;
            out->pid = w_.serverPid;
            out->draining = w_.draining;
        }
        return store::Status::ok();
    }
    bool processes(install::Processes* out, bool* known, std::string*) override {
        *known = true;
        *out = install::Processes{};
        out->pid = w_.serverPid;
        out->session = (w_.build == "new" && !w_.healthy) ? "background" : "login";
        if (w_.serverPid == 100) {
            out->drivers[1] = kDriver;   // the first process's driver, which a swap keeps
            if (w_.idle) {
                // The idle one: running, until the swap's target retires it at its idle point.
                (w_.retired ? out->retired : out->drivers)[2] = kIdleDriver;
            }
            if (w_.arch) {
                // The third: running, until the person archives its session; then the store holds it closed.
                if (w_.archived) out->closed.insert(3);
                else out->drivers[3] = kArchDriver;
            }
        }
        return true;
    }

private:
    World& w_;
};

} // namespace

int main(int argc, char** argv) {
    install::Fault fault = install::Fault::None;
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-swap-outside") == 0) fault = install::Fault::SwapOutside;
        else if (std::strcmp(argv[i], "--faulty-early-stop") == 0) fault = install::Fault::EarlyStop;
        else if (std::strcmp(argv[i], "--faulty-no-confirm") == 0) fault = install::Fault::NoConfirm;
        else if (std::strcmp(argv[i], "--faulty-swap-stale") == 0) fault = install::Fault::SwapStale;
        else if (std::strcmp(argv[i], "--faulty-rollback-stop") == 0) fault = install::Fault::RollbackStop;
        else if (std::strcmp(argv[i], "--faulty-interrupt-swaps") == 0) fault = install::Fault::InterruptSwaps;
        else if (std::strcmp(argv[i], "--faulty-keep-unreader") == 0) fault = install::Fault::KeepUnreader;
        else if (std::strcmp(argv[i], "--faulty-no-canary") == 0) fault = install::Fault::NoCanary;
        else if (std::strcmp(argv[i], "--faulty-canary-adopted") == 0) fault = install::Fault::CanaryAdopted;
        else if (std::strcmp(argv[i], "--faulty-retired-lost") == 0) fault = install::Fault::RetiredLost;
        else if (std::strcmp(argv[i], "--faulty-archived-lost") == 0) fault = install::Fault::ArchivedLost;
        else if (std::strcmp(argv[i], "--faulty-rollback-restart") == 0) fault = install::Fault::RollbackRestart;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: install_walk <seed> <steps> <out.tla> [--faulty-swap-outside | --faulty-early-stop "
                             "| --faulty-no-confirm | --faulty-swap-stale | --faulty-rollback-stop | --faulty-interrupt-swaps "
                             "| --faulty-keep-unreader | --faulty-no-canary | --faulty-canary-adopted "
                             "| --faulty-retired-lost | --faulty-rollback-restart | --faulty-archived-lost]\n");
        return 2;
    }
    const unsigned seed = static_cast<unsigned>(std::stoul(args[0]));
    const std::size_t steps = std::stoul(args[1]);
    std::mt19937 rng(seed);
    auto coin = [&](unsigned in) { return rng() % in == 0; };

    // The start: the seed's place among the fifty-six (the first fourteen with a current supervisor and a build before
    // that swaps, as before those two were in the world).
    World w;
    // Exercise the live Linux report for regular swaps, missing reports, and the rollback-restart witness.
    w.report = seed == 1 || seed == 15 || seed == 954;
    {
        struct Start { const char* where; bool sup; bool work; bool healthy; bool stale; bool oldSwaps; };
        std::vector<Start> starts;
        for (const auto& [stale, oldSwaps] : std::vector<std::pair<bool, bool>>{
                 {false, true}, {true, true}, {false, false}, {true, false}}) {
            for (const auto& [where, sup] : std::vector<std::pair<const char*, bool>>{
                     {"manager", false}, {"outside", true}, {"outside", false}, {"none", false}}) {
                for (bool work : {false, true}) {
                    if (work && std::strcmp(where, "none") == 0) continue;
                    for (bool healthy : {true, false}) starts.push_back({where, sup, work, healthy, stale, oldSwaps});
                }
            }
        }
        const std::size_t index = (seed + 4 * starts.size() - 1) % (4 * starts.size());
        const Start& s = starts[index % starts.size()];
        w.reads = (index / starts.size()) % 2 == 0;
        w.intr = index / starts.size() >= 2;
        w.where = s.where;
        w.build = w.where == "none" ? "none" : "old";
        w.sup = s.sup;
        w.work = s.work;
        w.healthy = s.healthy;
        w.stale = s.stale;
        w.oldSwaps = s.oldSwaps;
        const std::size_t block = (seed - 1) / (4 * starts.size());
        w.breaks = block >= 1 && w.where != "none";
        w.force = block >= 2;
        std::mt19937 idleRng(seed * 7919u + 1u);
        w.idle = idleRng() % 2 == 0 && w.where != "none";
        std::mt19937 lostRng(seed * 104729u + 3u);
        w.lost = lostRng() % 2 == 0;
        std::mt19937 archRng(seed * 2654435761u + 11u);
        archRng.discard(3);
        w.arch = archRng() % 2 == 0 && w.where != "none";
    }

    std::vector<std::string> trace{record(w)};
    bool quiet = false;   // inside the rollback's handover: the model's Rollback is one step
    auto snap = [&] {
        if (!quiet && trace.size() < steps && record(w) != trace.back()) trace.push_back(record(w));
    };
    // The person's work, between the engine's steps.
    auto toggle = [&] {
        for (int i = 0; i < 2; ++i) {
            if (!coin(3)) continue;
            if (w.work) w.work = false;
            else if (w.where != "none") w.work = true;
            snap();
        }
    };

    FakeManager manager(w);
    FakeOs os(w);
    FakeControl control(w);
    install::Engine* engine = nullptr;
    install::HandoverRun handover = [&](const std::string& hash, bool allowSwap, bool interrupt,
                                        std::vector<std::string>*, std::vector<std::string>*) {
        const std::string to = hash == kNew ? "new" : "old";
        w.pending = to;
        if (w.where != "none") {
            if (quiet) {
                // The rollback. Asked to swap back: it does, or no swap point comes before its deadline and the swap is
                // given up (the target serves on). Handed over with no swap: the server is stopped, its work with it.
                if (allowSwap) {
                    if (coin(3)) return handover::kExitDeferred;
                    const pid_t swapping = w.serverPid;
                    if (w.lost) {
                        // Its answer lost, a start is asked in the exec's gap: of a running job, it starts nothing.
                        std::string why;
                        if (!engine->startThroughManager(&why)) return handover::kExitFailed;
                    }
                    w.build = to;
                    w.draining = false;
                    w.adopted = w.serverPid == swapping;   // a server started afresh runs drivers of its own
                    return handover::kExitOk;
                }
                w.cut = w.cut || w.work;
                w.work = false;
                w.where = "none";
                w.adopted = false;
                w.build = "none";
                w.draining = false;
                std::string why;
                return engine->startThroughManager(&why) ? handover::kExitOk : handover::kExitFailed;
            }
            // Asked to swap, of a build that takes one, and taking it; else a drain. A supervisor from before the swap
            // drains the server it now finds serving a build it did not spawn.
            if (allowSwap && w.oldSwaps && !coin(4)) {
                w.build = to;
                w.draining = w.stale;
                w.adopted = true;
                w.retired = w.idle;   // the target retires an idle adopted driver at once
                w.archived = w.arch;  // the person's archive, while the swap ran
                return handover::kExitOk;
            }
            if (w.work && !interrupt) {
                return handover::kExitDeferred;
            }
            // Drained at a quiet point, or (--interrupt) the work that outlasted the grace stopped, as asked.
            w.work = false;
            w.where = "none";
            w.adopted = false;
            w.build = "none";
        }
        std::string why;
        return engine->startThroughManager(&why) ? handover::kExitOk : handover::kExitFailed;
    };
    install::Options options;
    options.now_ms = [] { return std::uint64_t{0}; };
    options.sleep_ms = [](std::uint64_t) {};
    options.fault = fault;
    options.interrupt = w.intr;
    options.force = w.force;
    // The canary's port: one AI, ready on every build but a target whose drivers break it. The engine names the build;
    // which drivers run it is the engine's to choose (witness canary-adopted: those the server adopted).
    options.canary = [&](const std::string& build, std::vector<install::AIReady>* ais, std::string*) {
        const bool broken = build == kNew && w.breaks;
        *ais = {install::AIReady{"ada", !broken, broken ? "tools: nexus_sprint's pattern" : ""}};
        return true;
    };
    options.build_states = [&](const std::string& hash, const char*, std::uint32_t) {
        return hash != kOld || w.oldSwaps;
    };
    options.hook = [&](const std::string& e) {
        if (e == "rolled-back") {
            quiet = false;
            w.pc = "done";
            w.result = "rolledback";
        } else if (e == "failed" && w.pc == "rollback") {
            // Not rolled back: the target serves on, nothing stopped (or a swap back given up).
            quiet = false;
            w.pc = "done";
            w.result = "failed";
        } else if (quiet) {
            return;
        } else if (e == "inspected") {
            w.pc = "handover";
            w.repair = engine->before().outside;
        } else if (e == "drained") {
            w.pc = (w.sup || w.stale || !w.reads || w.intr) ? "stopsup" : "start";
        } else if (e == "sup-ended") {
            w.pc = "start";
        } else if (e == "started" || e == "handed") {
            w.pc = "confirm";
        } else if (e == "canary") {
            w.pc = "canary";
        } else if (e == "confirmed") {
            w.pc = "done";
            w.result = "ok";
        } else if (e == "rollback") {
            w.pc = "rollback";
            snap();
            quiet = true;
            return;
        } else if (e == "deferred") {
            w.pc = "done";
            w.result = "deferred";
        } else {
            std::fprintf(stderr, "install_walk: the engine ended %s; the walk's world never refuses or fails\n", e.c_str());
            std::exit(1);
        }
        snap();
        toggle();
    };
    install::Engine e("/walk", "/home", manager, os, control, handover, options);
    engine = &e;
    toggle();
    install::Result r;
    e.run(kNew, r);
    while (trace.size() < steps && coin(2)) {
        toggle();
    }

    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "install_walk: cannot write %s\n", args[2].c_str());
        return 1;
    }
    out << "---- MODULE InstallTraceData ----\n";
    out << "\\* install_walk seed " << seed << ", " << trace.size() << " records, install exit " << r.exit
        << (fault == install::Fault::SwapOutside ? ", faulty-swap-outside"
            : fault == install::Fault::EarlyStop  ? ", faulty-early-stop"
            : fault == install::Fault::NoConfirm  ? ", faulty-no-confirm"
            : fault == install::Fault::SwapStale  ? ", faulty-swap-stale"
            : fault == install::Fault::RollbackStop ? ", faulty-rollback-stop"
            : fault == install::Fault::InterruptSwaps ? ", faulty-interrupt-swaps"
            : fault == install::Fault::KeepUnreader ? ", faulty-keep-unreader"
            : fault == install::Fault::NoCanary ? ", faulty-no-canary"
            : fault == install::Fault::CanaryAdopted ? ", faulty-canary-adopted"
            : fault == install::Fault::RetiredLost ? ", faulty-retired-lost"
            : fault == install::Fault::ArchivedLost ? ", faulty-archived-lost"
            : fault == install::Fault::RollbackRestart ? ", faulty-rollback-restart"
                                                  : "")
        << ".\n";
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    std::printf("install_walk: seed %u, %zu records, exit %d\n", seed, trace.size(), r.exit);
    return 0;
}
