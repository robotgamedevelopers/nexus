// The AI health check: whether each AI the server holds can run, found before any prompt, so that its tab's state
// cursor shows red and the server's log, the reload's reply and check-ais say why, with the one action that fixes it
// (docs/accounts.md, "Is each AI ready?").
//
// For each AI the server holds (ais.json) it looks, in order, at what a session's start needs, and stops at the first
// thing missing:
//   - its instance is on this machine;
//   - the drivers file gives it a driver: its `ai` line's harness, or else its account's provider, and that harness's
//     `driver` line;
//   - it has an account when its driver takes one;
//   - the driver's program, and the harness binary its line names (`--binary`), are there and executable;
//   - its directory is not one a limited AI may not work in, is there, and can be listed by nexus-server's own
//     process (on macOS, under privacy: a folder on another volume, or Documents, needs a grant to nexus-server);
//   - its account is signed in;
// and then it starts the AI's driver line as a session's start would (its account bound, `--cwd`, `--limit cwd` and
// `--keep-out` when limited, `--no-sandbox` for the admin), with `--check` and no input (docs/driver-protocol.md, "Checking that a driver can
// start"): the AI launcher reads the AI's definition and home, and the driver checks its arguments, the startup
// context, the login, the directory, the limit and the harness binary without reaching a model, then says `ready` or
// the error. The hello's features are checked against the AI's settings (a limited AI needs "limit").
//
// The verdicts go to the book (server/ai_readiness.h, models/AIReadiness.tla) and from it to the windows (the AIs'
// readiness, sync::ServerAI) and to `nexus-server check-ais`.
//
// What is pure here (the subjects, the checks before a start, the probe's arguments, the judgement of its output) takes
// its files through FileLook and its processes through ProbeHost, so the unit tests run with neither.

#pragma once

#include <sys/types.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "accounts/registry.h"
#include "server/ai_readiness.h"
#include "server/driver_table.h"

struct pollfd;

