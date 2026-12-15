// nexus keeps house (docs/housekeeping.md): on a timer, and at once when a disk runs low, nexus-server removes what can
// be made again or is provably abandoned under the directories it manages, and never anything else. The owner,
// 2026-12-01: "No AI should ever need to do that manually....", "both locally, and across the fleet."
//
// The states and steps of a run are models/Housekeeping.tla, bound to this code by the trace of
// tests/model/housekeeping_walk.cpp (HousekeepingTrace.tla). The safety property the model keeps (RemovesOnlySafe):
// a directory is removed only when it is under a managed root, of a class that is made again (build output, a cache,
// nexus's own temporary directory, a TLC states directory, an ssh job whose exit came home) or a clean, pushed clone
// the settings say to remove, untouched for the quiet time, and in no process's use, each judged again at the moment
// of removal, not only when the scan listed it.
//
// This file is the pure part: no clock (time is an argument, seconds since the epoch), no processes, and files only
// through the Fs seam, so that its unit tests and its walk run in memory. housekeeping_posix.cpp is the real Fs (the
// disk, the processes' working directories, git) and the run's process.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::housekeeping {

constexpr std::int64_t kGiB = std::int64_t{1} << 30;

// What a directory is, as far as housekeeping goes. Anything else is never a candidate.
enum class Kind {
    Build,        // a CMake build tree (CMakeCache.txt, its source elsewhere), or a Cargo target (CACHEDIR.TAG)
    NodeModules,  // node_modules beside its lock file
    Cache,        // a Go build cache or a directory marked CACHEDIR.TAG: removed only past its size
    Temp,         // nexus's own temporary directory (a prefix of Settings::tempPrefixes) in a temporary directory
    Tlc,          // one run's TLC states directory (states/<yy-MM-dd-HH-mm-ss>)
    Spill,        // a driver's folder of tool answers too large for one turn (kSpillPrefix), in an AI's work dir
    Job,          // an ssh job (~/.nexus-jobs/<id>) whose exit code came home (its `collected` mark)
    Clone,        // a git working tree: listed, and removed only when the settings say so and it is clean and pushed
    Leftover,     // what an earlier run set aside and did not finish erasing (kAsidePrefix)
};
const char* kindName(Kind kind);   // "build output", "node_modules", ...
const char* kindKey(Kind kind);    // the settings' key: "build", "node_modules", "cache", "temp", "tlc", "spill", "jobs", "clones"

// The name an earlier run gave a directory it set aside, in the same parent, before erasing it.
inline constexpr std::string_view kAsidePrefix = ".nexus-housekeeping-aside-";
// The folder a driver keeps the whole of each tool answer too large for one turn in, in the AI's work dir
// (drivers/claude/src/result-cap.ts kSpillPrefix, drivers/rpc/nexus_rpc/result_cap.py SPILL_PREFIX; docs/policy.md).
inline constexpr std::string_view kSpillPrefix = ".nexus-spill-";
// A directory that holds a file of this name is never touched, nor anything in it.
inline constexpr std::string_view kKeepMark = ".nexus-keep";

