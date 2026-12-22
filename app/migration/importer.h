// The side-by-side importer (roadmap row 5.1): copies what v2 needs out of a v1 server directory into a NEW, separate
// v2 state directory. v1 keeps running and stays installed; nothing here touches a launch unit, a login item or a
// service, and v1's files are left byte for byte as they were.
//
// The three guarantees and where each is held:
//   (a) v1 is only read. V1Source is the importer's one way to v1's files, and it has no write operation: every open
//       is O_RDONLY | O_NOFOLLOW, relative to a directory descriptor, never through a symbolic link; a file is
//       lstat'ed and must be regular before it is opened (no open of a device or a pipe), and its identity (device,
//       inode) must be the same after.
//   (b) Nothing outside --to is written. --to must not be v1's directory, inside it, or hold it, compared by
//       (device, inode) up the parent chain, so another spelling of the same directory (a macOS firmlink such as
//       /System/Volumes/Data/Users, a bind mount, a link) is caught. --to is made and opened O_DIRECTORY | O_NOFOLLOW
//       once, through the descriptor of its parent, and every write is made relative to that descriptor (PinnedFs):
//       a link or a rename put in place of --to or of a directory under it afterwards cannot redirect a write.
//       Directories below --to are made new (an existing one is refused) and files are created O_EXCL. On top, a
//       lexical guard (RootedFs) refuses any path string that is not --to or beneath it, so a kind cannot even name
//       one. The importer library links no service controller and names no launch unit (a check greps its sources
//       and the v1 readers it links).
//   (c) A second run into a non-empty --to refuses before writing, and the marker is created O_CREAT | O_EXCL, so of
//       two runs racing into one empty --to only one starts. A run places the in-progress marker FIRST, writes every
//       kind, writes the receipt, and removes the marker LAST; an interrupted run leaves the marker, and the engine
//       refuses to open a state directory that carries it (check_state_dir_openable).
//
// The state machine (not started, in progress, complete, refused) is app/migration/models/V1Import.tla; the walk
// app/migration/tests/importer_walk.cpp binds it to this code.
//
// Adding a kind (rows 5.2 and 5.3): write an ImportKind in its own file (importer_<kind>.cpp), add it to
// default_import_kinds() in importer_kinds.cpp, and give it tests in its own test file.
#pragma once

#include "v1_types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::store {
class Fs;
}

namespace nexus::app::migration {

// The marker a run places first and removes last, and the receipt it writes just before removing the marker. Both
// sit at the top of --to.
inline constexpr const char* kImportMarkerName = "import-incomplete";
inline constexpr const char* kImportReceiptName = "import-receipt";

// What v1 would still do itself while it runs beside v2, kept out of v2's live records until v1 is confirmed stopped
// (row 5.3), so that nothing runs in both servers. The importer writes them to the v2 store under these kinds; until the
// gate (importer_gate.h) releases them, nothing in v2 reads them:
//   kV1GatedWakeKind     v1's pending wakes and timers, each a bus wake record (bus codec), keyed by its id: v1 sends
//                        them while it runs.
//   kV1PendingKind       per session (keyed by its id), what v1's driver had not yet given its harness: the open turn,
//                        the prompts waiting for a driver, the person's queued prompts (importer_sessions.cpp).
// And bus mail v1 held is a bus message Held with bus::kV1HoldReason (importer_bus_messages.cpp).
inline constexpr const char* kV1GatedWakeKind = "import.v1_wake";
inline constexpr const char* kV1PendingKind = "import.v1_pending";

// ---- The v1 side: read only ----

// What a read checks on the file it opened, by fstat, before a byte of it is read. A file v1 wrote under a bound is
// never longer than it, so a longer one is refused here and never read whole (rows 5.2, 5.3).
struct V1ReadBounds {
    std::uint64_t max_bytes = ~std::uint64_t{0};  // refused when the file is longer
    bool exact = false;                           // refused when the file is not `size` bytes
    std::uint64_t size = 0;
};

// One file the importer read from v1, as it was read: the receipt lists these.
struct V1ReadRecord {
    std::string rel_path;
    std::uint64_t size = 0;
    std::string sha256;
};

// One entry of a v1 directory, by lstat: a symbolic link is reported as one and never followed.
struct V1DirEntry {
    enum class Type : std::uint8_t { File = 0, Dir = 1, Symlink = 2, Other = 3 };
    std::string name;
    Type type = Type::Other;
};

// Read-only access to one v1 server directory. Paths are relative to it ("nexus-config/ais.json"); absolute paths,
// "." and ".." components and empty components are refused, and every component is opened O_NOFOLLOW from the
// directory above it, so nothing outside the v1 directory can be reached. There is no write operation.
class V1Source {
public:
    ~V1Source();
    V1Source(const V1Source&) = delete;
    V1Source& operator=(const V1Source&) = delete;

