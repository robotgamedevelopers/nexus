// The driver end's trace walk (models/DriverEndTrace.tla): a seeded random walk of one driver's process table, each
// step decided by the server's own code (src/server/driver_jobs.h track, planEnd and holdsWork, src/server/drain.h
// drainVerdict, called as Drivers::lookAtTrees, endTree, sweep and Server::run call them), written as
// DriverEndTraceData.tla for TLC to check against models/DriverEnd.tla.
//
//   driver_end_walk <seed> <steps> <out.tla> [--faulty-group | --faulty-quiet | --faulty-whole | --faulty-first-sight]
//
// --faulty-group ends a driver as the code did before 2026-12-02 (its process group only, nothing followed);
// --faulty-quiet is a quiet point blind to background tasks; --faulty-whole ends every process seen, as the code did
// before the cold review of 2026-12-02 (an install the AI ran was killed with it); --faulty-first-sight takes a process
// for a job only at the first look that sees it, as track did before 2026-12-03 (a shell seen before its setsid ran on
// after the driver). Each must be rejected.
//
// Processes: the driver is 100 (its own group); the harness, model process 3, is 103 in the driver's group; the jobs,
// model processes 1 and 2, are 101 and 102, each started in the driver's group and leading a group of its own once it
// has left it (setsid: models/DriverEnd.tla Lead). Under an attached job leading its group, model process 4
// (Inst) is 104, nexus's own program in the job's group (`nexus install --interrupt` run from its shell), and model
// process 5 (Det) is 105, a daemon in a group of its own (setsid). A job is orphaned or ends by itself here only while
// nothing runs under it (a behaviour the model allows; the walk keeps to it). No time, no OS.

#include <sys/types.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "server/drain.h"
#include "server/driver_jobs.h"

namespace {

using namespace nexus::server;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return static_cast<unsigned>(next() % n); }
};

constexpr pid_t kDriver = 100;
pid_t pidOf(int p) { return 100 + p; }
int modelOf(pid_t pid) { return pid - 100; }
bool isJob(int p) { return p == 1 || p == 2; }

// The plan before the cold review of 2026-12-02: every process seen, and every group one of them leads.
EndPlan wholeTree(const Tracked& tracked, pid_t root) {
    EndPlan plan;
    for (const ProcRow& r : tracked) {
        plan.pids.push_back(r.pid);
        if (r.pgid == r.pid && r.pgid != root && r.pgid > 1) plan.groups.push_back(r.pgid);
        plan.targets.push_back(r);
    }
    return plan;
}

// track as it was before 2026-12-03: a process's verdict, job or not, taken at the first look that saw it, for good.
Tracked firstSight(const Tracked& before, const Tracked& after) {
    Tracked out = after;
    for (ProcRow& r : out)
        for (const ProcRow& b : before)
            if (b.pid == r.pid && b.start == r.start) r.job = b.job;
    return out;
}

const char* flag(bool b) { return b ? "TRUE" : "FALSE"; }

std::string set(const std::set<int>& s) {
    std::string out = "{";
    bool first = true;
    for (int v : s) {
        out += (first ? "" : ", ") + std::to_string(v);
        first = false;
    }
    return out + "}";
}

}  // namespace