// The server policy's housekeeping settings (policy/rules/server/housekeeping.star, config.json "housekeeping"), with
// these defaults; each is documented in docs/housekeeping.md.
struct Settings {
    bool enabled = true;
    // Whether the timer and pressure runs happen on this machine at all: false under a test harness
    // (kScheduledVariable), whatever the policy says; a run asked for by name still runs. Not a policy key.
    bool scheduled = true;
    bool dryRun = false;                        // every run only says what would go
    std::int64_t everySeconds = 6 * 3600;       // the timer
    std::int64_t firstSeconds = 10 * 60;        // the first run after the server starts
    std::int64_t pressureCheckSeconds = 5 * 60; // how often free space is looked at
    std::int64_t pressureRepeatSeconds = 3600;  // a pressure run again only after this, while space stays low
    int lowFreePercent = 10;                    // low: less free than this share of the volume ...
    std::int64_t lowFreeBytes = 50 * kGiB;      // ... or less than this, whichever is larger
    std::int64_t quietSeconds = 24 * 3600;      // untouched this long before anything is removed
    std::int64_t cloneQuietSeconds = 7 * 86400; // a whole clone: untouched this long before it is listed
    std::int64_t cacheMaxBytes = 20 * kGiB;     // a cache larger than this is removed whole
    std::int64_t jobKeepSeconds = 86400;        // an ssh job's directory, this long after its exit came home
    bool build = true, nodeModules = true, cache = true, temp = true, tlc = true, spill = true, jobs = true;
    bool clones = false;                        // false: clones are listed only (the default)
    std::vector<std::string> roots;             // managed: the AIs' work roots and directories, and `roots`
    // The roots no AI can write (policy housekeeping.host_roots, each also a root): the only places housekeeping runs
    // git, to judge a clone clean and pushed. A clone anywhere else is one an AI may write, and git run in it as this
    // user would run what the AI planted in its .git (a filter, fsmonitor, a hook); such a clone is kept, never
    // removed, and the log says why. None by default.
    std::vector<std::string> hostRoots;
    std::vector<std::string> temps;             // the temporary directories: only nexus's own entries in them
    std::vector<std::string> tempPrefixes = {"nx-work-", "nexus-bus-", "nexus-discovery-", "nexus-module."};
    std::string jobsDir;                        // ~/.nexus-jobs
    std::vector<std::string> keep;              // never touched, nor anything in them
    std::string home;
    int maxDepth = 8;                           // how deep under a root the scan looks
    bool operator==(const Settings&) const = default;
};
// A test harness sets this to "off" for every test (cmake/test_env.cmake), so that no server a test starts runs
// housekeeping on its timer or for low space: each would scan the machine's temporary directories, and a full disk made
// every test server start one (mini-m5, 2026-12-03). Any other value, or none, leaves Settings::scheduled true.
inline constexpr const char* kScheduledVariable = "NEXUS_HOUSEKEEPING";
bool scheduledFromEnvironment(const char* value);
bool removes(const Settings& settings, Kind kind);   // the class is removed (not only listed) by these settings

// What no settings can make housekeeping touch: a path that is not absolute and plain, the root, `home` or above it,
// or in ~/.nexus, ~/.ssh, ~/.config, ~/Library or a person's own folders (Documents, Desktop, Downloads and the rest:
// housekeeping.cpp kPersonal). Applied to the roots, the temporary directories and the jobs
// directory; each dropped path goes to `dropped`. A root inside another root is dropped as already covered.
std::vector<std::string> rootFloor(const std::vector<std::string>& paths, const std::string& home,
    std::vector<std::string>* dropped = nullptr);
// The settings with rootFloor applied to every place they name (a jobs directory it drops is cleared).
Settings floored(Settings settings, std::vector<std::string>* dropped = nullptr);

// Whether `path` is `root` or inside it, by its words (no file system: the scan never follows a link).
bool within(std::string_view path, std::string_view root);

// What the Fs found of one directory. `deep` facts (newest, bytes) are of the whole tree, links not followed.
struct Facts {
    bool exists = false;
    bool cmakeCache = false;      // CMakeCache.txt
    std::string cmakeHome;        // its CMAKE_HOME_DIRECTORY, the source directory, resolved when it exists
    bool cachedirTag = false;     // CACHEDIR.TAG with the standard signature
    bool goCache = false;         // a Go build cache (its README and trim.txt)
    bool git = false;             // .git
    bool keepMark = false;        // kKeepMark
    bool lockBeside = false;      // a package lock file beside it (for node_modules)
    bool collected = false;       // an ssh job's `collected` mark ...
    std::int64_t collectedAt = 0; // ... and its time
    std::int64_t newest = 0;      // the newest modification in the tree, seconds
    std::int64_t bytes = 0;       // its size on disk
    bool busy = false;            // a process works in it (its working directory is it or inside it), or a live session
    bool clean = false;           // a clone: nothing uncommitted, nothing stashed ...
    bool pushed = false;          // ... and every commit of its branches and HEAD is on a remote branch
    // A clone in which housekeeping runs no git, and why: it is not under a host root (Run), or its .git is not
    // provably this user's alone (the Fs: a link, a gitfile, an entry another user owns or that group or others may
    // write). Such a clone is kept whatever else holds: clean and pushed are never known for it.
    std::string gitRefused;
    std::string resolved;         // the path as the file system resolves it
    bool operator==(const Facts&) const = default;
};

