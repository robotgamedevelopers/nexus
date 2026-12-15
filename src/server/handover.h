// Handover: a placed build replaces the running server under an OS lock, with durable step-by-step state on disk so a
// handover cut anywhere resumes from what is on disk (docs/builds.md; models/handover/Handover.tla). Layer 3 of the
// takeover (docs/roadmap.sexp, `takeover-handover`), on top of the store lock (layer 1, models/store/StoreLock.tla)
// and placement (layer 2, src/server/builds.h, models/placement/Placement.tla).
//
// Under the server's directory (server/home.h):
//   handover/               mode 0700; its exclusive flock (store/fs.h: unlockable_filesystem and locks_kept checked,
//                           released by the OS however the process ends) keeps at most one handover running at a time
//   handover/state          target, previous (the last working build) and stage (`switching`, `draining`, `starting`,
//                           `rolling-back`), written through a synced `.state-*` file, renamed over `state`, with
//                           `handover/` synced before the stage acts
//   handover/.state-*       what an interrupted state write left; removed under the lock after syncing `handover/`
//
// Any run acquiring the handover lock settles `handover/`, removes `.state-*` leftovers, and if `handover/state` is
// present, finishes resuming that interrupted handover before starting any new one, so `previous` (the last known
// working build) is never overwritten by a broken build that never served. If the target build fails to answer SERVING
// within `start_wait_ms`, handover records `rolling-back`, switches `builds/active` back to `previous`, starts
// `previous` until it answers SERVING, and only then clears `handover/state`.
//
// Where a launchd agent runs the server (server/launch_agent.h), a start from any other process goes through the agent
// (`launchctl kickstart`), and the agent's supervisor resumes `handover/state` only while the handover lock is free. So
// a run whose start the agent takes (StartReply::Delegated) leaves its stage `starting` (or `rolling-back`) durable,
// releases the lock to that supervisor, and waits (step `await`) until `handover/state` is cleared; then it reports
// the build serving, or, if it had resumed another's handover first, takes the lock again and goes on with its own
// (Handover.tla Await, StartServes).

#pragma once

#include "server/builds.h"
#include "server/drain.h"
#include "server/launch_agent.h"
#include "store/fs.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nexus::server::handover {

// Exit statuses of `nexus-server handover`.
constexpr int kExitOk = 0;          // handed over (or already serving; for `resume`, recovered to SERVING)
constexpr int kExitFailed = 1;      // a filesystem or OS call failed, locks cannot be trusted, or no build could serve
constexpr int kExitUsage = 2;       // the command line does not read
constexpr int kExitRefused = 3;     // a rule refused the target (not placed, untested, formats, no current build)
constexpr int kExitBusy = 4;        // another handover held the lock on handover/ for the whole wait
constexpr int kExitRolledBack = 5;  // the target build failed to reach SERVING; rolled back to `previous`, now serving
constexpr int kExitDeferred = 6;    // work outlasted the drain (it withdrew): nothing cut, the old build serves on

// The line a handover writes when `--interrupt` stopped work that was still running (a turn, a background agent,
// shell or monitor), so that no report after it says the handover came at a quiet point (install's "handed over").
inline constexpr const char* kInterruptStoppedWork =
    "--interrupt: work still running after the grace was stopped (an open turn or background work); each AI with "
    "background work is told what was ended at its next prompt";

// The line a handover writes when the process it asked to swap went away without serving again (the target refused
// the record and the build gone back could not take it either, or it crashed): its drivers ended with it, and whatever
// work they ran was cut. Install reads it: such a handover is never reported as a quiet point, and the install fails
// (the studio, 2026-12-05: "handed over at a quiet point" printed after a swap that ended every driver).
inline constexpr const char* kSwapEndedServer =
    "the server asked to swap ended without serving again: its drivers ended with it, and any turn or background work "
    "they ran was cut; see server.log";

constexpr std::uint64_t kLockWaitMs = 60'000;
constexpr std::uint64_t kLockRetryMs = 10;
constexpr std::uint64_t kStartMs = 30'000;
constexpr std::uint64_t kDrainWaitMs = kDrainMs + 30'000;
constexpr std::uint64_t kPollMs = 20;
// The most a run that handed its start to the launch agent waits for the agent's supervisor to finish it: the
// supervisor's own wait for the lock, the target's start, and a rollback's start.
constexpr std::uint64_t kAgentWaitMs = kLockWaitMs + 2 * kStartMs + 30'000;
// How long `--interrupt` lets a draining server reach a quiet point by itself before it stops the work: the operator's
// override cuts at once, not after the drain's 10-minute deadline.
constexpr std::uint64_t kInterruptGraceMs = 10'000;

inline const char* const kHandoverDir = "handover";
inline const char* const kStateFile = "state";
inline const char* const kStateTmpPrefix = ".state-";