    // Opens `v1_dir` (the directory itself may be reached through a symbolic link, as ~/.nexus/server can be).
    [[nodiscard]] static Status open(const std::string& v1_dir, std::unique_ptr<V1Source>& out);

    // The canonical absolute path of the v1 directory.
    const std::string& root() const noexcept { return root_; }
    // The v1 directory's descriptor (read only), for comparing it with --to by (device, inode).
    int root_fd() const noexcept { return root_fd_; }

    // Reads a regular file whole. A missing file (or missing directory on the way) is exists = false and Ok; a
    // symbolic link, a directory or any other non-regular file is refused, and so is a file with more than one link
    // (a hard link planted in v1 to a file outside it) or one outside `bounds`. The read is recorded in reads().
    [[nodiscard]] Status read_file(std::string_view rel, std::string& out, bool& exists,
                                   const V1ReadBounds& bounds = V1ReadBounds{});

    // Lists a directory ("" is the v1 directory itself). Missing: exists = false and Ok.
    [[nodiscard]] Status list_dir(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists);

    // Every file read so far, in the order read.
    const std::vector<V1ReadRecord>& reads() const noexcept { return reads_; }

private:
    V1Source() = default;
    [[nodiscard]] Status open_parent(std::string_view rel, int& dir_fd, std::string& leaf, bool& exists) const;

    std::string root_;
    int root_fd_ = -1;
    std::vector<V1ReadRecord> reads_;
};

// ---- The v2 side: everything written goes through here ----

// Is `path` the root itself or beneath it? Lexical: both are absolute, and `path` may hold no "." or ".." component
// and no empty component. Exposed for tests.
[[nodiscard]] bool path_within_root(std::string_view root, std::string_view path) noexcept;

// The lexical guard: wraps a file system so that every operation, read or write, whose path string is not `root` or
// beneath it (path_within_root) is refused before it reaches the wrapped one. It checks strings only; that what a
// path names stays inside the directory is held by the pinned file system it wraps in a run (importer.cpp PinnedFs).
// The importer hands only this to kinds; a store opened for v2 records (row 5.3) is opened on it too.
std::unique_ptr<store::Fs> make_rooted_fs(store::Fs& inner, std::string root);

// The v2 state directory being written. Paths are relative to it.
class ImportSink {
public:
    ImportSink(store::Fs& rooted, std::string root) : fs_(rooted), root_(std::move(root)) {}

    // The canonical absolute path of --to.
    const std::string& root() const noexcept { return root_; }

    // The guarded, pinned file system, for writers that need it whole (an A2 store under <to>/store, row 5.3). Below
    // --to, make_dir refuses a directory that already exists and write_new refuses a file that already exists.
    store::Fs& fs() noexcept { return fs_; }

    // Makes `rel` and every directory above it inside --to (mode 0700). Each must be new: one this sink made already
    // in this run is passed over, any other that exists is refused.
    [[nodiscard]] Status make_dirs(std::string_view rel);

    // Writes a NEW file (O_EXCL) and syncs it and its directory. Its directory must exist (make_dirs).
    [[nodiscard]] Status write_file(std::string_view rel, std::string_view bytes);

private:
    [[nodiscard]] Status abs_path(std::string_view rel, std::string& out) const;

