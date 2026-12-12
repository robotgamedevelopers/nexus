// Install (docs/builds.md "Install"; docs/roadmap.sexp `install-command`; models/Install.tla): one command that puts a
// tested build in place of the running server and leaves it serving under the service manager, from any session.
//
//   nexus-server install <build-dir|hash> [--evidence <file>] [--interrupt] [--force] [--dir DIR]
//
// The steps (the model's pc):
//   check     a tree is placed (builds place, with its evidence; refused untested), a hash must be placed and tested
//   find      the service manager's job for DIR: the launch agent in gui/<uid> (macOS) or the systemd user unit
//             (Linux), whose job is `nexus-server supervise`; refused when there is none
//   inspect   the running server (`status`, `processes`): its process, its drivers and services, and whether it runs
//             under that job (its process is the job's, or the job's child) or outside it (`repair`)
//   handover  `handover <target>` with two of its ports wrapped: a swap is asked only when the server runs under the
//             job (a swap keeps the process, and a process outside the job would stay outside) and the job's
//             supervisor keeps a swapped server (its build states supervise-swap: an older one drains the swapped
//             server as stale, and kills it with its work at the drain's deadline); and a start never forks a server:
//             an outside supervisor, or the job's own from before the swap, is first ended (the server is down by
//             then: it drained at a quiet point), then the job is started (`launchctl kickstart` without -k, `systemctl --user start`), and its
//             supervisor finishes the handover (Handover.tla Await). The job's supervisor is ended there too when it
//             runs another build than the target (it might not read the target's files: the studio, 2026-11-30, an
//             older supervisor found the target damaged and halted), and always with --interrupt, so the target is
//             started by a supervisor of its own build
//   --interrupt  the operator's override: never a swap; a drain whose work outlasts the handover's interrupt grace
//             has that work stopped (handover --interrupt), and the job starts the target under a fresh supervisor
//   confirm   SERVING on the target, not draining; its process under the job; its session the login session
//             (`processes` says `session login`); after a swap, the same process and every driver and service that
//             was up before under the same process
//   canary    each AI's driver of the target build, started fresh from <dir>/builds/<target>/ (never the drivers the
//             server adopted through a swap, which still run the build before's code until each retires), lists its
//             tools and passes its health check with no provider call (`--check`, docs/driver-protocol.md). An AI
//             that was ready on the build before (the same check, run on it before the handover) and is not on the
//             target is named, with why, in one line, and the install rolls back, unless --force (Emma, 2026-12-01: a
//             tool schema Antigravity refused shipped, and every one of her sessions ended before its first turn)
//   rollback  a confirm or canary that fails swaps back to the build that served before, and exits 5 with why. Only a swap: a
//             server that serves and cannot be swapped back (outside the job, under a supervisor from before the swap,
//             or the build before takes no swap) is left serving the target, nothing stopped, and install exits 1
//             saying so. Only when no server serves at all does the job start the build before.
//
// install never starts a server itself: the server is always the service manager's child, or the same process after
// a swap. So it is safe from ssh or an AI's room, whose sessions cannot read the login keychain.

#pragma once

#include "server/drain.h"
#include "server/handover.h"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

