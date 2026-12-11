// Driver jobs (server/driver_jobs.h): every process an AI's driver started, followed while the driver lives, and the
// plan that ends them all with it (docs/continuity.md; models/DriverEnd.tla). Pure: no OS, no clock. The process table
// it reads is the Drivers::Host's (PosixHost lists this user's processes; a walk or a test hands in its own).
//
// Why a tree and not only the driver's process group: the driver starts in a process group of its own
// (drivers.cpp spawnDriver), but its harness starts each background shell in a group of that shell's own (Claude Code
// on the studio, 2026-12-02: every `zsh` under the CLI leads its own group), so a signal to the driver's group never
// reached them, and a harness that ended before them (a restart, a replaced harness) left them running, reparented to
// init, with the harness saying "marked stopped". So the server follows the driver's descendants by parent id, keeps
// each one it has seen while it lives (an orphan keeps its pid and start time, though no longer a descendant), and
// ends every one of them, and each group one of them leads, when the driver ends.
//
// The limit, said plainly: a process both started and orphaned between two looks (Drivers refreshes every
// kJobRefreshMs, and at every end) is never seen. The Claude driver stops every task of a harness it replaces before
// closing it, so an orphan arises only from a harness that crashes.

#pragma once

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::server {

// How often a running driver's tree is looked at again (Drivers::serve). A judgement: one listing of this user's
// processes costs about a millisecond on the studio, and a background shell lives far longer than this.
constexpr std::int64_t kJobRefreshMs = 2'000;

// One process of the table: its id, its parent's, its group's, when it started (any unit that tells a reused pid
// from the process before: the start time in the OS's own ticks), and its short name, for the log and the notice.
struct ProcRow {
    pid_t pid = 0;
    pid_t ppid = 0;
    pid_t pgid = 0;
    std::uint64_t start = 0;
    std::string name;
    // A background job: at a look, it led a group of its own and its parent was in the driver's group (the harness's
    // shells and monitors, as Claude Code starts them). Once a job, kept a job while the process lives (track).
    bool job = false;
    bool operator==(const ProcRow&) const = default;
};

// The processes of one driver followed so far, the driver's own process not among them.
using Tracked = std::vector<ProcRow>;

// The tree after a look at `table`: every process in `before` that still runs (same pid, same start), with its row as
// the table has it now, and every process in the table descending (by parent id) from `root` or from one of those.
// `root` itself is never in it. Ordered by pid.
Tracked track(const Tracked& before, const std::vector<ProcRow>& table, pid_t root);

// What a driver's end ends, beyond the driver's own group (Drivers signals that as before): the group of each
// background job, so that a member started since the last look goes with its leader; nothing else of the tree. A
// program that left its job's group (setsid: a daemon, an ssh ControlMaster, a build server another AI may use) is not
// ended, and neither is nexus's own program (an install, a stop, a handover the AI ran) nor anything below one: a
// group holding one is ended member by member around it (models/DriverEnd.tla Spared). `targets`: the processes hit.
struct EndPlan {
    std::vector<pid_t> pids;
    std::vector<pid_t> groups;
    Tracked targets{};
    bool operator==(const EndPlan&) const = default;
};
EndPlan planEnd(const Tracked& tracked, pid_t root);

// nexus's own program (nexus, Nexus, nexus-server), which a driver's end never signals.
bool nexusProgram(const ProcRow& r);

// Of `targets`, the ones still running (the same pid and start) in `table`.
Tracked stillRunning(const Tracked& targets, const std::vector<ProcRow>& table);

// One line for the log and the session: how many processes were ended, and their names, most frequent first
// ("3 processes: zsh (2), sleep"). Empty for none.
std::string describeEnded(const Tracked& ended);

// What became of a driver's background work at its end, one line for the AI per process (docs/coming-back.md, "What
// became of your previous driver's background work"), never more than the evidence says. `before`: the background
// jobs nexus saw running and then saw gone on a read (Drivers keeps them since its last write to the driver); `after`:
// the look taken at the end; `plan`: what the end signals (planEnd over `after`); `at`: its time. Each line opens with
// jobKey ("zsh (pid 102)"):
//   a target of the plan   "...: nexus asked it to stop at <at> (SIGTERM); outcome unknown" (the sweep's read, later,
//                          turns it into "ended" only on seeing the same pid and start gone: Drivers::sweep)
//   a job of `before` gone "...: finished on its own before <at>"
//   left running           "...: unknown: still running at <at>, left running by nexus (...); check it ..." (it left
//                          its job's group, or is nexus's own program; none of the driver's own group)
std::vector<std::string> endedWorkLines(const Tracked& before, const Tracked& after, const EndPlan& plan, pid_t root,
                                        const std::string& at);
// "zsh (pid 102)": how a line of endedWorkLines names its process, and how a later line about it finds it.
std::string jobKey(const ProcRow& r);

// Whether a session holds work a quiet point waits for (Supervisor::holdsWork, Handover.tla Work): an open turn, a
// driver starting, a background task its driver reports (sub-agents, background shells, monitors: child-agents), or a
// turn the harness runs of its own (busy). models/DriverEnd.tla QuietMeansNoJobs.
struct WorkSeen {
    bool openTurn = false;
    bool starting = false;
    std::uint32_t backgroundTasks = 0;
    bool harnessBusy = false;
};
bool holdsWork(const WorkSeen& w);

// This user's processes, as the OS lists them now (drivers.cpp: libproc on macOS, /proc on Linux). Not pure: the one
// exception here, beside the pure plan it feeds (the launcher of an AI user follows its driver's tree with it too).
std::vector<ProcRow> userProcesses();

} // namespace nexus::server