class Fs {
public:
    virtual ~Fs() = default;
    // The names of the directories in `dir`, links left out; none when it cannot be read.
    virtual std::vector<std::string> dirs(const std::string& dir) = 0;
    // The facts of `path`: always its markers and whether it is busy; with `deep`, the tree's newest time and size;
    // with `git`, a clone's clean and pushed, or gitRefused when its .git is not provably this user's alone (then no
    // git runs). Run asks for `git` only for a clone under a host root.
    virtual Facts facts(const std::string& path, bool deep, bool git) = 0;
    // Set `path` aside in its own directory (one rename, so nothing can start in it after the last check), as `aside`.
    virtual bool setAside(const std::string& path, const std::string& aside, std::string* why) = 0;
    // Erase what was set aside, links not followed.
    virtual bool erase(const std::string& path, std::string* why) = 0;
};

// What a run did with one directory, one line each in the log.
enum class Outcome { Removed, Would, Listed, Kept, Failed };
const char* outcomeName(Outcome outcome);   // "removed", "would remove", "listed", "kept", "failed"
struct Line {
    std::string path;
    Kind kind = Kind::Build;
    Outcome outcome = Outcome::Kept;
    std::int64_t bytes = 0;
    std::string why;       // the reason it went, or was kept, or failed
    bool operator==(const Line&) const = default;
};
std::string lineText(const Line& line, std::int64_t now);   // one log line: time, outcome, path, kind, size, why

// The class of a directory, from its name, its parent's and its facts; none for anything housekeeping never touches.
// `inTemp`: the directory is directly in one of the temporary directories; `inJobs`: directly in the jobs directory.
std::optional<Kind> classify(std::string_view name, std::string_view parentName, const Facts& facts,
    const Settings& settings, bool inTemp, bool inJobs);

// Whether a directory of `kind` with these facts may go now, and why it may or may not. A clone the settings only list
// is eligible to be listed: `remove` false. The order of the checks is the model's Eligible.
struct Judgement {
    bool eligible = false;   // listed or removed
    bool remove = false;     // removed (in a run that is not dry)
    std::string why;
};
Judgement judge(Kind kind, const Facts& facts, const Settings& settings, std::int64_t now, bool managed);

// Whether housekeeping may run git in a clone at `path`: it is under one of the settings' host roots.
bool hostOnly(const std::string& path, const Settings& settings);
// Host roots are refused at load (the policy's answer, fromPolicy, and the run's --host-root, parseArgs) until the
// guards they need are in: the .git walk covering include.path, includeIf and .git/commondir; signatures never shown
// (log.showSignature, gpg.program); and each host root checked against the AIs' directories and the temporary
// directories on resolved, case-folded paths. A non-empty host_roots then turns housekeeping off, saying so.
inline constexpr std::string_view kHostRootsRefused =
    "housekeeping's host_roots is refused by this build: git in a host root waits for the .git walk to cover "
    "include.path, includeIf and .git/commondir, for signatures never to be shown, and for host roots to be checked "
    "against the AI and temporary directories on resolved, case-folded paths; leave host_roots empty";

// Why a clone outside every host root is kept (Facts::gitRefused).
inline constexpr std::string_view kNotHostRoot =
    "it is not under a host root (housekeeping.host_roots), so an AI may write it";

// Whether `path` is somewhere housekeeping may act: strictly inside a root, a temporary directory or the jobs
// directory, and inside none of the settings' keep list.
bool managed(const std::string& path, const Settings& settings);

