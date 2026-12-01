// Install (docs/builds.md "Install"; docs/roadmap.sexp `install-command`; models/Install.tla): one command that puts a
// tested build in place of the running server and leaves it serving under the service manager, from any session.
//
//   nexus-server install <build-dir|hash> [--evidence <file>] [--interrupt] [--dir DIR]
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
//   rollback  a confirm that fails swaps back to the build that served before, and exits 5 with why. Only a swap: a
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
constexpr int kExitRolledBack = 5;  // the target did not serve, or failed the confirm: the build before serves again
constexpr int kExitDeferred = 6;    // work outlasted the drain: nothing was cut, the old build serves on

constexpr std::uint64_t kSupervisorEndMs = 10'000;   // an outside supervisor's wait for SIGTERM before SIGKILL
constexpr std::uint64_t kPollMs = 50;

// `processes` on the control socket (server.cpp): the server's process, its session, and its drivers and services.
//   pid <n>
//   session login|background
//   driver <session> <pid>
//   service <name> <pid>
//   OK
struct Processes {
    pid_t pid = 0;
    std::string session;                     // "login": the login session (its keychain readable); else "background"
    std::map<std::uint64_t, pid_t> drivers;  // session id -> driver process
    std::map<std::string, pid_t> services;   // service name -> its helper's process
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
    // manager knows; unset, the engine reads it off the build of the job's process (Os::exe).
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
    EndLiveSup,      // a supervisor is ended, and the job started, while the server's process still runs (the code
                     // before 2026-11-30 21:41; with a lost swap answer, Install.tla swap-gap-cold)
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
    Fault fault = Fault::None;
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
};

class Engine {
public:
    Engine(std::string serverDir, std::string home, Manager& manager, Os& os, Control& control, HandoverRun handover,
           Options options = {});

    // Installs the placed build `hash` (check has placed it): find, inspect, handover, confirm, rollback.
    int run(const std::string& hash, Result& r);

    // The start a handover asks for (its wrapped ServerPort::stepStart): ends an outside supervisor, whose server has
    // drained by now, then starts the manager's job. Never forks. False with why, and false, ending nothing, while the
    // server's process seen before the handover still runs (serverStillRuns).
    bool startThroughManager(std::string* why);
    // Whether the process of the server seen serving before the handover still runs. Its socket away is not its end:
    // a swap's exec closes the socket and keeps the process, and a supervisor ended then takes the swapped server with
    // it (the studio, 2026-11-30 21:41; models/Install.tla StopSup, SwapNeverCold).
    bool serverStillRuns();
    // Whether the handover may ask a swap (its wrapped PlacementPort::takesSwap): not of a server outside the manager,
    // and not under a supervisor from before the swap.
    bool swapAllowed() const {
        return (!before_.outside || options_.fault == Fault::SwapOutside) &&
               (before_.staleSupervisor == 0 || options_.fault == Fault::SwapStale) &&
               (!options_.interrupt || options_.fault == Fault::InterruptSwaps);
    }
    // Whether the job's supervisor keeps a swapped server (Job::keepsSwap, else its process's build states
    // supervise-swap). False with why.
    bool supervisorKeepsSwap(const Job& job, std::string* why);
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

// `nexus-server install <build-dir|hash> [--evidence <file>]` and `install help`.
int command(const std::string& serverDir, const std::string& home, const std::vector<std::string>& args, Result& r);
std::string help();

} // namespace nexus::server::install
