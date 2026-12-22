// Keeping each command-line harness up to date (the owner, 2026-12-01: "OK I think i would like nexus to do the claude update
// (and equivalent updates for command line harnesses automatically)"; docs/harness-updates.md; models/HarnessUpdate.tla,
// bound to this code by harness_update_walk).
//
// For each harness an AI uses, nexus-server checks for a newer version at most once per the policy's interval (a day by
// default; 0: never), and once more when an AI's start is refused for a version too old, once per version installed.
// It installs only at a safe moment, and while it does, every start of that harness's driver runs the program's real
// file as it was before (Drivers::pinPrograms), never the version being tried. A safe moment is any moment for a harness
// whose install puts the new version in a file of its own and switches a link to it (besideInstall: Claude, Codex,
// Grok): each running turn keeps the file it started from, which the install never writes, so it never waits for a
// quiet moment a busy fleet never has (12-22: Claude Code 2.1.355 waited all day). For any other harness it is a moment
// with no turn open and no background work on any AI of it (Drivers::harnessQuiet), never cutting one. After the install it runs every AI's no-provider check (the
// driver's --check, the install canary's, PR #588; for a verified Claude account it includes the read of the OAuth
// settings its login is renewed with, nexus-claude-auth settings) on the new version; an AI that was ready and is not
// sends the harness back to the version before (its links flipped back, or the copy nexus kept put back), the version
// is refused and never installed again, and the server log says which and why in one line. Nothing past a ceiling a driver
// declares is installed, and a harness the person pins is never updated.
//
// Engine is the book (pure: time is an argument, nothing runs); update(), check() and look() are the steps, run on a
// thread of the server through Ports (the real ones in harness_update_posix.cpp; the tests' are fakes).

#pragma once

#include "store/fs.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "command.h"

namespace nexus::server::harness {

inline constexpr std::uint64_t kDayMs = 86'400'000;
// How long each program the steps run may take, in seconds: `--version`, a check (one small request), an install (a
// download of up to a few hundred MB). Judgements, not measured.
inline constexpr int kVersionSeconds = 15;
inline constexpr int kCheckSeconds = 60;
inline constexpr int kInstallSeconds = 600;

// How a harness updates itself, as read from its program and its vendor's own instructions (docs/harness-updates.md
// "How each harness updates"). In argv, {program} is the harness's program as the drivers run it, {version} a version.
struct Updater {
    std::string harness;                // the drivers file's name: claude, codex, grok, antigravity, muse
    std::string program;                // its program on the PATH
    std::vector<std::string> check;     // prints the newest version without installing; empty: it cannot
    std::string checkAfter;             // the check's output is read from just after this text (empty: from its start)
    std::vector<std::string> install;   // installs; with {version} it installs that one, else its newest; empty: by hand
    std::string ceiling;                // the newest version the harness's driver works with; empty: none declared
    std::string manual;                 // one line: how a person updates it by hand
    // Its install puts the new version in a file of its own and switches a link to it, never writing the file a running
    // turn uses (Claude, Codex, Grok; not Antigravity, whose `agy update` replaces its file, nor Muse, which has none).
    bool beside = false;
    // Its install is nexus's own fetcher (ownCopy): it places the version beside the one before and prints the new
    // file's path as its last line, and the step switches the program's link to it (the program made a link if it was a
    // file).
    bool places = false;
    bool automatic() const { return !install.empty(); }
    bool canCheck() const { return !check.empty(); }
    bool named() const;                 // install names {version}
};

// The harnesses nexus knows how to update, and how.
const std::vector<Updater>& updaters();

// The first version (digits.digits.digits) in `text` after `after` (from its start when empty), or "".
std::string versionIn(std::string_view text, std::string_view after = {});
// Negative, zero or positive as version `a` is older than, the same as, or newer than `b`; "" is older than any.
int compareVersions(const std::string& a, const std::string& b);

enum class Phase { Idle, Checking, Waiting, Updating };
std::string_view phaseName(Phase p);

// Advance the single durable marker read by every harness driver.
store::Status requestRefresh(store::Fs& fs, const std::string& dir, std::string& generation);

// The book of one harness.
struct Book {
    std::string program;                // the program the drivers run, as the drivers file or the PATH names it
    std::string installed;              // its version, as last read ("" until read)
    std::string refreshGeneration;      // last successful binary check requested with /update
    Phase phase = Phase::Idle;
    std::optional<std::uint64_t> lastCheck;   // when a check last ran on the timer (wall clock, ms)
    std::string target;                 // the newest version a check found that may be installed ("" none)
    std::set<std::string> refused;      // versions the canary refused: never installed again
    std::string held;                   // a harness that cannot check: the version it went back to (its updater is
                                        // not run again while that version is installed); "" none
    bool tooOld = false;                // an AI's start was refused for a version too old, not yet checked for
    std::string tooOldSeen;             // the version a too-old start was last checked for
    bool read = false;                  // its version was looked for once since its program was named (not kept)
    std::string from;                   // during an update: the version before it (kept in the book across a stop)
    bool interrupted = false;           // read back in the middle of an update: the next step goes back to `from`
    std::string checkLine;              // what the last check or look said
    std::string updateLine;             // the last update, refusal or failure
    std::optional<std::uint64_t> updatedAt;
};

// The policy's settings (server policy decide("harness_updates"), config.json harness_updates).
struct Policy {
    std::uint64_t everyMs = kDayMs;                 // 0: no check on the timer
    std::map<std::string, std::string> pins;        // harness: the version it stays on (never updated)
};

enum class StepKind { Check, Look, Update, Recover };
struct Step {
    StepKind kind = StepKind::Look;
    std::string target;                 // Update: the version found (empty: the updater's newest)
};

// What a check or a look read: the version installed and (a check) the newest; ok false with why when it failed.
struct CheckResult {
    bool ok = false;
    std::string installed;
    std::string latest;
    std::string why;
};

// An AI on the harness, as its driver's no-provider check found it.
struct Ready {
    std::string ai;
    bool ready = false;
    std::string reason;
};

// What an update step did.
struct Result {
    enum class End { Nothing, Kept, RolledBack, Failed };
    End end = End::Nothing;
    std::string from, to;               // the versions before and after (to: the one tried)
    std::string why;                    // a refusal: the AI that stopped and why; a failure: what failed
    bool backFailed = false;            // going back failed: `to` stays installed (the log says it loudly)
};

class Engine {
public:
    explicit Engine(std::vector<Updater> table = updaters());