namespace nexus::server::health {

// The longest a driver started with --check may take to say ready or why not before it is ended and the AI shown not
// ready. A judgement, not measured: a driver and the AI launcher start in a second or two, and the harness's own
// no-model start (`--version`) has ten seconds inside the driver; past twenty, a person would be waiting on it.
constexpr Millis kProbeMs = 20 * 1000;
// The most checks that run at once: each is one short process.
constexpr std::size_t kProbesAtOnce = 3;
// The most of a probe's output kept (its hello and one error are far smaller); the rest is read and dropped.
constexpr std::size_t kProbeOutputBytes = 64 * 1024;

// What one AI's check looks at, from the files and the server's state as they are now.
struct Subject {
    std::string name;
    std::string harness;            // the drivers file's `ai` line's, else its account's provider; empty: none
    bool harnessFromAccount = false;
    std::vector<std::string> command;   // its harness's driver line, placeholders filled, --account bound
    std::string driverProblem;      // why it has no driver (empty: it has one)
    std::string cwd;                // where its sessions work: its default instance's directory, else the line's
    bool defaultDir = false;        // cwd is the default home made for it (defaultHome): the server makes it
    std::string instanceMachine;    // its default instance's machine (empty: no instance)
    bool here = true;               // its default instance is on this machine (or it has none)
    std::string account;            // the account its sessions run on (World::sessions); with none, the account a new
                                    // session starts on: its default, else its first linked
    std::string accountProvider;
    bool accountSignedIn = false;
    std::uint64_t outUntil = 0;     // its account is out of credits until then, Unix seconds (World::outUntil); 0: not
    std::string unreachable;        // its harness could not reach its provider: the cause (World::unreachable); empty: not
    bool takesAccount = false;      // its driver line passes --account
    bool limited = true;            // accounts::limitedFor
    std::vector<std::string> keepsOut;
    std::vector<std::string> oldHomes;  // as ais.json lists them; which can be read now is the look's to find (reads)
    std::vector<std::string> reads;     // its old homes, read only (home.h oldHomesReadable): --read-dir when limited
    std::string accountEmail;       // a Claude account with a configured email: verified (Drivers::resolve)
    // Its account is a verified Claude login and the check's helper was refused (World::verifiedHelperRefused): why.
    // Not ready for it (before), never checked without its verified login.
    std::string helperRefused;
    bool admin = false;            // admin (isAdmin, server/driver_table.h), never limited: started with --no-sandbox
};

// What the server knows to build each subject: the accounts and AIs it holds, the drivers file, which accounts are
// signed in, and where this machine and its files are.
struct World {
    const accounts::Registry* registry = nullptr;
    DriverTable table;
    std::string tablePath;          // the drivers file's path, for the fixes
    std::set<std::string> signedIn;
    // The open sessions, oldest first: each one's AI and the account it runs on. An AI with a session is judged by
    // the account its sessions use (the newest one on a signed-in account, else its newest session's), not by its
    // row's default, which a session moved off when that account was signed out.
    std::vector<std::pair<std::string, std::string>> sessions;
    std::string machine;            // this server's machine (serverMachine)
    std::string hostName;
    std::string home;               // $HOME
    std::string verifiedHelper;     // as Drivers::Options: a verified Claude account's start takes them
    std::string authClaude;
    // Why the helper of the build checked was refused (builds::helperOfBuild, helperOfPlacedBuild), with verifiedHelper
    // empty: an AI on a verified Claude account is then not ready, saying so (Subject::helperRefused), and never
    // checked without --verified-helper, which would ask its driver about another login than the one it runs on.
    std::string verifiedHelperRefused;
    // Each account out of credits with a reset time ahead, Unix seconds (Drivers::outUntil, the credits book): an AI
    // on one is out of credits until then (before), never called signed out for it.
    std::map<std::string, std::uint64_t> outUntil;
    // Each account whose harness could not reach its provider on its last turn, with the driver's cause
    // (Drivers::unreachable): an AI on one can't reach its provider (before), never called signed out for it.
    std::map<std::string, std::string> unreachable;
    // The caller runs each look off its own loop: subjects() then opens no directory of an AI's (readOldHomes is the
    // look's). False, the old homes are read at once.
    bool looksLater = false;
};

// Every AI the registry holds, in its order, as a subject.
std::vector<Subject> subjects(const World& world);
// Finds which of the subject's old homes can be read now (reads). Opens its home and looks at each: the look's thread.
void readOldHomes(Subject& s, const std::string& home, const accounts::Registry& registry);
// A subject's inputs as one string: a change of it is a change the book is told of (ReadinessBook::changed).
std::string fingerprint(const Subject& subject);

// The default home of an AI added with no directory of its own: ~/NexusWorkspaces/<name>, on the internal disk, where
// a normal Mac lets nexus-server's drivers read and write without a privacy grant (docs/accounts.md).
std::string defaultHome(const std::string& home, const std::string& name);

// The default home of an AI that has it and lacks it, made (owner only, with any parent missing): the server does so
// before checking, so an AI added with every default works as added. Only that one path, never another directory of
// the person's. True when it made it.
bool makeDefaultHome(const Subject& subject);

// What a path is to macOS privacy, for the fix that names the grant.
enum class Place { Ordinary, OtherVolume, NetworkVolume, ProtectedFolder };

// What macOS privacy has recorded for the server's process and a place: granted, refused, or nothing yet. Nothing yet
// is the case that puts up a prompt at the first access (t-fa-subagent-cwd, docs/builds.md "The privacy grant").
enum class Grant { Granted, Refused, Unasked };

// The files, as nexus-server's own process sees them (macOS privacy judges each access by the responsible process,
// so this is looked at from the server, never from another program).
class FileLook {
public:
    virtual ~FileLook() = default;
    virtual int listable(const std::string& dir) = 0;      // 0, or the errno opening and reading it gave
    virtual int executable(const std::string& path) = 0;   // 0, or the errno (ENOENT, EACCES...)
    // Never opens anything inside the path: a volume is told by its mount point under /Volumes, so finding the place
    // asks macOS privacy nothing.
    virtual Place place(const std::string& path) = 0;
    // Asked of macOS privacy without a prompt (a preflight): Full Disk Access, else the place's own grant.
    virtual Grant privacy(const std::string& path, Place place) = 0;
    virtual bool mac() const = 0;
};
FileLook& realFiles();

// The verdict found before anything is started, or none when the driver should be started to tell. On macOS a
// directory the AI is given (its work directory and its old homes) in a place macOS privacy guards is not opened, and
// the driver not started, until the server's grant is there: the first access with no grant would put up macOS's
// prompt, for the server's own check or for the driver, its shell or a sub-agent, all of which macOS holds the server
// responsible for. So the AI is not ready, with the grant to make, and no prompt ever comes up.
std::optional<Verdict> before(const Subject& subject, FileLook& files, const std::string& home,
                              const std::string& tablePath, const std::string& serverPath);

// The longest the look before a start (before(), above) may take before the server answers without it. The look opens the
// AI's directory, and an open can wait for as long as a person does: macOS holds every new access to a volume while any
// program's privacy dialog for that volume is up (Studio, 2027-01-01: a build tool's dialog held the server's open on its
// own loop, so it answered nothing, and each start was ended at 30 s as not serving, for ten minutes). A judgement, not
// measured: a look takes milliseconds, and ten seconds is within the supervisor's thirty.
constexpr Millis kLookMs = 10 * 1000;

// Where the looks run: each off the server's loop.
class LookHost {
public:
    virtual ~LookHost() = default;
    // Runs `work` once, elsewhere, and returns at once. False with why when it cannot be started.
    virtual bool run(std::function<void()> work, std::string* why) = 0;
};
// A thread per look, never joined: one held in the kernel cannot be ended, and goes with the process.
LookHost& lookThreads();

// The looks before a start, each for one ticket, off the server's loop (models/HealthLook.tla, bound by
// tests/model/health_look_walk.cpp). Every look started is answered: with what it found, or at its deadline with "timed
// out", which says nothing of the AI (timedOut, as a probe's). One past its deadline is left where it is held, and no
// other is started for that AI and directory meanwhile (OneLook), so a volume held for an hour costs one thread for each;
// when it does come back its AI is named, to be checked again at once (BackTold).
class Looks {
public:
    // What it finds of the subject itself (readOldHomes) it writes there.
    using Look = std::function<std::optional<Verdict>(Subject&)>;
    explicit Looks(LookHost& host, Millis deadline = kLookMs) : host_(host), deadline_(deadline) {}
    Looks(const Looks&) = delete;
    Looks& operator=(const Looks&) = delete;