int main(int argc, char** argv) {
    bool faultyGroup = false, faultyQuiet = false, faultyWhole = false, faultyFirstSight = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-group") == 0) faultyGroup = true;
        else if (std::strcmp(argv[i], "--faulty-quiet") == 0) faultyQuiet = true;
        else if (std::strcmp(argv[i], "--faulty-whole") == 0) faultyWhole = true;
        else if (std::strcmp(argv[i], "--faulty-first-sight") == 0) faultyFirstSight = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr,
                     "usage: driver_end_walk <seed> <steps> <out.tla> [--faulty-group | --faulty-quiet | --faulty-whole | "
                     "--faulty-first-sight]\n");
        return 2;
    }
    Rng rng{std::strtoull(args[0], nullptr, 10) * 2654435761u + 1};
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "driver_end_walk: steps must be at least 1\n");
        return 2;
    }

    // The process table: pid to row; `ignores` the jobs that ignore SIGTERM.
    std::map<pid_t, ProcRow> table{{kDriver, ProcRow{kDriver, 50, kDriver, 1, "driver"}}};
    std::set<int> ignores;
    std::set<int> started;
    std::set<int> led;  // the jobs that have left the driver's group (setsid)
    Tracked tracked;
    EndPlan plan;  // the end's plan, held for the sweep (Drivers::Sweep)
    bool hit = false;
    std::string drv = "running";
    bool turn = false;
    std::string srv = "serving";
    bool cut = false;
    std::uint64_t clock = 10;

    const auto rows = [&] {
        std::vector<ProcRow> v;
        for (const auto& [pid, r] : table) v.push_back(r);
        return v;
    };
    const auto live = [&] {
        std::set<int> s;
        for (const auto& [pid, r] : table) if (pid != kDriver) s.insert(modelOf(pid));
        return s;
    };
    // Still descending from the driver (its parent chain reaches it).
    const auto attached = [&] {
        std::set<int> s;
        for (const auto& [pid, r] : table) {
            if (pid == kDriver) continue;
            pid_t up = r.ppid;
            for (int hops = 0; hops < 8 && up != kDriver && table.contains(up); ++hops) up = table.at(up).ppid;
            if (up == kDriver && table.contains(kDriver)) s.insert(modelOf(pid));
        }
        return s;
    };
    // Something still runs under `pid` (an install or a daemon it started).
    const auto parent = [&](pid_t pid) {
        for (const auto& [p, r] : table) if (r.ppid == pid) return true;
        return false;
    };
    const auto seen = [&] {
        std::set<int> s;
        for (const ProcRow& r : tracked) s.insert(modelOf(r.pid));
        return s;
    };
    // The processes the server takes for jobs (ProcRow::job).
    const auto known = [&] {
        std::set<int> s;
        for (const ProcRow& r : tracked) if (r.job) s.insert(modelOf(r.pid));
        return s;
    };
    // A look (Drivers::lookAtTrees).
    const auto look = [&] {
        const Tracked after = track(tracked, rows(), kDriver);
        tracked = faultyFirstSight ? firstSight(tracked, after) : after;
    };
    const auto record = [&] {
        std::ostringstream r;
        r << "[drv |-> \"" << drv << "\", started |-> " << set(started) << ", live |-> " << set(live())
          << ", attached |-> " << set(attached()) << ", seen |-> " << set(seen()) << ", led |-> " << set(led)
          << ", known |-> " << set(known()) << ", turn |-> " << flag(turn)
          << ", srv |-> \"" << srv << "\", cut |-> " << flag(cut) << ", hit |-> " << flag(hit) << "]";
        return r.str();
    };
    // A signal as the host carries it: a group, or one pid; SIGTERM passes over a job that ignores it.
    const auto signal = [&](const EndPlan& plan, bool kill) {
        std::set<pid_t> to(plan.pids.begin(), plan.pids.end());
        for (pid_t g : plan.groups)
            for (const auto& [pid, r] : table) if (r.pgid == g) to.insert(pid);
        for (pid_t pid : to) hit = hit || (table.contains(pid) && (modelOf(pid) == 4 || modelOf(pid) == 5));
        for (pid_t pid : to)
            if (pid != kDriver && table.contains(pid) && (kill || !ignores.contains(modelOf(pid)))) table.erase(pid);
    };
    // The driver ends (Drivers::collect, endTree): `look` first when nexus ends it (CloseInput), then its group ends and
    // the rest is orphaned, then endTree's look, SIGTERM, and the sweep's set.
    const auto endDriver = [&](bool first) {
        if (first && !faultyGroup) look();
        for (auto it = table.begin(); it != table.end();) it = it->second.pgid == kDriver ? table.erase(it) : std::next(it);
        for (auto& [pid, r] : table) if (!table.contains(r.ppid)) r.ppid = 1;
        if (faultyGroup) {
            tracked.clear();
        } else {
            look();
            plan = faultyWhole ? wholeTree(tracked, kDriver) : planEnd(tracked, kDriver);
            signal(plan, false);
            tracked = plan.targets;  // what the sweep holds (models/DriverEnd.tla Ending: seen' = the targets)
        }
        drv = "ending";
        turn = false;
    };

    int leads = 0, seenFirst = 0;
    // A job still attached and in the driver's group leaves it (setsid), leading a group of its own: p if it is one,
    // else the first (models/DriverEnd.tla Lead).
    const auto lead = [&](int p) {
        const std::set<int> a = attached(), s = seen();
        int j = isJob(p) && !led.contains(p) && a.contains(p) ? p : 0;
        for (int q : {1, 2}) if (j == 0 && !led.contains(q) && a.contains(q)) j = q;
        if (j == 0) return false;
        table[pidOf(j)].pgid = pidOf(j);
        led.insert(j);
        ++leads;
        seenFirst += s.contains(j) ? 1 : 0;
        return true;
    };

    std::vector<std::string> trace{record()};
    int ends = 0, drains = 0, sweeps = 0, orphans = 0, spawned = 0;
    int lives = 1;
    for (long k = 0; k < steps; ++k) {
        if (drv == "gone") {
            // The next driver for the session (the next prompt; after a drain, under the next server).
            // What the end spared (an install, a daemon) runs on, its parent init, in a group no job here takes (a pid
            // is never reused while it names a group).
            std::map<pid_t, ProcRow> next{{kDriver, ProcRow{kDriver, 50, kDriver, ++clock, "driver"}}};
            for (const auto& [pid, r] : table)
                if (pid != kDriver) next[pid] = ProcRow{pid, 1, 1000 + pid, r.start, r.name};
            table = next;
            started.clear();
            led.clear();
            ignores.clear();
            tracked.clear();
            turn = false;
            srv = "serving";
            drv = "running";
            ++lives;
            trace.push_back(record());
            continue;
        }
        const unsigned r = rng.below(20);
        if (drv == "ending") {
            if (r < 4) {
                // The grace has passed: Drivers::sweep, SIGKILL for what the end hit that still runs.
                const Tracked left = stillRunning(plan.targets, rows());
                EndPlan kill;
                for (pid_t g : plan.groups)
                    for (const ProcRow& r : left) if (r.pgid == g) kill.groups.push_back(g);
                for (pid_t pid : plan.pids)
                    for (const ProcRow& r : left) if (r.pid == pid) kill.pids.push_back(pid);
                signal(kill, true);
                plan = {};
                tracked.clear();
                drv = "gone";
                ++sweeps;
            } else if (r < 8) {
                const std::set<int> l = live();
                if (!l.empty()) {
                    std::vector<int> v(l.begin(), l.end());
                    table.erase(pidOf(v[rng.below(static_cast<unsigned>(v.size()))]));
                }
            }
            trace.push_back(record());
            continue;
        }
        if (r < 3) {
            // A process starts: the harness, or a job under the harness (or under the driver, before the harness
            // runs), some ignoring SIGTERM; each in the driver's group. Once p has started, a job leaves it instead
            // (lead).
            const int p = 1 + static_cast<int>(rng.below(3));
            if (!started.contains(p)) {
                started.insert(p);
                const pid_t pid = pidOf(p);
                const pid_t parent = isJob(p) && table.contains(pidOf(3)) ? pidOf(3) : kDriver;
                table[pid] = ProcRow{pid, parent, kDriver, ++clock, isJob(p) ? "zsh" : "claude"};
                if (isJob(p) && rng.below(2) == 0) ignores.insert(p);
            } else {
                lead(p);
            }
        } else if (r < 5) {
            // Under an attached job: the AI runs nexus's own program from its shell (in the job's group), or starts a
            // daemon that leaves the group (setsid).
            const int q = 4 + static_cast<int>(rng.below(2));
            std::vector<int> under;
            for (int j : attached()) if (isJob(j) && led.contains(j)) under.push_back(j);
            if (!started.contains(q) && !under.empty()) {
                started.insert(q);
                const pid_t pid = pidOf(q), job = pidOf(under[rng.below(static_cast<unsigned>(under.size()))]);
                table[pid] = ProcRow{pid, job, q == 4 ? job : pid, ++clock, q == 4 ? "nexus" : "ssh"};
                ++spawned;
            }
        } else if (r < 7) {
            // A job is orphaned: its harness replaced (assumed seen first: models/DriverEnd.tla Orphan).
            const int p = 1 + static_cast<int>(rng.below(2));
            const std::set<int> a = attached(), s = known();
            if (a.contains(p) && s.contains(p) && !parent(pidOf(p))) {
                table[pidOf(p)].ppid = 1;
                ++orphans;
            }
        } else if (r < 9) {
            // A job ends by itself (the harness ends only with the driver: it is in the driver's group); so do an
            // install and a daemon.
            std::vector<int> v;
            for (int p : live()) if ((isJob(p) && !parent(pidOf(p))) || p == 4 || p == 5) v.push_back(p);
            if (!v.empty()) table.erase(pidOf(v[rng.below(static_cast<unsigned>(v.size()))]));
        } else if (r < 12) {
            // A look (Drivers::serve every kJobRefreshMs).
            if (!faultyGroup) look();
        } else if (r < 14) {
            // A job leaves the driver's group, or else a turn opens or closes.
            if (r == 13 || !lead(0)) turn = !turn;
        } else if (r < 16) {
            // A drain's pass (Server::run quietNow over Drivers::busy).
            if (srv == "serving") {
                std::uint32_t tasks = 0;
                for (int p : live()) tasks += isJob(p) ? 1 : 0;
                const bool busy = holdsWork(WorkSeen{turn, false, faultyQuiet ? 0 : tasks, false});
                if (drainVerdict(true, busy, false) == DrainVerdict::Exit) {
                    srv = "drained";
                    cut = cut || tasks != 0;
                    ++drains;
                }
            }
        } else if (r < 18) {
            endDriver(true);
            ++ends;
        } else {
            // A crash, only when the last look saw the whole tree (the limit the model assumes).
            const std::set<int> a = attached(), s = seen(), k = known();
            bool whole = true;
            for (int p : a) whole = whole && s.contains(p) && (!led.contains(p) || k.contains(p));
            if (whole) {
                endDriver(false);
                ++ends;
            }
        }
        trace.push_back(record());
    }

    std::ofstream out(args[2]);
    out << "---------------------------- MODULE DriverEndTraceData ----------------------------\n"
        << "\\* Written by tests/server/driver_end_walk " << args[0] << " " << args[1]
        << (faultyGroup ? " --faulty-group" : faultyQuiet ? " --faulty-quiet" : faultyWhole ? " --faulty-whole"
            : faultyFirstSight ? " --faulty-first-sight" : "") << "\n"
        << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n=============================================================================\n";
    std::printf("driver_end_walk: %zu steps, %d drivers, %d ends, %d sweeps, %d drains, %d orphans, %d spared starts, "
                "%d setsids (%d seen before)\n", trace.size(), lives, ends, sweeps, drains, orphans, spawned, leads, seenFirst);
    return out ? 0 : 1;
}