enum class Stage { Switching, Draining, Starting, RollingBack };

const char* stageName(Stage s);
bool parseStage(const std::string& text, Stage* out);

// The durable record in `<server dir>/handover/state`:
//   nexus-handover 1
//   target <hash>
//   previous <hash|none>
//   stage <switching|draining|starting|rolling-back>
//   end
struct StateRecord {
    std::string target;
    std::string previous;   // empty when none
    Stage stage = Stage::Switching;
    bool operator==(const StateRecord&) const = default;
};

std::string formatState(const StateRecord& rec);
bool readState(const std::string& text, StateRecord* out, std::string* why);

// Reversed faults of the trace walk (tests/server/handover_walk.cpp), matching `Bug` in models/handover/Handover.tla;
// never set outside tests.
enum class Fault {
    None,
    NoLock,
    NoSync,
    InMemoryOnly,
    OverwritePrev,
    NoRollback,
    StopCuts,
    AllowUntested,
    ServeBroken,
    CutAtDeadline,   // the walk's server exits at its deadline whatever runs (the server before no-interrupt)
    AgentsIgnored,   // the walk's server counts only the open turn (Drivers::busy before no-interrupt)
    DeferStops,      // a handover without --interrupt stops a server whose drain was withdrawn
    HoldLockStart,   // a start the launch agent took is awaited under the handover lock (the code before 2026-11-29)
    StopMarks,       // the code before 2026-11-29: a handover's stop leaves supervise/stopped (the server's `stop` writes it),
                     // nothing clears it before the start, and the supervisor honours it over an unfinished handover
    // The swap's witnesses (Handover.tla swap_*). SwapToOlder: the handover asks a swap whatever the target's formats
    // (and the walk's server takes it, as one with no target check). The rest are the walk's server only: SwapDrops
    // ends the drivers it is handed, SwapResends writes the open turn's prompt again, SwapAsPerson re-applies each
    // session's settings (a harness shows them as the person's).
    SwapToOlder,
    SwapDrops,
    SwapResends,
    SwapAsPerson,
    InterruptSwaps,  // a handover with --interrupt asks a swap (the code before 2026-11-30; interrupt_swaps)
    StarterUnread,   // a handover goes on when the launch agent's supervisor cannot read the target (before 2026-11-30)
    AwaitSupersededFails,  // the code before 2026-11-30: a handover the launch agent finished, superseded by a later one
                           // before it looked, reported as failed (await_superseded_fails)
};

// Seam over layer 2 (`Builds`) so unit tests run in memory without touching disk.
class PlacementPort {
public:
    virtual ~PlacementPort() = default;
    virtual int active(std::string* current, std::string* previous, builds::Result& r) = 0;
    virtual int checkSwitch(const std::string& hash, builds::Result& r, bool allowUntested) = 0;
    virtual int makeCurrent(const std::string& hash, builds::Result& r, bool allowUntested) = 0;
    virtual int rollback(const std::string& hash, builds::Result& r) { return makeCurrent(hash, r, false); }
    // Whether the placed build `hash` takes a swap (its formats state server-swap: server/swap.h takesSwap), the
    // target's half of Handover.tla Swappable. A port that cannot tell says no, and the server is drained.
    virtual bool takesSwap(const std::string& hash) {
        (void)hash;
        return false;
    }
};

enum class DrainReply {
    Accepted,        // the server answered `OK` to `drain`
    UnknownRequest,  // a server from before `drain` answered `ERROR unknown request;...`
    Closed,          // the server closed or vanished before answering
    Failed,          // an unexpected socket or protocol failure
};

enum class SwapReply {
    Accepted,        // the server answered `OK` to `swap <hash>`: it swaps at its swap point (and drains until then)
    Refused,         // it answered `ERROR <why>; draining instead`: the target is not one it swaps to, and it drains
    UnknownRequest,  // a server from before the swap answered `ERROR unknown request;...`
    Closed,          // the server closed or vanished before answering
    Failed,          // an unexpected socket or protocol failure
};

enum class StartReply {
    Waiting,    // child started (or starting); poll `probe` again
    Failed,     // child exited non-zero, could not be spawned, or `limit_ms` elapsed without SERVING
    Delegated,  // the launch agent was kickstarted: its supervisor starts the server once the handover lock is free
};