    struct Done {
        Ticket ticket;
        Subject subject;
        std::optional<Verdict> verdict;     // none: nothing stands in the way, and the driver is started to tell
        bool timedOut = false;
    };
    struct Served {
        std::vector<Done> done;
        std::vector<std::string> back;      // the AIs whose look came back after it was answered without
    };
    enum class At { None, Waiting, Stuck };

    // Test-only broken looks for the reversed witnesses (models/witnesses/WHealthLook*.cfg): a second look started where
    // one is held; a look waited for past its deadline; one that came back told to nobody.
    enum class Fault { None, Pile, Wait, Silent };
    Fault fault = Fault::None;

    // `look` runs on another thread, so it holds copies of all it reads.
    void start(const Ticket& ticket, const Subject& subject, Look look, Millis now);
    std::size_t waiting() const;            // started and not answered: these take a check's room, a stuck one does not
    At at(const std::string& ai, const std::string& dir) const;
    int waitMs(Millis now) const;           // the longest the loop may sleep; -1: nothing to wait for
    Served serve(Millis now);

private:
    // What the thread leaves; held by both, so a look that comes back after the server dropped it writes to no one's.
    struct Slot {
        std::atomic<bool> done{false};
        Subject subject;                    // these two read only once done
        std::optional<Verdict> verdict;
    };
    struct Out {
        Ticket ticket;
        Subject subject;
        std::shared_ptr<Slot> slot;
        Millis deadline = 0;
        bool stuck = false;                 // answered without, or its AI was taken out: only its coming back is awaited
    };
    LookHost& host_;
    Millis deadline_;
    std::vector<Out> out_;
    std::vector<Done> early_;
};

// The harnesses whose check can reach their provider (Muse: a real session, docs/driver-protocol.md "session"). Their
// driver goes that far only when started with --check-provider, which a deep check (Ticket::deep) passes: once per
// event that could change the answer, never on the recheck's clock (server/ai_readiness.h).
inline const std::set<std::string> kProviderCheckHarnesses = {"muse"};

// The arguments the subject's driver is started with for its check: as a session's start, then --check, and
// --check-provider for a deep check of a harness whose check can reach its provider.
std::vector<std::string> probeArgv(const Subject& subject, bool deep = false);

// What a probe's process did.
struct ProbeResult {
    std::string spawnError;             // it could not be started (empty: it was)
    std::vector<std::string> lines;     // its standard output, as lines
    bool timedOut = false;              // ended at the deadline
    bool exited = false;                // ended by itself
    int status = 0;                     // its wait status
};

// The verdict on a probe's output for the subject.
Verdict judge(const Subject& subject, const ProbeResult& result, FileLook& files, const std::string& home,
              const std::string& serverPath);

// The words of the fixes, shared by before() and judge().
std::string privacyFix(const std::string& path, Place place, const std::string& serverPath, const std::string& name,
                       const std::string& home);

// The processes of the probes.
class ProbeHost {
public:
    virtual ~ProbeHost() = default;
    // Starts argv with standard input on /dev/null and its standard output on a non-blocking pipe (*out), standard
    // error this process's (the server's log), in a process group of its own. -1 with why when it cannot.
    virtual pid_t spawn(const std::vector<std::string>& argv, int* out, std::string* why) = 0;
    virtual ssize_t read(int fd, char* data, std::size_t size, int* err) = 0;
    virtual void close(int fd) = 0;
    virtual void killGroup(pid_t pid, int sig) = 0;
    virtual bool reaped(pid_t pid, int* status) = 0;    // true once it ended, with its wait status
};
ProbeHost& posixProbes();

// The probes running, each for one ticket, inside the server's poll loop (or the command's own).
class Probes {
public:
    Probes(ProbeHost& host, Millis deadline = kProbeMs) : host_(host), deadline_(deadline) {}
    // The longest a check from now on may take (policy server_limits probe_ms); one running keeps the deadline it has.
    void setDeadline(Millis deadline) { deadline_ = deadline; }
    ~Probes();
    Probes(const Probes&) = delete;
    Probes& operator=(const Probes&) = delete;