namespace nexus::server::install {

constexpr int kExitOk = 0;          // installed: the target serves under the service manager, confirmed
constexpr int kExitFailed = 1;      // a filesystem, OS or tool call failed, or the confirm and its rollback failed
constexpr int kExitUsage = 2;       // the command line does not read
constexpr int kExitRefused = 3;     // untested, not placed, formats, no service manager job for DIR
constexpr int kExitBusy = 4;        // another handover held the lock for the whole wait
constexpr int kExitRolledBack = 5;  // the target did not serve, or failed the confirm or the canary: the build before serves again
constexpr int kExitDeferred = 6;    // work outlasted the drain: nothing was cut, the old build serves on

constexpr std::uint64_t kSupervisorEndMs = 10'000;   // an outside supervisor's wait for SIGTERM before SIGKILL
constexpr std::uint64_t kPollMs = 50;

// `processes` on the control socket (server.cpp): the server's process, its session, and its drivers and services.
//   pid <n>
//   session login|background
//   driver <session> <pid>
//   service <name> <pid>
//   retired <session> <pid>
//   OK
// A `retired` line names a driver this server adopted through a swap, of the build before, and retired at its idle
// point (Supervisor::retireStale): ended at a quiet point by the server's own rule, its work cut by nothing, its next
// prompt starting a driver of this build. The confirm takes it as carried through the swap (models/Install.tla
// Confirm, witness retired-lost; the studio, 2026-12-02: aurora's idle driver read as lost, the install rolled back).
// A server with none writes no such line, so the answer reads as it did before.
struct Processes {
    pid_t pid = 0;
    std::string session;                     // "login": the login session (its keychain readable); else "background"
    std::map<std::uint64_t, pid_t> drivers;  // session id -> driver process
    std::map<std::string, pid_t> services;   // service name -> its helper's process
    std::map<std::uint64_t, pid_t> retired;  // session id -> its adopted driver, retired at idle by this server
    // The sessions the store holds closed (archived with Command-W, or closed): a driver of one that ended was ended by
    // the person's close, not by the install (Install.tla Confirm, witness archived-lost; an archive pressed between
    // the inspect and the swap point once failed the confirm and rolled a good build back).
    std::set<std::uint64_t> closed;
    bool operator==(const Processes&) const = default;
};
std::string formatProcesses(const Processes& p);
bool readProcesses(const std::string& text, Processes* out, std::string* why);

// The session this process runs in: "login" where its login keychain is readable (macOS: its security session has
// graphic access, the session of the person's login; Linux: it runs under the person's systemd user manager,
// user@<uid>.service), else "background" (ssh, a cron job, a room's shell: macOS's Background session, whose
// keychain is locked).
std::string thisSession();

// The service manager's job that runs the server for a directory.
struct Job {
    std::string kind;        // "launchd" or "systemd"
    std::string name;        // gui/<uid>/<label>, or <unit>.service
    bool loaded = false;     // known to the manager (a plist loaded in gui/<uid>, a unit file loaded)
    bool supervises = false; // its program is `nexus-server supervise` (it finishes a handover's start)
    pid_t pid = 0;           // its process while it runs, else 0
    // Whether its supervisor keeps a swapped server (its build states supervise-swap: server/swap_format.h), when the
    // manager knows; unset, the engine reads it off the build of the job's process (Os::exe or the live supervisor report).
    std::optional<bool> keepsSwap;
};

// `systemctl --user show <unit> -p LoadState -p MainPID -p ExecStart` read into `out`: loaded, its process, and whether
// its ExecStart is `nexus-server supervise`. False when no LoadState line is there.
bool readSystemdShow(const std::string& text, Job* out);

class Manager {
public:
    virtual ~Manager() = default;
    // The job for the server directory, or nothing when no job of the manager names it.
    virtual std::optional<Job> find(std::string* why) = 0;
    // Starts the job if it is not running (never restarts one that is: its supervisor would stop the server).
    virtual bool start(std::string* why) = 0;
};

// The process table, read and signalled.
class Os {
public:
    virtual ~Os() = default;
    virtual pid_t parent(pid_t pid) = 0;                       // 0 when it cannot be read (gone)
    virtual bool alive(pid_t pid) = 0;
    virtual std::vector<std::string> args(pid_t pid) = 0;      // its command line, empty when it cannot be read
    virtual bool signal(pid_t pid, int sig) = 0;
    // The path of its executable (the file it runs, links resolved), empty when it cannot be read.
    virtual std::string exe(pid_t pid) {
        (void)pid;
        return std::string();
    }
    // Optional live build report for a job whose executable path cannot be read.
    virtual std::string supervisorBuild(const std::string&, pid_t) { return {}; }
};

// The running server, through its control socket.
class Control {
public:
    virtual ~Control() = default;
    virtual store::Status status(ServerSeen* out) = 0;
    // `processes`: false with `*known` false for a server from before it, and with why for a failure.
    virtual bool processes(Processes* out, bool* known, std::string* why) = 0;
};

// What the engine asks of the handover: `handover <hash>` through ports wrapped by the engine (allowSwap false: never
// ask a swap; interrupt: `--interrupt`, stop work that outlasts the drain's grace). The real one is handover::command;
// the trace walk's is its own.
using HandoverRun = std::function<int(const std::string& hash, bool allowSwap, bool interrupt,
                                      std::vector<std::string>* out, std::vector<std::string>* err)>;

// One AI's readiness by the canary: its name, whether its driver of the build checked is ready, and why not; and,
// when its check could not be run at all on that build (a verified Claude AI whose build's helper was refused:
// server/ai_check.h canaryOfBuild), why, naming the build. Such an AI is not ready, and install names it in its
// output ("not checked before on <build>", uncheckedLines), never drops it from the comparison silently.
struct AIReady {
    std::string name;
    bool ready = false;
    std::string reason;
    std::string unchecked{};
    bool operator==(const AIReady&) const = default;
};

// The lines install writes for the AIs a canary could not check on `build` (AIReady::unchecked), one per cause:
// "canary: <ai>, <ai> not checked <when> on <build>: <why>"; none when every AI was checked. `when` is "before" for
// the build that served before the install, "after" for the target.
std::vector<std::string> uncheckedLines(const std::vector<AIReady>& ais, const std::string& build, const std::string& when);

// The line install writes when the canary's pass on the build before found no AI ready, so nothing is compared and the
// target cannot be refused by the canary (a 0-of-0 pass is said, never silent): "canary: no AI was ready before on
// <build>, so nothing was compared: <ai>: <why>; ..." or, with none configured, "canary: no AI is configured on
// <build>, so nothing was compared". Empty when an AI was ready before. The install's exit is unchanged by it.
std::string nothingComparedLine(const std::vector<AIReady>& before, const std::string& build);

// The canary's port: each AI's driver of the placed build (its hash) started fresh (from <dir>/builds/<build>/, never
// a running driver), its tools listed and its health check passed, with no provider call; each AI's readiness in
// *ais. False with why when it could not be run at all (the AIs or the drivers file do not read). The real one is
// server.cpp's canaryReadiness (main.cpp); the unit tests and the walk answer from their worlds.
using Canary = std::function<bool(const std::string& build, std::vector<AIReady>* ais, std::string* why)>;

// The AIs ready on the build before and not on the target, each "<name>: <why>", in the order of after; an AI the
// target adds, or one not ready before either, is never counted.
std::vector<std::string> lostReadiness(const std::vector<AIReady>& before, const std::vector<AIReady>& after);

// The drivers file's text with every path through the stable link (<serverDir>/current/...) pinned to the placed build
// (<serverDir>/builds/<build>/...): the canary starts that build's drivers whichever build is current. A path outside
// the server directory (the drivers' Python environment, a harness's program) is left as it is.
std::string pinDriversToBuild(const std::string& text, const std::string& serverDir, const std::string& build);

// Reversed faults for the trace walk (tests/server/install_walk.cpp), matching Fault in models/Install.tla; never set
// outside tests.
enum class Fault {
    None,
    SwapOutside,   // a swap asked of a server that runs outside the manager (it stays outside)
    EarlyStop,     // the outside supervisor ended before its server drained (its SIGTERM stops the server and the work)
    NoConfirm,     // the handover's word taken as the install's: no confirm
    SwapStale,     // a swap asked under a supervisor from before the swap (it drains the swapped server as stale)
    RollbackStop,  // a rollback that cannot swap hands over anyway (a drain and a start, or the supervisor's kill)
    InterruptSwaps,  // --interrupt asks a swap (the code before 2026-11-30)
    KeepUnreader,    // the job's supervisor of another build is kept to start the target (the code before 2026-11-30)
    NoCanary,        // the confirm's word taken: no canary (the code before 2026-12-01)
    CanaryAdopted,   // the canary asks the drivers the server runs, which after a swap are the adopted, old ones
    RetiredLost,     // the confirm reads an adopted driver retired at idle as one that did not go on (before 2026-12-02)
    RollbackRestart, // a swap back ends the job's supervisor of another build than the target (before 2026-12-02)
    ArchivedLost,    // the confirm reads a driver whose session the person archived during the install as lost
};

struct Options {
    // Called after each step with its outcome (the model's next pc): inspected, handed, drained-sup, drained,
    // started, confirmed, rollback, rolled-back, deferred, refused, failed.
    std::function<void(const std::string& event)> hook;
    std::function<std::uint64_t()> now_ms;
    std::function<void(std::uint64_t)> sleep_ms;
    std::uint64_t supervisor_end_ms = kSupervisorEndMs;
    // The session the confirm wants the server in: "login" (its keychain readable). The functional test, run from ssh
    // or a CI job where no login session exists, names its own session (the server is its child).
    std::string session = "login";
    // Whether the placed build `hash` states `format <name>` at `version` or later; unset, its formats file under the
    // server directory is read. The unit tests and the walk answer it from their worlds.
    std::function<bool(const std::string& hash, const char* name, std::uint32_t version)> build_states;
    // `install --interrupt`: never a swap, work that outlasts the drain's grace is stopped, and the job's supervisor is
    // ended once its server has gone.
    bool interrupt = false;
    // The canary (Canary above); unset, every AI is taken as ready on both builds (the unit tests of other steps).
    Canary canary;
    // `install --force`: the target is kept even when the canary finds an AI it stops, saying which.
    bool force = false;
    Fault fault = Fault::None;
    // The handover's server port as installPlaced runs it, wrapped beneath install's own (the functional test's: a
    // server whose loop is held past the socket's timeout at a swap, as the studio's was on 2026-12-02). Unset, as is.
    std::function<std::unique_ptr<handover::ServerPort>(std::unique_ptr<handover::ServerPort>)> wrap_server;
};

struct Result {
    int exit = kExitOk;
    std::vector<std::string> out;
    std::vector<std::string> err;
};

// What inspect saw of the running server.
struct Before {
    bool serving = false;
    std::string build;
    pid_t pid = 0;
    bool known = false;          // it answered `processes`
    Processes processes;
    bool outside = false;        // it runs outside the manager's job (install repairs that)
    pid_t outsideSupervisor = 0; // its parent, when that is a `nexus-server supervise` for this directory
    pid_t staleSupervisor = 0;   // the job's supervisor, when its build does not keep a swapped server
    std::string staleWhy;        // why it does not
    pid_t otherSupervisor = 0;   // the job's supervisor, when it runs a build not the target, or with --interrupt
    std::string otherWhy;        // which
    bool canaryRan = false;      // the canary ran on the build before
    std::vector<AIReady> ready;  // and each AI's readiness on it
    std::string canaryWhy;       // why it could not run, else empty
    // The sessions whose adopted driver the target retired at idle after the swap (the confirm's `retired` lines).
    std::vector<std::uint64_t> retiredAtIdle;
    std::vector<std::uint64_t> closedDuring;   // sessions archived during the install: their drivers ended by the close
};

class Engine {
public:
    Engine(std::string serverDir, std::string home, Manager& manager, Os& os, Control& control, HandoverRun handover,
           Options options = {});