    const Updater* updater(const std::string& harness) const;
    // A harness an AI uses and the program its drivers run (each look of the server's): a new one gets a book.
    void use(const std::string& harness, const std::string& program);
    // The next step for `harness` at `now`, if one is due; it takes the step in the book (a check or an update is then
    // running until checked() or updated()). `quiet`: no turn open and no background work on any AI of the harness.
    std::optional<Step> next(const std::string& harness, std::uint64_t now, const Policy& policy, bool quiet, bool requested = false);
    // An AI on the harness was refused a start for a version too old (its readiness check said so).
    void refusedStart(const std::string& harness);
    // A check's or a look's answer. The log line.
    std::string checked(const std::string& harness, std::uint64_t now, const CheckResult& r);
    // An update's (or a recovery's) end. The log line.
    std::string updated(const std::string& harness, std::uint64_t now, const Result& r);

    const std::map<std::string, Book>& books() const { return books_; }
    Book* book(const std::string& harness);
    // The book as the server keeps it (harness-updates in its directory) and its reading. A book read in the middle of
    // an update is marked interrupted.
    std::string text() const;
    bool read(const std::string& text, std::string* why);
    // `nexus-server harnesses`: one line a harness, tab-separated: harness, program, version, state, last check (ms,
    // empty: never), what the last check said, the last update, when (ms), and how to update it by hand.
    std::vector<std::string> rows(const Policy& policy) const;

private:
    bool installable(const Book& b, const Updater& u, const std::string& v) const;
    std::vector<Updater> table_;
    std::map<std::string, Book> books_;
};

// The links a path resolves through, in the order resolving meets them, each with what it names (readlink's text).
struct Link {
    std::string path;
    std::string target;
    bool operator==(const Link&) const = default;
};

// What the steps do to the machine. The server's are real (posixPorts, plus its canary); the tests' are fakes.
struct Ports {
    CommandRunner run;
    std::function<std::vector<Link>(const std::string& path)> chain;
    std::function<std::string(const std::string& path)> real;             // realpath; "" when it resolves to nothing
    std::function<bool(const std::string& path)> exists;
    // `link` made a symbolic link naming `target`, in one rename.
    std::function<bool(const std::string& link, const std::string& target, std::string* why)> relink;
    // A copy of `what` (a file or a directory) kept in `dir` as `name`, to go back to; its path in `kept`.
    std::function<bool(const std::string& what, const std::string& dir, const std::string& name, std::string* kept,
                       std::string* why)> keep;
    // The kept copy put back at `at`, in one rename.
    std::function<bool(const std::string& kept, const std::string& at, std::string* why)> restore;
    // Every kept copy in `dir` but `name` removed.
    std::function<void(const std::string& dir, const std::string& name)> prune;
    // The names in a directory ("" for none or no directory).
    std::function<std::vector<std::string>(const std::string& dir)> entries;
    // The no-provider check of every AI on `harness`, as their drivers run now.
    std::function<bool(const std::string& harness, std::vector<Ready>* ais, std::string* why)> canary;
};

// The real ports but the canary (posix calls, runCommand).
Ports posixPorts();

// Whether `u`'s install may run beside running turns (HarnessUpdate.tla BeginBeside): nexus's own fetcher, which never
// writes a file that exists; or an updater that places beside, where the program resolves through a link (`chain`, the
// program's links) for it to switch. A program that is its own file, under a vendor's updater, waits for a quiet moment.
bool besideInstall(const Updater& u, const std::vector<Link>& chain);

// The updater for a harness program nexus holds in its own folder (`real`, the program's real file, under
// `serverDir`/harness-binaries): Codex there is installed as nexus first placed it, fetched for this machine by
// nexus_rpc.harness_fetch with the drivers' Python (`serverDir`/venv) into harness-binaries/codex-<version>-<platform>
// and the program's link switched to it (`codex update` cannot update it: it finds no install method of its own). Any
// other program, `u` as it is.
Updater ownCopy(const Updater& u, const std::string& real, const std::string& serverDir);

// While an update runs, starts are held on the version before by its real file (Drivers::pinPrograms). Where the program
// is that file itself (no link names it), an install beside replaces the program's name, not the file: `holdFile` makes
// a hard link to the file beside it, for the starts to run; "" with why when one cannot be made. `releaseHold` removes
// it once the step has ended (a turn running it keeps it).
std::string holdFile(const std::string& real, std::string* why);
void releaseHold(const std::string& hold);

// The version `<program> --version` prints; "" with why.
std::string installedVersion(const std::string& program, Ports& ports, std::string* why);
// A look: the version installed, nothing more (no vendor is asked).
CheckResult look(const std::string& program, Ports& ports);
// A check: the version installed and the newest the vendor offers, nothing installed.
CheckResult check(const Updater& u, const std::string& program, Ports& ports);
// The update at a safe moment: the AIs checked, a copy of the version kept in `keepDir`, the install (of `target`
// where the updater names one), the AIs checked again, and the way back if one that was ready is not, or the version
// is refused or past the ceiling.
Result update(const Updater& u, const std::string& program, const std::string& target, const std::string& keepDir,
              const std::set<std::string>& refused, Ports& ports);
// After a stop in the middle of an update: back to `from` if another version is installed (the version tried was
// never judged, and the one before was).
Result recover(const Updater& u, const std::string& program, const std::string& from, const std::string& keepDir,
               Ports& ports);

// The program a harness's drivers run: the word after --claude or --binary in its `driver` (or `primary-driver`) line,
// else, for claude, `configClaude` (the server config's), else the updater's program found by `which` ("" when none).
std::string programOf(const std::string& harness, const std::map<std::string, std::vector<std::string>>& drivers,
                      const std::map<std::string, std::vector<std::string>>& primaryDrivers,
                      const std::string& configClaude, const std::function<std::string(const std::string&)>& which);

// Whether the drivers can be held to the version before during an update: every `driver` and `primary-driver` line of
// the harness names `program` as a word, which Drivers::pinPrograms replaces with its real file; or, for claude, names no
// --claude at all (a drivers file from before setup wrote it), where Drivers::resolve adds `--claude <real file>` at each
// start while the update runs. A line that finds its own program otherwise cannot be held, and the update waits.
bool pinHolds(const std::string& harness, const std::string& program,
              const std::map<std::string, std::vector<std::string>>& drivers,
              const std::map<std::string, std::vector<std::string>>& primaryDrivers);

// Whether a readiness check's reason says the AI's harness is too old (the Claude driver's floor).
bool saysTooOld(std::string_view reason);

} // namespace nexus::server::harness