    struct Done {
        Ticket ticket;
        ProbeResult result;
    };
    // Starts one; a spawn that fails is done at once, with why.
    void start(const Ticket& ticket, const std::vector<std::string>& argv, Millis now);
    std::size_t running() const { return running_.size(); }
    std::vector<pollfd> fds() const;
    int waitMs(Millis now) const;
    // Reads what it can, ends the ones past the deadline, and gives back each that ended.
    std::vector<Done> serve(Millis now);

private:
    struct Running {
        Ticket ticket;
        pid_t pid = -1;
        int out = -1;
        Millis deadline = 0;
        std::string bytes;
        bool timedOut = false;
        bool eof = false;
        bool killed = false;
        Millis killedAt = 0;
    };
    ProbeHost& host_;
    Millis deadline_;
    std::vector<Running> running_;
    std::vector<Done> early_;
};

// What a ready admin's row says (docs/accounts.md, "admin"): its driver runs with no sandbox, so no lockdown probe runs.
inline constexpr char kAdminNote[] = "admin: no sandbox";

// One row of `nexus-server check-ais`: the AI, its harness, what shows and, when not ready, why and the fix.
struct Row {
    std::string name, harness, state, reason, fix, check;
};
std::string stateWord(sync::Readiness r);
// The table, as the command prints it: one line a row, a header first.
std::string table(const std::vector<Row>& rows);
// The server's control-socket reply, one row a line (tab-separated, tabs and line breaks in a field made spaces), and
// its reading.
std::string rowsText(const std::vector<Row>& rows, bool settled);
bool parseRows(const std::string& text, std::vector<Row>* rows, bool* settled);

// Whether an account's login is there and usable as the server takes it at a start (server.cpp probeSignInWith).
bool accountSignedIn(const accounts::Account& account, const std::string& home, const std::string& accountsDir,
                     std::uint64_t wallMs);

} // namespace nexus::server::health
