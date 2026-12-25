// Keeping each vendor's command-line program up to date, as v1.0.80 does (its src/server/harness_update.h is the
// specification: read, never compiled). Model: models/VendorUpdate.tla, bound to this code by
// tests/vendor_update_walk.cpp through models/VendorUpdateTrace.tla.
//
// For each harness an AI uses, the server checks for a newer version at most once per the policy's interval (a day by
// default; 0: never on a timer), and once more when an AI's start is refused for a version too old, once per version
// installed. It installs only at a safe moment, and while it does, every start of that harness runs the version
// before (the program pinned to its file), never the version being tried. A safe moment, as v1.0.80: no turn open and
// no background work on any AI of that harness. v2 adds one (2026-12-22: v1 waited from 08:30 on a fleet never idle):
// a harness whose updater puts the new version beside the old one and switches a link (Updater::beside: Claude Code,
// Codex, Grok) installs while turns run, where the program resolves through the updater's own directory
// (Updater::beside_dir; through_own_dir()). update() is the authority: told turns are running, it installs only then,
// and refuses otherwise (Engine::use's `linked` is the book's view of it, to wait for a safe moment). A running turn
// keeps the file it started on: the old version is not touched, and if the installer removes it anyway it is put
// back from the copy kept before the canary runs. New starts stay on the old version during the trial, and move once
// the readiness checks pass. A harness updated in place (Antigravity, or a program outside its updater's own
// directory) still waits for no turn, and its starts are held while it installs. After the install it runs every AI's
// no-provider check (the canary) on the new version; an AI
// that was ready and is not, or a program that answers no version at all, sends the harness back to the version before
// (its links flipped back, or the copy kept put back), and the version is refused and never installed again. Nothing
// past a ceiling a driver declares is installed, and a harness the person pins is never updated. After a stop in the
// middle of a step, the version before goes back at the next safe moment, and starts run the copy kept of it meanwhile
// (v1.0.80 lifts the pin at a restart: the one deliberate difference, VendorUpdate.tla's fault crashpin).
//
// Engine is the book: pure, time is an argument, nothing runs, safe on the engine's loop. look(), check(), update() and
// recover() are the steps: each runs programs and touches files through Ports, and so BLOCKS. They are never called on
// the engine's loop: only from a job of the async job coordinator (app/engine/async_jobs.h), with the program-running
// port backed by the walled runner (the seat's wall), and the reply handed back to the book when the job ends.
//
// No word the person sees is made here: the book and the steps answer with Notes (a kind and its fields), and
// scripts/policy/vendor_updates.star says them.

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers::vendor_update {

inline constexpr std::uint64_t kDayMs = 86'400'000;
// How long each program a step runs may take, in seconds, as v1.0.80: `--version`, a check (one small request), an
// install (a download of up to a few hundred MB).
inline constexpr int kVersionSeconds = 15;
inline constexpr int kCheckSeconds = 60;
inline constexpr int kInstallSeconds = 600;
// The name a copy being kept has until it is whole (Ports::keep renames it then): never a copy to go back to.
inline constexpr std::string_view kKeepTemp = ".nexus-keep";

// What a step or the book says, for scripts/policy/vendor_updates.star to put in words: a kind (one of the kinds that
// file knows) and its fields. A reason inside a note is a note of its own, kept under `why` (see with_why).
struct Note {
    std::string kind;
    std::map<std::string, std::string> fields;

    bool empty() const { return kind.empty(); }
    std::string get(const std::string& key) const;
    // This note with `why` inside it: its kind as the field "why", each of its fields as "why.<name>".
    Note& with_why(const Note& why);
    // The note kept under `prefix` ("why"), or an empty note.
    Note sub(const std::string& prefix) const;
    bool operator==(const Note& o) const { return kind == o.kind && fields == o.fields; }
};

// How a harness updates itself, as v1.0.80's table reads it from each program and its vendor's own instructions. In
// argv, {program} is the harness's program as its sessions run it, {version} a version.
struct Updater {
    std::string harness;                // claude, codex, grok, antigravity, muse
    std::string program;                // its program's name on the PATH
    std::vector<std::string> check;     // prints the newest version without installing; empty: it cannot
    std::string check_after;            // the check's output is read from just after this text (empty: from its start)
    std::vector<std::string> install;   // installs; with {version} that one, else its newest; empty: by hand only
    std::string ceiling;                // the newest version the harness's driver works with; empty: none declared
    // Its updater writes the new version beside the old one and switches a link: the old file is left as it is, so the
    // install may run while turns run on it. False: it replaces the file in place.
    bool beside = false;
    // The install the updater can update: a link of the program's chain must pass through this (Codex's standalone
    // install). Empty: any. Another install (a copy placed by hand) is never handed to it: it is updated by hand.
    std::string installed_by;
    // The directory (a part of a path) its updater installs each version in and switches a link into: a program whose
    // chain passes through it is updated beside its old version (through_own_dir()). Empty: none.
    std::string beside_dir;
    // Its install is nexus's own fetch (Ports::fetch; own_copy, as v1's `places`): no program is run; the version is
    // placed beside the one before and the program's last link switched to it (a program that is a file is made a
    // link). It installs beside, and may begin while turns run whether or not the program resolves through a link.
    bool places = false;
    bool automatic() const { return !install.empty() || places; }
    bool can_check() const { return !check.empty(); }
    bool named() const;                 // install names {version} (nexus's own fetch always does)
};

// The harnesses nexus knows how to update, and how (v1.0.80's table).
const std::vector<Updater>& updaters();

// The first version (digits.digits.digits) in `text` after `after` (from its start when empty), or "".
std::string version_in(std::string_view text, std::string_view after = {});
// Negative, zero or positive as version `a` is older than, the same as, or newer than `b`; "" is older than any.
int compare_versions(const std::string& a, const std::string& b);
// Whether a readiness check's reason says the AI's harness is too old (the Claude driver's floor).
bool says_too_old(std::string_view reason);

enum class Phase { Idle, Checking, Waiting, Updating };
std::string_view phase_name(Phase p);

// How the last update step ended (VendorUpdate.tla outcome), until the next check's answer.
enum class Outcome { None, Applied, Back, Failed, Same };
std::string_view outcome_name(Outcome o);

// The cycle the person sees (VendorUpdate.tla State).
enum class Cycle { Unknown, Checking, Current, Available, Applying, Applied, Failed };
std::string_view cycle_name(Cycle c);

// The links a path resolves through, in the order resolving meets them, each with what it names (readlink's text).
struct Link {
    std::string path;
    std::string target;
    bool operator==(const Link& o) const { return path == o.path && target == o.target; }
};

// The book of one harness.
struct Book {
    std::string program;                // the program its sessions run
    std::string installed;              // its version, as last read ("" until read)
    Phase phase = Phase::Idle;
    std::optional<std::uint64_t> last_check;   // when a check last ran on the timer (wall clock, ms)
    std::string target;                 // the newest version a check found that may be installed ("" none)
    std::set<std::string> refused;      // versions the canary refused: never installed again
    std::string held;                   // a harness that cannot check: the version it went back to; "" none
    bool too_old = false;               // an AI's start was refused for a version too old, not yet checked for
    std::string too_old_seen;           // the version a too-old start was last checked for
    bool read = false;                  // its version was looked for once since its program was named (not kept)
    std::string from;                   // during a step: the version before it (kept in the book across a stop)
    bool interrupted = false;           // read back in the middle of a step: the next step goes back to `from`
    // During a step (from its start, kept across a stop): where the copy of `from` is kept (the file or directory the
    // program's last link names, or the program's own file) and the program file inside that copy, which starts run
    // while the step runs and after a stop in the middle of it. v2's keys; empty for a v1.0.80 book.
    std::string kept_unit;
    std::string kept_program;
    // During a step (from its start, kept across a stop): the links the program resolved through before it, in order,
    // each target as an absolute path, and the real file it ran. The way back after a stop puts this chain back (an
    // updater may switch any link of it: Claude's first, of two on macOS since 2.1.353), and starts run before_real
    // while it is there. v2's keys; before_real empty: none recorded (a v1.0.80 book, or a step before this was kept).
    std::vector<Link> before_chain;
    std::string before_real;
    // Read back mid-step for another program than its sessions now run: nothing goes back and no start is pinned to
    // the copy (said loudly by use()), until its sessions run the book's program again.
    bool stranded = false;
    // Its updater cannot update this install (Updater::installed_by): the version it was found on. While installed,
    // its version is read, nothing installed; another version (other hands) lifts it.
    std::string foreign;
    // The program resolves through its updater's own directory (use()'s `linked`): an updater that installs beside may
    // begin while turns run (update() checks it again, as the authority).
    bool linked = false;
    // The chain recorded at the step's start passes through its updater's own directory (begin_step() and read(), from
    // before_chain; not written): the real file before stays where it is, so starts are pinned to it, and the way
    // back after a stop may run while turns run (it only switches links back).
    bool before_beside = false;
    // The program is nexus's own copy (use()'s `own`: own_copy gave a placing updater for it): it may begin while turns
    // run, link or not (v1's besideInstall: `places` alone suffices). Not kept: use() says it each time.
    bool own = false;
    // During a step (from its start, kept across a stop): the file or directory the copy in kept_unit was made of (the
    // one the program's last link named, or the program itself), where a recovery puts the version before back. v2's
    // key; empty for a book from before it.
    std::string kept_was;
    Outcome outcome = Outcome::None;
    Note check_note;                    // what the last check or look said
    Note update_note;                   // the last update, refusal or failure
    std::optional<std::uint64_t> updated_at;
};

// The policy's settings (scripts/policy/vendor_updates.star harness_updates).
struct Policy {
    std::uint64_t every_ms = kDayMs;                // 0: no check on the timer
    std::map<std::string, std::string> pins;        // harness: the version it stays on (never updated)
};

enum class StepKind { Check, Look, Update, Recover };
struct Step {
    StepKind kind = StepKind::Look;
    std::string target;                 // Update: the version found (empty: the updater's newest); Recover: from
};

// What a check or a look read: the version installed and (a check) the newest; ok false with why when it failed.
struct CheckResult {
    bool ok = false;
    std::string installed;
    std::string latest;
    Note why;
};

// An AI on the harness, as its driver's no-provider check found it. `reason` is the readiness check's own text.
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
    Note why;                           // a refusal: the AI that stopped and why; a failure: what failed
    bool back_failed = false;           // going back failed: `to` stays installed (said loudly)
    Note back_why;                      // with back_failed: why
};