// One run. Built when it starts (Housekeeping.tla Start); each step() is the scan (Scan) or one candidate judged
// again and removed, said or kept (Claim); then the run is done (Finish).
class Run {
public:
    enum class Phase { Scan, Claim, Done };
    Run(Fs& fs, Settings settings, std::int64_t now, bool dryRun, std::string reason);
    // One step; false once the run is done (the step that finds nothing left to judge makes it done).
    bool step();
    Phase phase() const { return phase_; }
    bool dryRun() const { return dryRun_; }
    const std::string& reason() const { return reason_; }
    // What the scan listed and has not judged yet, in the order they will be.
    const std::vector<std::string>& pending() const;
    // Every line so far, and the last step's (empty for the scan and the end). The scan adds a `kept` line for each
    // clone it runs no git in (Facts::gitRefused), so the log says why; last() never names those.
    const std::vector<Line>& lines() const { return lines_; }
    std::optional<Line> last() const { return last_; }
    // A summary of the run in a few lines: what went, what would, what is listed, what was kept, and the bytes.
    std::string summary() const;
    void setNow(std::int64_t now) { now_ = now; }   // the time a later step judges at (the walk's clock)

private:
    struct Candidate {
        std::string path;
        Kind kind;
    };
    void scan();
    void walk(const std::string& dir, const std::string& name, int depth, bool inTemp, bool inJobs);
    void claim();
    Facts cloneFacts(const Candidate& c);

    Fs& fs_;
    Settings settings_;
    std::int64_t now_;
    bool dryRun_;
    std::string reason_;
    Phase phase_ = Phase::Scan;
    std::vector<Candidate> candidates_;
    std::vector<std::string> pendingPaths_;
    std::size_t next_ = 0;
    std::vector<Line> lines_;
    std::optional<Line> last_;
    int asides_ = 0;
};

// When the server starts a run: the timer, or a disk running low. Pure: the caller looks at the disk and the clock.
struct Space {
    std::string path;            // a root on the volume
    std::int64_t freeBytes = 0;
    std::int64_t totalBytes = 0;
};
bool low(const Space& space, const Settings& settings);
// A run going now, as its status file names it (housekeeping_posix.h kStatusName): its process, when it started and
// why. The server swapped to (serve --swap; the same process, so the run is still its child) adopts the run its image
// before started, rather than start a second beside it: at most one run at a time, across swaps (2026-12-05: four runs
// at once on the Studio, one left by each swap of the day).
struct Running {
    long pid = 0;
    std::int64_t started = 0;
    std::string reason;
    bool operator==(const Running&) const = default;
};
// The status a run writes while it goes: the line a person reads, then the line the server adopts it by.
std::string runningText(const Running& run, bool dryRun);
// The run a status names as going, or none (an ended run's status, an older run's that names no process, garbage).
std::optional<Running> runningFrom(const std::string& status);
class Schedule {
public:
    explicit Schedule(std::int64_t started) : started_(started) {}
    // Whether a run is due now, and why ("timer", or "pressure: <path> has ... free"); never while one runs. A
    // pressure run comes at once, then again only after pressureRepeatSeconds while space stays low.
    std::optional<std::string> due(std::int64_t now, const std::vector<Space>& spaces, const Settings& settings) const;
    // Whether free space is due to be looked at now (each pressureCheckSeconds).
    bool lookDue(std::int64_t now, const Settings& settings) const;
    void looked(std::int64_t now) { lookedAt_ = now; }
    void started(std::int64_t now, bool pressure);
    // A run already going when this schedule began (the image before a swap started it): as if this schedule had
    // started it, so none is due while it goes, and after it the timer and the pressure repeat count from its start.
    void adopt(const Running& run);
    void ended() { running_ = false; }
    bool running() const { return running_; }
    // Seconds until the next thing is due (a look or the timer), for the server's poll.
    std::int64_t waitSeconds(std::int64_t now, const Settings& settings) const;

private:
    std::int64_t started_;
    std::int64_t lastRun_ = -1;
    std::int64_t lastPressure_ = -1;
    std::int64_t lookedAt_ = -1;
    bool running_ = false;
};

// The run's command line (nexus-server housekeep-run ...) from the settings, and back. parseArgs says what is wrong.
std::vector<std::string> runArgs(const Settings& settings, bool dryRun, const std::string& reason,
    const std::vector<std::string>& busy);
bool parseArgs(const std::vector<std::string>& args, Settings* settings, bool* dryRun, std::string* reason,
    std::vector<std::string>* busy, std::string* why);

std::string sizeText(std::int64_t bytes);       // "3.2 GiB"
std::string ageText(std::int64_t seconds);      // "4 days"
std::string timeText(std::int64_t seconds);     // "2026-12-01 10:00:00 UTC"

} // namespace nexus::housekeeping