    store::Fs& fs_;
    std::string root_;
    std::vector<std::string> made_;
};

// ---- One kind of data ----

// What one kind carried: how many items (the kind says what an item is) and a SHA-256 the kind defines over what it
// wrote, so two imports of the same v1 data agree and a reader of the receipt can check it.
struct KindTally {
    std::uint64_t count = 0;
    std::string sha256;
};

// One kind of v1 data. A run calls read() on every kind before it touches --to (so bad v1 data refuses with nothing
// written), then write() on each in order. read() must check everything that can refuse; write() may read v1 again
// (to stream what it does not keep in memory) and must write only through `v2`.
class ImportKind {
public:
    virtual ~ImportKind() = default;
    // A lowercase name, [a-z0-9_], unique among the kinds: a line of the receipt.
    virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual Status read(V1Source& v1) = 0;
    [[nodiscard]] virtual Status write(V1Source& v1, ImportSink& v2) = 0;
    // Valid after write() succeeds.
    virtual KindTally tally() const = 0;
    // What a reader of the import must know that the tally does not say, one line each (a v1 line v2's rules refuse,
    // an id the import minted): never dropped silently, each is in the report, the receipt and the command's output.
    // Valid after write() succeeds.
    virtual std::vector<std::string> notices() const { return {}; }
};

// The roster: <v1>/nexus-config/accounts.json and ais.json, checked with the parser the v2 engine reads them with,
// and written to <to>/nexus-config/ byte for byte (v2 reads v1's format). Both absent: count 0, nothing written. One
// without the other, or either unparsable: refused. Count: the AIs.
std::unique_ptr<ImportKind> make_roster_kind();

// Sessions (row 5.3): v1's session store (store/snapshot and store/log) into one driver session record each, with
// its transcript and every entry's time, and the bus's registry of AIs and sessions (bus.meta) with v1's server id as
// the predecessor; importer_sessions.cpp says what maps to what. No v1 store: count 0, nothing written. A store v1
// could not read, or a session whose harness v2 has no driver for: refused. Count: the sessions.
std::unique_ptr<ImportKind> make_sessions_kind();

// Bus messages (row 5.3): every message v1 gave an AI (a bus entry of a transcript, with the prompt it was given) into
// the bus's records (bus.msg), an AI of this nexus's message under v1's id, so that a reply to it resolves; written
// after the sessions kind, whose registry it adds the next seq to. importer_bus_messages.cpp says what maps to what.
// Count: the messages.
std::unique_ptr<ImportKind> make_bus_messages_kind();

// The board (row 5.3): v1's notes/notes board notes into the bus's records (bus.board) and their files
// (notes/files/<id>/<name>) into the board's file records (bus.board_attachment), with v1's epoch and next id. A file a
// note names that is missing or not its size: refused. Count: the notes.
std::unique_ptr<ImportKind> make_board_kind();

// Timers (row 5.3): v1's pending wakes and timers (notes/notes) as bus wake records held back from the live bus
// (kV1GatedWakeKind) until v1 is confirmed stopped, each to the session it was set in under v1's server id, or to the
// AI. Count: the wakes and timers.
std::unique_ptr<ImportKind> make_timers_kind();

// Dashboards (row 5.3): the dashboard lines of v1's server config (<v1>/config, `dashboard [id=<id>] <url> <name>`),
// each read and checked with v1.0.80's rules, into <to>/config in the same form, the one file of v1's config the v2
// state directory carries. A line those rules refuse is not carried and is a notice. No config, or no dashboard line:
// count 0 and nothing written. Count: the dashboards carried.
std::unique_ptr<ImportKind> make_dashboards_kind();

// Every kind, in the order a run writes them.
std::vector<std::unique_ptr<ImportKind>> default_import_kinds();

// ---- A run ----

// Told each step of a run as it is taken (the walk records the code's state here). Steps: "begin", "refuse" (refused
// before writing anything: bad v1 data, --to not empty, the two overlapping), "start" (marker placed), "write_kind"
// (with the kind's name, after it is written), "seal" (receipt written), "unmark" (marker removed: complete).
class ImportObserver {
public:
    virtual ~ImportObserver() = default;
    virtual void on_step(std::string_view step, std::string_view kind) = 0;
};

struct ImportOptions {
    std::string from;  // the v1 server directory
    std::string to;    // the new v2 state directory: absent (its parent must exist) or an empty directory
    // Test seam: called once --to is pinned, with the pinned file system; returns a file system that wraps it (a
    // recorder, a fault), owned by the caller and alive for the run. Whatever it returns is still under the guard.
    std::function<store::Fs*(store::Fs& pinned)> wrap_v2_fs;
    // The kinds to carry (default: default_import_kinds()).
    std::vector<std::unique_ptr<ImportKind>>* kinds = nullptr;
    ImportObserver* observer = nullptr;
};

struct ImportReport {
    std::string from;  // canonical
    std::string to;    // canonical
    std::vector<std::pair<std::string, KindTally>> kinds;
    std::vector<V1ReadRecord> v1_reads;
    // Each kind's notices (ImportKind::notices), as (kind, line), in the order written.
    std::vector<std::pair<std::string, std::string>> notices;
};

// Runs one import. Refused (nothing written): --to non-empty, --to and --from the same directory or one inside the
// other, --from unreadable, any kind's read() refusing, or another run's marker already in --to. Any failure after
// the marker leaves --to marked in progress. (A refused run may leave an empty --to it made itself.)
[[nodiscard]] Status run_import(const ImportOptions& opts, ImportReport& report);

// ---- The state of a v2 state directory, as the importer and the engine see it ----

enum class ImportState : std::uint8_t {
    NotStarted = 0,  // absent, or an empty directory
    InProgress = 1,  // the marker is there: an import was started and not finished
    Complete = 2,    // a receipt and no marker
    Foreign = 3,     // non-empty with neither: a v2 state directory that was never an import
};
const char* import_state_tla_name(ImportState s) noexcept;

[[nodiscard]] Status import_state_of(store::Fs& fs, const std::string& dir, ImportState& out);

// The engine's gate: refuses a state directory an import left in progress. Any other state opens.
[[nodiscard]] Status check_state_dir_openable(const std::string& state_dir);

}  // namespace nexus::app::migration