// One line of `harnesses`: each harness an AI uses. `state` says what it is doing now (a Note: pinned, by-hand, held,
// off, going-back, or the phase), `cycle` the cycle's state.
struct Row {
    std::string harness;
    std::string program;
    std::string installed;
    Note state;
    Cycle cycle = Cycle::Unknown;
    std::optional<std::uint64_t> last_check;
    Note check_note;
    Note update_note;
    std::optional<std::uint64_t> updated_at;
};

struct Kept;

class Engine {
public:
    explicit Engine(std::vector<Updater> table = updaters());

    const Updater* updater(const std::string& harness) const;
    // A harness an AI uses and the program its sessions run: a new one gets a book. A book read back in the middle of
    // a step for another program is stranded: the note that says so (empty otherwise, and once a change). `linked`:
    // the program resolves through its updater's own directory (through_own_dir() of its chain, read by the server);
    // only then may an updater that installs beside (Updater::beside) begin while turns run, as v1's besideInstall: any
    // other program (its own file, or a link of npm's or brew's) waits for a quiet moment. update() checks it again.
    // `own`: the program is nexus's own copy (own_copy() gave a placing updater for it), which installs beside with or
    // without a link; it also lifts a `foreign` mark (that install is now nexus's to update).
    Note use(const std::string& harness, const std::string& program, bool linked = false, bool own = false);
    // The step the last next() took has begun: where its copy of the version before is kept, the chain the program
    // resolves through and its real file (kept_paths(), read before anything is changed).
    void begin_step(const std::string& harness, const Kept& kept);
    // The next step for `harness` at `now`, if one is due; it takes the step in the book (a check or an update is then
    // running until checked() or updated()). `quiet`: no turn open and no background work on any AI of the harness.
    // `requested`: the person asked for a check now (/update).
    std::optional<Step> next(const std::string& harness, std::uint64_t now, const Policy& policy, bool quiet,
                             bool requested = false);
    // An AI on the harness was refused a start for a version too old (its readiness check said so).
    void refused_start(const std::string& harness);
    // A check's or a look's answer; what it said (also kept as the book's check_note).
    Note checked(const std::string& harness, std::uint64_t now, const CheckResult& r);
    // An update's (or a recovery's) end; what it said (also kept as the book's update_note).
    Note updated(const std::string& harness, std::uint64_t now, const Result& r);