    // Installs the placed build `hash` (check has placed it): find, inspect, handover, confirm, rollback.
    int run(const std::string& hash, Result& r);

    // The start a handover asks for (its wrapped ServerPort::stepStart): ends an outside supervisor, whose server has
    // drained by now, then starts the manager's job. Never forks. False with why.
    bool startThroughManager(std::string* why);
    // Whether the handover may ask a swap (its wrapped PlacementPort::takesSwap): not of a server outside the manager,
    // and not under a supervisor from before the swap.
    bool swapAllowed() const {
        return (!before_.outside || options_.fault == Fault::SwapOutside) &&
               (before_.staleSupervisor == 0 || options_.fault == Fault::SwapStale) &&
               (!options_.interrupt || options_.fault == Fault::InterruptSwaps);
    }
    // Whether the job's supervisor keeps a swapped server (Job::keepsSwap, else its process's build states
    // supervise-swap). False with why.
    bool supervisorKeepsSwap(const Job& job, const std::string& hash, std::string* why);
    // The placed build a process runs (its file under <dir>/builds/<hash>/, links resolved), else empty.
    std::string buildOf(pid_t pid);
    // Whether the placed build `hash` states `format <name>` at `version` or later.
    bool buildStates(const std::string& hash, const char* name, std::uint32_t version);
    // Whether the server `pid` runs under the manager's job `job`.
    bool underJob(pid_t pid, const Job& job);
    const Before& before() const { return before_; }

private:
    void emit(const char* event);
    bool inspect(const Job& job, const std::string& target, Result& r);
    bool endSupervisor(pid_t* sup, const char* what, std::string* why);
    bool confirm(const std::string& target, const Job& job, std::vector<std::string>* problems);
    // The canary on the target, after the confirm passed: false with the lines that say why it is not kept.
    bool canary(const std::string& target, bool swapped, std::vector<std::string>* problems, Result& r);
    // Back to the build before, after a confirm or canary refused the target.
    int rollback(const std::string& hash, const std::optional<Job>& now, Result& r);
    std::uint64_t now() const;
    void pause(std::uint64_t ms) const;

    std::string serverDir_;
    std::string home_;
    Manager& manager_;
    Os& os_;
    Control& control_;
    HandoverRun handover_;
    Options options_;
    Before before_;
};

// The real ones for a server directory under `home`.
std::unique_ptr<Manager> makeManager(const std::string& serverDir, const std::string& home);
std::unique_ptr<Os> makeOs();
std::unique_ptr<Control> makeControl(const std::string& serverDir);

// Install of the placed, tested build `hash` (check done): the real process table, control socket and handover, with
// `manager` as the service manager (command's is makeManager's; the functional test's is its own process).
int installPlaced(const std::string& serverDir, const std::string& home, const std::string& hash, Manager& manager,
                  Result& r, Options options = {});

// `nexus-server install <build-dir|hash> [--evidence <file>] [--interrupt] [--force]` and `install help`, with
// `canary` the canary's port (main.cpp: server.cpp canaryReadiness).
int command(const std::string& serverDir, const std::string& home, const std::vector<std::string>& args, Result& r,
            Canary canary = {});
std::string help();

} // namespace nexus::server::install