// Seam over the running server's control socket and process launch so unit tests and trace walks run without real
// sockets, processes or sleeps.
class ServerPort {
public:
    virtual ~ServerPort() = default;
    virtual store::Status probe(ServerSeen* out) = 0;
    virtual DrainReply requestDrain(std::string* why) = 0;
    // `swap <hash>` (docs/builds.md "The swap"). A port with no swap (the walks' and tests' older fakes) answers as a
    // server from before it.
    virtual SwapReply requestSwap(const std::string& hash, std::string* why) {
        (void)hash;
        (void)why;
        return SwapReply::UnknownRequest;
    }
    // Whether the supervisor that will start `hash` (the launch agent's, when a start is handed to one) can read it:
    // its own build's `builds verify <hash>` passes. False, with why, when it cannot: an older supervisor finds a newer
    // build damaged and halts, and nothing serves (Handover.tla Inspect, witness HStarterUnread). A port with no such
    // supervisor says yes.
    virtual bool starterReads(const std::string& hash, std::string* why) {
        (void)hash;
        (void)why;
        return true;
    }
    // Whether the process `pid` still runs: a swapping server's, while its socket is away for the exec.
    virtual bool alive(pid_t pid) {
        (void)pid;
        return false;
    }
    virtual store::Status stop() = 0;
    virtual StartReply stepStart(const std::string& expectedBuild, std::uint64_t elapsed_ms, std::uint64_t limit_ms,
                                 std::string* why) = 0;
    virtual void keepStarted() = 0;
    virtual void abortStarted() = 0;
};

struct Options {
    // Called before each step (matching `pc` in Handover.tla: lock, settle, clean, inspect, wswitch, sswitch, switch,
    // wdrain, sdrain, drain, drain_wait, wstart, sstart, start, wrollback, srollback, rollback, start_rb, clear, sclear,
    // unlock, await),
    // and with "idle" when the command ends.
    std::function<void(const std::string& step)> hook;
    std::function<std::uint64_t()> now_ms;
    std::function<void(std::uint64_t)> sleep_ms;
    std::uint64_t lock_wait_ms = kLockWaitMs;
    std::uint64_t start_wait_ms = kStartMs;
    std::uint64_t drain_wait_ms = kDrainWaitMs;
    std::uint64_t agent_wait_ms = kAgentWaitMs;
    std::uint64_t poll_ms = kPollMs;
    std::uint64_t interrupt_grace_ms = kInterruptGraceMs;
    std::string test_fs_type;
    bool test_locks_ignored = false;
    bool lock_already_held = false;
    pid_t* adopted_pid_out = nullptr;
    Fault fault = Fault::None;
    // How a start reaches launchd (server/launch_agent.h); unset: the real one for $HOME.
    std::optional<launch::Seam> launch;
    // `nexus-server install` (server/install.h): wraps the ports `command` builds, so that a swap is asked only of a
    // server under the service manager and a start never forks a server. Unset: the ports as built.
    std::function<std::unique_ptr<PlacementPort>(std::unique_ptr<PlacementPort>)> wrap_placement;
    std::function<std::unique_ptr<ServerPort>(std::unique_ptr<ServerPort>)> wrap_server;
};

struct Result {
    int exit = kExitOk;
    std::vector<std::string> out;
    std::vector<std::string> err;
};

// The handover state machine over `fs`, `placement`, and `server`.
class Handover {
public:
    Handover(store::Fs& fs, PlacementPort& placement, ServerPort& server, std::string handoverDir,
             Options options = {});
    ~Handover();
    Handover(const Handover&) = delete;
    Handover& operator=(const Handover&) = delete;

    // Hands over to placed build `hash`: switches `builds/active`, drains the running server, starts `hash`, and rolls
    // back to `previous` if `hash` fails to reach SERVING within `start_wait_ms`. A drain the server withdraws (work
    // outlasted its deadline) defers the handover: `builds/active` goes back to the build still serving and nothing is
    // stopped (kExitDeferred), unless `interrupt` (`--interrupt`, the operator's override) stops it then.
    int to(const std::string& hash, Result& r, bool interrupt = false);
    // Finishes any interrupted handover in `handover/state`, or ensures `builds/active`'s current build is serving.
    int resume(Result& r);
    // Reports `handover/state`, `builds/active`, and the running server without changing anything.
    int status(Result& r);

    const std::string& phase() const { return phase_; }
    bool holdsLock() const { return locked_; }

    struct Run;

private:
    friend struct Run;
    store::Fs& fs_;
    PlacementPort& placement_;
    ServerPort& server_;
    std::string handoverDir_;
    Options options_;
    std::string phase_ = "idle";
    bool locked_ = false;
};

std::unique_ptr<PlacementPort> makeBuildsPlacement(const std::string& serverDir,
                                                   const builds::Options& options = {});
std::unique_ptr<ServerPort> makePosixServerPort(const std::string& serverDir,
                                                const std::function<std::uint64_t()>& now_ms = {},
                                                const std::function<void(std::uint64_t)>& sleep_ms = {},
                                                pid_t* adopted_pid_out = nullptr,
                                                const launch::Seam& launch = {});

// `nexus-server handover [<hash>|resume|status|help]`: exit status as above.
int command(const std::string& serverDir, const std::vector<std::string>& args, const Options& options, Result& r);
std::string help(const std::string& verb);

} // namespace nexus::server::handover