    const std::map<std::string, Book>& books() const { return books_; }
    Book* book(const std::string& harness);
    const Book* book(const std::string& harness) const;
    Cycle cycle(const std::string& harness) const;

    // The book as the server keeps it, and its reading. A book read in the middle of a step is marked interrupted. The
    // text is v1.0.80's `harness-updates` file with its keys (a v1 book reads, its English lines skipped), and v2's
    // own keys after them (v1 skips a key it does not know). The file is not trusted: a version is taken only when it
    // is one (version_in(v) == v), a path only when it is absolute with no `.` or `..` part, and a harness only when
    // the table has it; anything else is left out.
    std::string text() const;
    bool read(const std::string& text, Note* why);
    std::vector<Row> rows(const Policy& policy) const;

private:
    bool installable(const Book& b, const Updater& u, const std::string& v) const;
    std::vector<Updater> table_;
    std::map<std::string, Book> books_;
};

// A program run: argv (the program first), the seconds it may take. The real port is the walled runner (the seat's
// wall, off the engine's loop); the tests' is a fake.
struct Run {
    enum class End { Exited, Signaled, NotFound, NotStarted, TimedOut };
    End end = End::Exited;
    int code = 0;
    std::string out;
    std::string err;
};

// What the steps do to the machine. `detail` strings are the system's own text (strerror and the like), passed on.
// Each port is safe to stop at any point (a crash, a stop): what it leaves is either as before or as after.
struct Ports {
    std::function<Run(const std::vector<std::string>& argv, int seconds)> run;
    // Each symbolic link met resolving `path`, in order, as realpath meets them (a link in the middle of the path, such
    // as Codex's `current`, included).
    std::function<std::vector<Link>(const std::string& path)> chain;
    // realpath; "" when it resolves to nothing.
    std::function<std::string(const std::string& path)> real;
    std::function<bool(const std::string& path)> exists;
    // `link` made a symbolic link naming `target`, in one rename.
    std::function<bool(const std::string& link, const std::string& target, std::string* detail)> relink;
    // A copy of `what` (a file or a directory) kept in `dir` as `name`, to go back to; its path in `kept`. The copy is
    // written as `name` + kKeepTemp and renamed to `name` once whole: a stop part way leaves no `name`.
    std::function<bool(const std::string& what, const std::string& dir, const std::string& name, std::string* kept,
                       std::string* detail)> keep;
    // The kept copy put back at `at`: copied beside `at`, then renamed over it. The kept copy stays (until prune), so a
    // stop part way back can go back again.
    std::function<bool(const std::string& kept, const std::string& at, std::string* detail)> restore;
    // Every kept copy in `dir` but `name` removed.
    std::function<void(const std::string& dir, const std::string& name)> prune;
    // The names in a directory (none for none or no directory).
    std::function<std::vector<std::string>(const std::string& dir)> entries;
    // The no-provider check of every AI on `harness`, as their sessions would start now on the program as it is
    // installed: never the copy starts are pinned to while a step runs.
    std::function<bool(const std::string& harness, std::vector<Ready>* ais, Note* why)> canary;
    // nexus's own fetch, for an updater that places (Updater::places): `version` of `harness` (its newest when empty)
    // fetched for this machine, verified, and placed in a file of its own beside the version before, never over a file
    // a running turn uses; that file's absolute path in `placed`. The real one is vendor_fetch.h fetch_port(); empty
    // where the server has none (a placing update then fails, nothing installed).
    std::function<bool(const std::string& harness, const std::string& version, std::string* placed, Note* why)> fetch;
};

// The program's chain passes through its updater's own directory, with an updater that installs beside (a link of
// it, or what a link names, holds Updater::beside_dir): only then is the old version left as it is by the install.
bool through_own_dir(const Updater& u, const std::vector<Link>& chain);

// Where a step on `program` keeps its copy of version `from` in `keep_dir`: the unit (keep_dir/from/<the name of the
// file or directory the program's last link names, or of the program>) and the program file inside it. Empty when
// the program does not resolve to a file inside the unit. The step's keep() writes exactly there.
// With them, the chain the program resolves through now (each target an absolute path) and its real file, when every
// one is a clean path (else both empty: nothing recorded, and a stop goes back as a v1.0.80 book does).
struct Kept {
    std::string unit;
    std::string program;
    std::vector<Link> chain;
    std::string real;
    std::string was;   // what the copy is of: the file or directory the program's last link names, or the program
};
Kept kept_paths(const std::string& program, const std::string& from, const std::string& keep_dir, Ports& ports);

// The version `<program> --version` prints; "" with why.
std::string installed_version(const std::string& program, Ports& ports, Note* why);
// A look: the version installed, nothing more (no vendor is asked).
CheckResult look(const std::string& program, Ports& ports);
// A check: the version installed and the newest the vendor offers, nothing installed.
CheckResult check(const Updater& u, const std::string& program, Ports& ports);
// The update at a safe moment: the AIs checked, a copy of the version kept in `keep_dir`, the install (of `target`
// where the updater names one), the AIs checked again, and the way back if one that was ready is not, the program
// answers no version, or the version is refused or past the ceiling. `turns_running`: a turn is open on an AI of the
// harness now; then nothing is installed (a failure, why busy-not-beside) unless the updater installs beside and the
// program's chain, read now, passes through its own directory (through_own_dir()). After the install, a version
// before that the installer removed is put back from the copy before the canary runs: running turns keep their files.
Result update(const Updater& u, const std::string& program, const std::string& target, const std::string& keep_dir,
              const std::set<std::string>& refused, Ports& ports, bool turns_running);
// After a stop in the middle of an update: back to `from` if another version is installed (the version tried was
// never judged, and the one before was). With the chain the book recorded at the step's start (`before_real` not
// empty), that chain is put back, each link that names something else flipped back, innermost first, the version
// before put back from the copy the book names where it is gone. Without one (a v1.0.80 book), the copy the book
// names (`kept_unit`; for a v1.0.80 book, which names none, the one copy in keep_dir/from that is whole) goes back
// where the program's last link names now, or to `kept_was` (the book's): where the copy came from, for nexus's own copies,
// whose every version's file bears the same name (codex-<version>-<platform>/codex); it is taken only when it is the
// program, or beside (or in a directory beside) the file the program's last link names now.
Result recover(const std::string& program, const std::string& from, const std::string& kept_unit,
               const std::string& keep_dir, Ports& ports, const std::vector<Link>& before_chain = {},
               const std::string& before_real = {}, const std::string& kept_was = {});
// The program file a start of the harness runs while its book is in a step or read back in the middle of one: the real
// file it ran before the step, while it is there (an updater that installs beside leaves it, in its bundle); else the
// copy the book names, when it is under keep_dir/from and whole. "" when there is none: no copy was kept yet, so the
// program was never changed and runs as it is; or the book is stranded or names a copy elsewhere, and no start may
// be pinned to it (part 2's server holds starts then). The real file before is taken only when the recorded chain
// passes through the updater's own directory (Book::before_beside): any other may be rewritten in place.
std::string pin_for(const Book& b, const std::string& keep_dir, Ports& ports);

// The directory nexus places its own copies of harness programs in: `server_dir`/harness-binaries (v1's).
std::string harness_binaries(const std::string& server_dir);
// The updater for a harness program nexus holds in its own folder (`real`, the program's real file, under
// harness_binaries(`server_dir`)), as v1's ownCopy: Codex there was placed by nexus (vendor_fetch.h), and `codex update`
// cannot update it (it finds no install method of its own); it is updated as nexus placed it: fetched for this machine
// through Ports::fetch into harness-binaries/codex-<version>-<os>-<arch>/codex and the program's last link switched to
// it (Updater::places, beside). Any other program, or another harness, `u` as it is (a Codex elsewhere that is not
// its standalone install stays foreign: updated by hand).
Updater own_copy(const Updater& u, const std::string& real, const std::string& server_dir);

} // namespace nexus::app::drivers::vendor_update
