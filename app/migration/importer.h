// The side-by-side importer (roadmap row 5.1): copies what v2 needs out of a v1 server directory into a NEW, separate
// v2 state directory. v1 keeps running and stays installed; nothing here touches a launch unit, a login item or a
// service, and v1's files are left byte for byte as they were.
//
// The three guarantees and where each is held:
//   (a) v1 is only read. V1Source is the importer's one way to v1's files, and it has no write operation: every open
//       is O_RDONLY | O_NOFOLLOW, relative to a directory descriptor, never through a symbolic link; a file is
//       lstat'ed and must be regular before it is opened (no open of a device or a pipe), and its identity (device,
//       inode) must be the same after.
//   (b) Nothing outside --to is written, but one thing: a run that carries secrets makes the vault's wrapping key in
//       <to>-vault-wrap, beside --to because it must never be inside (importer_secrets.cpp). --to must not be v1's directory, inside it, or hold it, compared by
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
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::store {
class AppendFile;
class Fs;
class Store;
}
namespace nexus::app::vault {
class SecretBytes;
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
//   kV1GatedMailKind     the mail v1 holds for an AI and has not given it, each a bus message record (bus codec) as it
//                        goes into the bus's own (bus.msg), keyed by its id (importer_bus_messages.cpp).
inline constexpr const char* kV1GatedWakeKind = "import.v1_wake";
inline constexpr const char* kV1PendingKind = "import.v1_pending";
inline constexpr const char* kV1GatedMailKind = "import.v1_mail";
//   kV1GatedEndedWorkKind  per session (keyed by its id), str the notice of its last driver's ended work v1 has not given yet
//                        (importer_ended_work.cpp).
inline constexpr const char* kV1GatedEndedWorkKind = "import.v1_ended";

// What v1 kept of an AI that v2 has nothing to read yet (importer_session_facts.cpp): kept in the v2 store so that it is
// not lost with v1's directory. Schema 1.0.1.
//   kV1SessionFactsKind  per session (keyed by its id): str goal, u64 when its next reminder was due (ms), u64 1 when the
//                        turn to be continued is the goal's, str that turn's prompt, str the harness's name for the
//                        session, str its name from the first prompt, u64 when it was archived (ms), u64 1 when nexus picks
//                        its account, u64 1 when it is clean (made new, nothing typed in it).
//   kV1NotesOffKind      per AI (keyed by its name): u64 n and n str, v1's names of the friend notes it turned off.
inline constexpr const char* kV1SessionFactsKind = "import.v1_session";
inline constexpr const char* kV1NotesOffKind = "import.v1_notes_off";

// How the first notice of an import whose AIs have no definition begins (importer_identities.cpp): the release says it again,
// unless the file has been put there since (importer_gate.cpp).
inline constexpr const char* kNoDefinition = "NO DEFINITION: ";

// ---- The v1 side: read only ----

// What a read checks on the file it opened, by fstat, before a byte of it is read. A file v1 wrote under a bound is
// never longer than it, so a longer one is refused here and never read whole (rows 5.2, 5.3).
struct V1ReadBounds {
    std::uint64_t max_bytes = ~std::uint64_t{0};  // refused when the file is longer
    bool exact = false;                           // refused when the file is not `size` bytes
    std::uint64_t size = 0;
    // Refused unless it is this login's and writable by no one else (v1 capabilities.ReadOwned): the copy in v2 is a new
    // file of this login's, so what another login could have written would come out as the server's own word.
    bool own_only = false;
};

// One file the importer read from v1, as it was read: the receipt lists these. A file that holds a secret (read_secret)
// has "-" for its SHA-256: nothing of a value, not even its hash, is kept. What says later whether it is still the file
// that was read is its stamp: inode, modification and change time. One that was looked for and not there has kV1Absent, and
// one line for a directory of secrets has its path with a "/" at the end, how many entries it had, and a SHA-256 of their
// names (V1Source::list_dir_kept): so that a file made after the import is seen too.
inline constexpr std::string_view kV1Absent = "absent";
struct V1ReadRecord {
    std::string rel_path;
    std::uint64_t size = 0;
    std::string sha256;
    std::string stamp;  // of a secret file only
};

// One symbolic link the importer followed in v1 (resolve()), as it read it: the receipt lists these.
struct V1LinkRecord {
    std::string rel_path;
    std::string target;
};

// A stream's pieces are at most this many bytes: what a read of any size holds in memory at once.
inline constexpr std::size_t kV1StreamPiece = 64 * 1024;
// Raises the soft limit of open files to the hard one: a run holds what it reads of v1 open, and so does the release.
void raise_open_file_limit();

// stream_file's limit when the whole file is wanted.
inline constexpr std::uint64_t kV1WholeFile = ~std::uint64_t{0};
// The most symbolic links one resolve() follows: the same as Linux's own lookup (MAXSYMLINKS), so a loop ends.
inline constexpr int kV1MaxLinkHops = 40;

// How a running v1 changes a file (v1.0.80). Most files it replaces whole: it writes a new file and renames it over
// the old one (nexus-config/*.json, server/config_repo.cpp:108-135; notes/notes, server/note_store.cpp:109-118; credits,
// server/credits_book.h:103-113; store/snapshot, store/journal.h compact()), or never changes them once written (a
// placed build). A few it only appends to, a record at a time (store/log, store/journal.h; house/*, server/house.cpp
// Disk::append); the only cuts it makes there are of bytes no reader takes as a record (a torn or unfinished tail).
enum class V1Growth : std::uint8_t {
    Replaced = 0,  // any change after the read is a change: the same file (device and inode), size and times
    Appends = 1,   // bytes appended after the read are not a change: the same file, and the bytes read still its start
    // Written only while v1 runs (a vendor CLI's home, of many thousands of files), so read only by a run that holds v1's
    // store lock (V1Source::stopped); any other is refused. Not held open: read again, it is opened again and must be the
    // same file, with its size and times, or ConcurrentV1Mutation.
    Still = 2,
};

// One entry of a v1 directory, by lstat: a symbolic link is reported as one and never followed.
struct V1DirEntry {
    enum class Type : std::uint8_t { File = 0, Dir = 1, Symlink = 2, Other = 3 };
    std::string name;
    Type type = Type::Other;
    bool shared = false;      // a file with another name too (a hard link): a read of it is refused
    bool executable = false;  // by its owner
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

    // The other two directories of a run (ImportOptions::client_dir, home_dir), read by the same rules and in the same
    // snapshot: v1's window directory and the person's home. Null when the run was not given one: a kind that needs it
    // then carries nothing and says so in a notice. Their reads are in the receipt as "client:<path>", "home:<path>".
    V1Source* client() const noexcept { return client_.get(); }
    V1Source* home() const noexcept { return home_.get(); }

    // One file of a directory v1's own configuration names, which may be outside the three (importer_identities.cpp: the
    // server's profile), read by the same rules and in the same snapshot. Nothing else there is ever read. `dir` is absolute;
    // one that is missing, or a link (v1 opens none), has no file: exists = false. In the receipt as "profile:<dir>/<name>",
    // with kV1Absent for one that is not there.
    [[nodiscard]] Status read_profile_file(const std::string& dir, const std::string& name, std::size_t max_bytes,
                                           std::string& out, bool& exists);
    // One that may hold a secret: in memory that is wiped, and in the receipt by its stamp, never by what is in it.
    [[nodiscard]] Status read_profile_secret(const std::string& dir, const std::string& name, std::size_t max_bytes,
                                             vault::SecretBytes& out, bool& exists);
    // Whether such a directory has `name`, looked at and not read, nor in the receipt.
    bool profile_has(const std::string& dir, const std::string& name) const;

    // Whether this run holds v1's own store lock, from before its first read to its end, so that v1 is not running (as the
    // gate confirms it, importer_gate.h). A kind that is to be carried at the switch only (a sign-in both servers would
    // renew, a grant, a service) carries nothing when it is false, and says so in a notice.
    bool stopped() const noexcept { return stopped_; }

    // v1's session store as the first kind that needed it read it (importer_v1_state.h read_v1_session_store): a large one is
    // parsed once, and every kind has the same.
    const std::shared_ptr<const V1StoreState>& session_store() const noexcept { return session_store_; }
    void keep_session_store(std::shared_ptr<const V1StoreState> s) { session_store_ = std::move(s); }
    // The goals no conversation holds any more, by session (importer_sessions.cpp). Their words go into the tab's prompt, not sent, where
    // that is empty (importer_window.cpp says so in read()); else they are a line of the conversation: what somebody typed is not touched.
    struct GoalUnset {
        std::string goal;
        std::string named;          // the session, as a notice names it
        std::string tab_of;         // the AI whose tab shows this session; empty: another of its sessions
        bool in_prompt = false;
    };
    std::map<std::uint64_t, GoalUnset>& goals_unset() noexcept { return goals_unset_; }

    // The run's --mas-owner and --workspace-org (ImportOptions), empty when not given.
    const std::string& mas_owner() const noexcept { return mas_owner_; }
    const std::string& workspace_org() const noexcept { return workspace_org_; }
    // The run's --profile, empty when not given.
    const std::string& profile() const noexcept { return profile_; }
    void set_profile(std::string dir) { profile_ = std::move(dir); }
    void set_domain(std::string mas_owner, std::string workspace_org) {
        mas_owner_ = std::move(mas_owner);
        workspace_org_ = std::move(workspace_org);
    }

    // The canonical path of the run's --to, which a kind may have to judge in read() (importer_secrets.cpp: where the
    // vault's wrapping key would go). It may not exist yet. Empty outside a run.
    const std::string& to() const noexcept { return to_; }

    // A run's to call, before any read (importer.cpp run_import).
    void set_run(std::unique_ptr<V1Source> client, std::unique_ptr<V1Source> home, bool stopped, std::string to);
    // The v1 directory's descriptor (read only), for comparing it with --to by (device, inode).
    int root_fd() const noexcept { return root_fd_; }

    // Reads a regular file whole. A missing file (or missing directory on the way) is exists = false and Ok; a
    // symbolic link, a directory or any other non-regular file is refused, and so is a file with more than one link
    // (a hard link planted in v1 to a file outside it) or one outside `bounds`. The read is recorded in reads(). It
    // takes the file's length when it is opened, as stream_file does; `growth` says how v1 changes the file, for
    // verify() (store/log, which v1 only appends to: V1Growth::Appends).
    [[nodiscard]] Status read_file(std::string_view rel, std::string& out, bool& exists,
                                   V1Growth growth = V1Growth::Replaced, const V1ReadBounds& bounds = V1ReadBounds{});

    // read_file, refusing a file over `max_bytes` before a byte of it is read (a vendor login, importer_roster.cpp).
    [[nodiscard]] Status read_file_bounded(std::string_view rel, std::size_t max_bytes, std::string& out, bool& exists);

    // Reads a file that holds a secret (a key, a token, a vault's file) whole, into memory that is wiped, never through a
    // buffer or a string: refused over `max_bytes`, otherwise as read_file. Read once, in read().
    [[nodiscard]] Status read_secret(std::string_view rel, std::size_t max_bytes, vault::SecretBytes& out, bool& exists);

    // The size and stamp (V1ReadRecord) of a file as it is now, none of it read: for the gate, which compares a secret
    // file with what the import read. Missing and refused as read_file.
    [[nodiscard]] Status stamp_file(std::string_view rel, std::uint64_t& size, std::string& stamp, bool& exists) const;

    // Reads a regular file as a stream, for files of any size: `piece` is called with each piece in order, each at
    // most kV1StreamPiece bytes, so memory stays bounded; a piece's status other than Ok ends the read with it. The
    // read takes the file's length when it is opened and at most `limit` bytes from its start: what a running v1
    // appends after the open is not part of this read. A file that ends before that length was cut under the read:
    // ConcurrentV1Mutation. Missing, refused and recorded as read_file (size and SHA-256 of the bytes streamed).
    // `growth` says how v1 changes the file, for verify(). A file this source has read already is read again from the
    // file held open since, no further than it was then: two kinds that read the same append-only file of a running v1
    // (store/log) get the same records, never one more than the other.
    [[nodiscard]] Status stream_file(std::string_view rel, const std::function<Status(std::string_view)>& piece,
                                     bool& exists, std::uint64_t limit = kV1WholeFile,
                                     V1Growth growth = V1Growth::Replaced, const V1ReadBounds& bounds = V1ReadBounds{});

    // Follows `rel` through every symbolic link on its way, as the OS would, but never out of the v1 directory: `out`
    // is the same place as a path relative to the v1 directory with no link in it, which the readers above then open
    // with O_NOFOLLOW. v1's `current` (-> builds/active/current, through builds/active -> pair-<c>-<p> and
    // pair-<c>-<p>/current -> ../<c>) resolves to builds/<c>. Refused: a link whose target leaves the v1 directory
    // (an absolute target outside it, or a ".." above it), one that names the v1 directory itself, a link to nothing,
    // a non-directory in the middle of the path, and more than kV1MaxLinkHops links (a loop). Missing (the first
    // component that is not there, before any link is followed): exists = false and Ok. Every link read is recorded
    // in links().
    [[nodiscard]] Status resolve(std::string_view rel, std::string& out, bool& exists);

    // Lists a directory ("" is the v1 directory itself). Missing: exists = false and Ok.
    // V1Growth::Still (a vendor CLI's home, of many thousands of directories): not held open, and refused unless stopped(),
    // as a file read so.
    [[nodiscard]] Status list_dir(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists,
                                  V1Growth growth = V1Growth::Replaced);

    // list_dir, and a line of the receipt with what was in it (V1ReadRecord), which the gate compares.
    // For every directory whose files a kind carries: one more there after the import is one v2 would not have.
    [[nodiscard]] Status list_dir_kept(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists,
                                       V1Growth growth = V1Growth::Replaced);
    // A file looked for in a listing and not there, for the receipt as well.
    // A file that is there and not read: a line of the receipt with its stamp, as one that holds a secret has. `exists` false: none.
    [[nodiscard]] Status saw_file(std::string_view rel, std::uint64_t& size, bool& exists);
    // `rel`, a file or a whole directory, into `to_dir` as `to_name` (clone_tree.h). It is no read: nothing of it is in reads().
    [[nodiscard]] Status clone_to(std::string_view rel, int to_dir, const std::string& to_name) const;
    void saw_none(std::string_view rel) { reads_.push_back(V1ReadRecord{std::string(rel), 0, std::string(kV1Absent), {}}); }

    // Every file read so far of this directory, in the order read; all_reads() adds the other two directories'.
    const std::vector<V1ReadRecord>& reads() const noexcept { return reads_; }
    std::vector<V1ReadRecord> all_reads() const;
    // Every symbolic link resolve() read so far, in the order read.
    const std::vector<V1LinkRecord>& links() const noexcept { return links_; }

    // The consistent snapshot of a v1 that is still running (run_import). Checks that v1 still holds everything read
    // so far as it was read: each file the same file (device and inode), with, by its V1Growth, its size and times
    // unchanged (Replaced) or the bytes read still its start (Appends, hashed again); each file that was not there
    // still not there; each directory listed the same directory, with the same times and entries; each link with the
    // same target. Every file and directory read is held open until the source goes, so its inode is never reused by
    // one v1 writes later: v1's write-and-rename always shows as a new inode, however fast it comes (file times are
    // only as fine as the system's clock tick). Ok with `changed` empty when nothing changed, so that everything read
    // is what v1 held at one moment: the moment this check began. Ok with `changed` naming the first path that differs
    // when something did.
    [[nodiscard]] Status verify(std::string& changed);

    // Called once verify() found nothing changed. From then on a read is a kind's write() reading again a file its
    // read() read: it is read from the file held open since (so a file v1 replaced since is read as it was), no
    // further than it was then, and read as far, the same bytes (ConcurrentV1Mutation if not: v1 changed it in place);
    // a file not read before, a listing or a link is refused.
    void seal() noexcept;

    // The SHA-256 of the first `length` bytes of a file this source has read at least that far, from the file held
    // open since: for a kind that wants a prefix's checksum (the complete lines of an append-only file) without
    // keeping the bytes. Refused for a file not read, or not that far.
    [[nodiscard]] Status prefix_sha256(std::string_view rel, std::uint64_t length, std::string& sha256) const;

private:
    // A file, directory or link as a read found it: what verify() checks again.
    struct FileSeen {
        std::string rel;
        bool exists = false;
        V1Growth growth = V1Growth::Replaced;
        std::uint64_t dev = 0;
        std::uint64_t ino = 0;
        std::uint64_t size = 0;      // the file's size at the open
        std::uint64_t length = 0;    // the bytes read from its start
        std::int64_t mtime_ns = 0;
        std::int64_t ctime_ns = 0;
        std::string sha256;          // of the `length` bytes read
        int pin = -1;                // the file, held open: its inode cannot be reused by a file v1 writes later
    };
    struct DirSeen {
        std::string rel;
        bool exists = false;
        std::vector<V1DirEntry> entries;
        std::uint64_t dev = 0;
        std::uint64_t ino = 0;
        std::int64_t mtime_ns = 0;
        std::int64_t ctime_ns = 0;
        int pin = -1;                // the directory, held open, as a file's
    };

    V1Source() = default;
    // The profile directory `dir`, opened once; null: there is none, or it is a link.
    [[nodiscard]] Status open_profile(const std::string& dir, const std::string& name, V1Source*& out);
    [[nodiscard]] Status open_parent(std::string_view rel, int& dir_fd, std::string& leaf, bool& exists) const;
    [[nodiscard]] Status open_dir_parts(const std::vector<std::string>& parts, int& dir_fd, bool& exists) const;
    [[nodiscard]] Status open_leaf(std::string_view rel, int& fd, bool& exists) const;
    [[nodiscard]] Status list_entries(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists) const;
    [[nodiscard]] Status open_dir_at(std::string_view rel, int& fd, bool& exists) const;
    [[nodiscard]] Status check_file(const FileSeen& seen, bool& same) const;
    // Records that `rel` was not there (resolve() found its first part missing), for verify().
    void note_missing(std::string_view rel);

    std::string root_;
    int root_fd_ = -1;
    std::vector<V1ReadRecord> reads_;
    std::vector<V1LinkRecord> links_;
    std::vector<FileSeen> files_seen_;
    std::multimap<std::string, std::size_t, std::less<>> file_at_;  // files_seen_ by path, in the order read
    void saw(FileSeen seen);
    std::vector<DirSeen> dirs_seen_;
    std::string mas_owner_, workspace_org_, profile_;
    std::shared_ptr<const V1StoreState> session_store_;
    std::map<std::uint64_t, GoalUnset> goals_unset_;
    bool sealed_ = false;
    bool stopped_ = false;
    std::string to_;
    std::unique_ptr<V1Source> client_, home_;
    // The run's other directories, each with the head its paths have in the receipt.
    std::vector<std::pair<std::string, V1Source*>> others() const;
    std::map<std::string, std::unique_ptr<V1Source>> profiles_;  // read_profile_file's, by directory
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

// A new file in --to written in pieces (ImportSink::create_file), for what a kind streams out of v1.
class ImportFile {
public:
    ImportFile(std::unique_ptr<store::AppendFile> file, store::Fs& fs, std::string path, std::string dir);
    // One that ImportSink::place made, open to write: finish() gives it to the system, and the run's one sync_all() to the disk.
    ImportFile(int fd, store::Fs& fs, std::string path);
    ~ImportFile();
    ImportFile(const ImportFile&) = delete;
    ImportFile& operator=(const ImportFile&) = delete;
    [[nodiscard]] Status append(std::string_view bytes);
    // Syncs the file and its directory (at the run's end when it was placed). A file never finished is left as it is (the run then fails: marked).
    [[nodiscard]] Status finish();

private:
    std::unique_ptr<store::AppendFile> file_;
    int fd_ = -1;
    store::Fs& fs_;
    std::string path_;
    std::string dir_;
};

// The v2 state directory being written. Paths are relative to it.
class ImportSink {
public:
    ImportSink(store::Fs& rooted, std::string root, std::function<Status()> still_pinned = {})
        : fs_(rooted), root_(std::move(root)), still_pinned_(std::move(still_pinned)) {}

    // The canonical absolute path of --to.
    const std::string& root() const noexcept { return root_; }

    // For the one writer that takes a path and not the pinned files (the vault, importer_secrets.cpp): whether the
    // path root() still names the directory this run opened. Asked before and after; refused when it does not.
    [[nodiscard]] Status still_pinned() const { return still_pinned_ ? still_pinned_() : Status::Ok(); }

    // The guarded, pinned file system, for writers that need it whole (an A2 store under <to>/store, row 5.3). Below
    // --to, make_dir refuses a directory that already exists and write_new refuses a file that already exists.
    store::Fs& fs() noexcept { return fs_; }

    // Makes `rel` and every directory above it inside --to (mode 0700). Each must be new: one this sink made already
    // in this run is passed over, any other that exists is refused.
    [[nodiscard]] Status make_dirs(std::string_view rel);

    // Writes a NEW file (O_EXCL) and syncs it and its directory. Its directory must exist (make_dirs).
    [[nodiscard]] Status write_file(std::string_view rel, std::string_view bytes);

    // Makes a new, empty file to be written in pieces (a stream from v1); `out` appends to it, and its finish() syncs
    // it. Its directory must exist; a file already there is refused.
    [[nodiscard]] Status create_file(std::string_view rel, std::unique_ptr<ImportFile>& out);

    // Has `make` put a new file or directory at `rel`, given its directory's descriptor and its name there. Its directory must
    // exist (make_dirs), and nothing may be there. It is synced by sync_all(), once, and not by itself.
    using Maker = std::function<Status(int dir, const std::string& name)>;
    [[nodiscard]] Status place(std::string_view rel, const Maker& make);
    [[nodiscard]] Status sync_all() const { return sync_ ? sync_() : Status::Ok(); }

    // The A2 store under <to>/store, open once for every kind (importer_v1_state.h open_v2_store): null until one needs it.
    const std::shared_ptr<store::Store>& kept_store() const noexcept { return store_; }
    void keep_store(std::shared_ptr<store::Store> s) { store_ = std::move(s); }
    void set_placer(std::function<Status(const std::string& path, const Maker& make)> placer, std::function<Status()> sync) {
        placer_ = std::move(placer);
        sync_ = std::move(sync);
    }

private:
    [[nodiscard]] Status abs_path(std::string_view rel, std::string& out) const;

    store::Fs& fs_;
    std::string root_;
    std::function<Status()> still_pinned_;
    std::set<std::string> made_;
    std::function<Status(const std::string& path, const Maker& make)> placer_;
    std::function<Status()> sync_;
    std::shared_ptr<store::Store> store_;
};

// ---- One kind of data ----

// How a notice begins that says an item came over with a part missing, or stayed in v1: one damaged item of v1's never stops the
// import, and none goes unsaid. The switch lists these at its end (tools/nexus-switch).
inline constexpr const char* kCameWithout = "came over with something missing: ";

// What one kind carried: how many items (the kind says what an item is) and a SHA-256 the kind defines over what it
// wrote, so two imports of the same v1 data agree and a reader of the receipt can check it. v2's own server id, which each
// import draws afresh, is not in it: a session's record is summed with the zero id importer_sessions.cpp gives it first
// (kNoServer), the bus's registry (bus.meta) with none. Import twice to have two servers; two copies of one import are one.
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
    // What a program reads of the receipt: one `note` line each, its fields separated by tabs (importer_roster.cpp).
    virtual std::vector<std::string> notes() const { return {}; }
};

// The roster: <v1>/nexus-config/accounts.json and ais.json, checked with the parser the v2 engine reads them with,
// and written to <to>/nexus-config/ byte for byte (v2 reads v1's format), but for "workspace_org" and "mas_owner", which v1 had
// not: in accounts.json, and in a `note roster_added` line of the receipt. Both absent: count 0, nothing written. One
// without the other, or either unparsable: refused. Count: the AIs.
std::unique_ptr<ImportKind> make_roster_kind();

// The v1 build the data comes from: <v1>/current followed (resolve()) to builds/<hash>, and that build's `formats`
// file, checked against the store formats the v1 readers know (a v1 that writes a store record or snapshot only a
// newer reader can read is refused before anything is written). No `current`: count 0. Writes nothing; count 1 when
// there is a build, and the SHA-256 is over "<build path>\n<length>\n<formats bytes>".
std::unique_ptr<ImportKind> make_v1_build_kind();

// v1's house (<v1>/house/: edges, turns, asked/started and asked/<round>, the rough edges and the asked rounds;
// v1.0.80 src/server/house.h), carried into <to>/house/ in v1's own format until v2 has the tools that read it
// (docs/design/import-decisions.md, kind 17). Each file is streamed, its complete lines only (a last line without its
// newline is a write v1 has not finished, and v1 does not read it either); a file whose first line is not its header
// is refused, as v1 refuses it. No house/: count 0. Count: records (complete lines after each header); SHA-256 over
// "<rel>\n<length>\n<bytes>" for each file written, in order.
std::unique_ptr<ImportKind> make_house_kind();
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
// state directory carries; and with them its `machine` line, the name this machine has in the roster,
// and `asked-every`. A line those rules refuse is not carried and is a notice. No config, or no dashboard line:
// count 0 and nothing written. Count: the dashboards carried.
std::unique_ptr<ImportKind> make_dashboards_kind();

// Who is on duty, available or off duty, since when, until when and with what note (v1's nexus_duty), into the bus's
// registry, so that the bus holds an off-duty AI's mail in v2 too. Count: the AIs that ever set it.
std::unique_ptr<ImportKind> make_duty_kind();

// Notices of ended work v1 still owes an AI (its driver's 0xAE), held back (kV1GatedEndedWorkKind) until v1 is confirmed
// stopped; then what its session is owed ahead of its next prompt. Count: the sessions owed one.
std::unique_ptr<ImportKind> make_ended_work_kind();

// The own-work ledger (nexus_own): what each AI declared and has not released, into v2's (jobs_owned), each under its own
// id, and v2's next id past every id v1 gave. Count: the declarations held.
std::unique_ptr<ImportKind> make_own_work_kind();

// The credits book (<v1>/credits): each account out of credits and when they come back, into v2's (credits_book). Count:
// the accounts.
std::unique_ptr<ImportKind> make_credits_kind();

// kV1SessionFactsKind and kV1NotesOffKind above. Count: the records of both.
std::unique_ptr<ImportKind> make_session_facts_kind();

// The person's own changes to his window (nexus_ui): v1's ui-layer.json and its log, into the records v2's window reads
// (client.ui_layer, client.ui_history). Needs V1Source::client(). Count: the logged changes, and the layer.
std::unique_ptr<ImportKind> make_ui_layer_kind();

// What was typed and not sent, the order of the tabs, the selected tab and the text size, into the files v2's window reads
// (l6-composers.bin, l6-roster-selection.bin, tab-order.txt, text-scale.txt). Needs V1Source::client(). Count: the drafts,
// and one for each of the other files.
std::unique_ptr<ImportKind> make_window_kind();

// Files of v1's server directory carried as they are, to the same place (importer_server_files.cpp says which and why).
// Count: the files. fleet_config and services at the switch only (V1Source::stopped()).
std::unique_ptr<ImportKind> make_cairns_kind();
std::unique_ptr<ImportKind> make_credential_names_kind();
std::unique_ptr<ImportKind> make_fleet_config_kind();
std::unique_ptr<ImportKind> make_services_kind();

// v1's tool-grants, at the switch only; written, empty if need be, whenever v1 is stopped, and from then on the one file v2
// reads. Count: the grants.
std::unique_ptr<ImportKind> make_tool_grants_kind();

// The host's build slots (reserve/capacity). Count: 1 when v1 has set it.
std::unique_ptr<ImportKind> make_reserve_kind();

// The vendor program of each harness, from v1's drivers (and its config's `claude`), into nexus-config/driver-launch.json,
// by which v2 starts them. A harness an AI runs that has none is a notice. Count: the harnesses with a program.
std::unique_ptr<ImportKind> make_driver_launch_kind();


// The vendor CLIs' homes: each AI's own conversations and its account's settings, into its own home, with v1 stopped
// only. importer_homes.h and importer_homes.cpp say what goes and what stays. Count: the files.
std::unique_ptr<ImportKind> make_vendor_homes_kind();

// The memories v1 keeps in its own directory, with v1 stopped only. importer_memory.cpp. Count: the memories.
std::unique_ptr<ImportKind> make_memory_kind();
// The fleet registry's address (v1's nova-registry.json) into <to>/nexus-config/nova-registry.json, byte for byte. None in
// v1: nothing written, and v2 uses the same default as v1. Count: 1 or 0.
std::unique_ptr<ImportKind> make_registry_kind();

// What of v1's settings, vault jobs, rules and installed files no kind takes, by name and never by value
// (importer_left_behind.cpp): notices, and one "note left <group> <name>" line each. Writes nothing. Count: the names.
std::unique_ptr<ImportKind> make_left_behind_kind();

// Where the AIs' definitions are asked for: identities.json of the profile v1's drivers names, into
// <to>/nexus-config/identities.json, byte for byte. Its first notice names the AIs left without a definition, and so does a
// "note no_definition <AI>" each. Count: 1 or 0.
std::unique_ptr<ImportKind> make_identities_kind();

// Secrets and Claude's sign-ins (docs/design/import-decisions.md kinds 1, 2 and 4), at the switch only: the login's
// nova-secrets store (--home) into the admin's vault seat and the server's, each AI's vault into its own, each account's
// Claude login into the server's. importer_secrets.cpp says what maps to what. Count: the values carried;
// the checksum is over their seats and names alone.
std::unique_ptr<ImportKind> make_secrets_kind();

// A name nexus-config/credentials.json gives an AI's calls: the AI, what names it ("GitHub login team"), the seat of v2's vault
// that is to have it, and whether a store v1's server reads has it.
struct CredentialName {
    std::string ai, what, name, seat;
    bool in_v1 = false;
};
// Whether the vault has each: one v1 has and the vault has not is refused, by its name and its AIs. One v1 has not either is a line
// in `notices`. By names alone; a text that may be a secret put in a name's place is not repeated.
[[nodiscard]] Status credential_names_there(const std::vector<CredentialName>& names,
                                            const std::function<bool(const std::string& seat, const std::string& name)>& held,
                                            std::vector<std::string>& notices);
// The same of what an import would put there, before there is one: v1 may run, and nothing is written. Refused too when a store
// of v1's does not open, as the import would be.
[[nodiscard]] Status check_secret_names(const std::string& v1_dir, const std::string& home_dir, std::vector<std::string>& notices);

// Every kind, in the order a run writes them.
std::vector<std::unique_ptr<ImportKind>> default_import_kinds();

// The whole directories an import carried of v1's homes, and where each is: written by it below --to, for the look inside them
// that is not taken while v1 is stopped (homes_check.h). While it is there no AI starts (app/engine/import_hold.h).
inline constexpr const char* kHomesToCheck = "homes-to-check";

// ---- A run ----

// Told each step of a run as it is taken (the walk records the code's state here). Steps: "begin", "read_kind" (with
// the kind's name, after its read()), "v1_changed" (with the path: v1 changed something this read of it read, so v1
// is read again), "verified" (v1 held everything read at one moment: the snapshot is taken), "refuse" (refused
// before writing anything: bad v1 data, a v1 that changed under every read, --to not empty, the two overlapping),
// "start" (marker placed), "write_kind" (with the kind's name, after it is written), "seal" (receipt written),
// "unmark" (marker removed: complete).
class ImportObserver {
public:
    virtual ~ImportObserver() = default;
    virtual void on_step(std::string_view step, std::string_view kind) = 0;
};

// How many times a run reads v1 when each read finds v1 changed something it read (a v1 still running): the run is
// then refused, with nothing written, and may simply be run again. A bound only so that a run ends.
inline constexpr int kImportSnapshotAttempts = 3;

struct ImportOptions {
    std::string from;  // the v1 server directory
    std::string to;    // the new v2 state directory: absent (its parent must exist) or an empty directory
    // Who holds the mas-bandwidth domain on v2, and the workspace's organisation: v2's rule for its repositories and machines
    // (app/broker/policy.cpp holds_mas_domain), which v1 had not. Empty: read off v1 (importer_domain.h).
    std::string mas_owner, workspace_org;
    // The profile directory v2 takes when v1's drivers name more than one and they differ (importer_identities.cpp).
    std::string profile;
    // Everything of v1 is read as an import reads it, and compared once more; then it ends, with --to not looked into and nothing written.
    // For before v1 is ended: what refuses here would refuse once it is down.
    bool look_only = false;
    // An import to be counted and thrown away: whatever state v1 is in, its lock is not taken, and as while it runs no sign-in, no secret,
    // no grant and no vault comes; it is never released.
    bool trial = false;
    std::string client_dir;  // v1's window directory (~/.nexus/client); empty: not given
    std::string home_dir;    // the home of the login v1 runs as; --to may be inside it; empty: not given
    // Test seam: called once --to is pinned, with the pinned file system; returns a file system that wraps it (a
    // recorder, a fault), owned by the caller and alive for the run. Whatever it returns is still under the guard.
    std::function<store::Fs*(store::Fs& pinned)> wrap_v2_fs;
    // The kinds to carry (default: default_import_kinds()).
    std::vector<std::unique_ptr<ImportKind>>* kinds = nullptr;
    ImportObserver* observer = nullptr;
    // Reads of v1 before a run gives up on a v1 that changes under every one (at least 1).
    int snapshot_attempts = kImportSnapshotAttempts;
    // TEST ONLY (the trace walk's reversed check, importer_walk.cpp --faulty-no-verify): take the snapshot without
    // V1Source::verify. Never set outside a test; nexus-engine import has no way to set it.
    bool test_skip_verify = false;
};

struct ImportReport {
    std::string from;  // canonical
    std::uint64_t from_inode = 0;  // that directory's, by which the gate knows it again
    std::string to;    // canonical
    bool stopped = false;  // V1Source::stopped: only then is everything carried, and only such an import is released
    std::string home;      // the home's canonical path, when the run was given one: only then can it be released
    std::string client;    // the window directory's
    bool store = false;    // whether it wrote a v2 store: the release is not made without the one it wrote, known by these two
    std::uint64_t store_seq = 0;
    std::string server;    // v2's server id; empty: it has none yet (no session was brought)
    std::vector<std::pair<std::string, KindTally>> kinds;
    std::vector<V1ReadRecord> v1_reads;
    std::vector<V1LinkRecord> v1_links;
    // Each kind's notices (ImportKind::notices), as (kind, line), in the order written.
    std::vector<std::pair<std::string, std::string>> notices;
    std::vector<std::string> notes;
};

// Runs one import. Refused (nothing written): --to non-empty, --to and --from the same directory or one inside the
// other, --from unreadable, any kind's read() refusing, v1 changing under each of snapshot_attempts reads
// (ConcurrentV1Mutation), or another run's marker already in --to. Any failure after the marker leaves --to marked in
// progress. (A refused run may leave an empty --to it made itself.)
//
// A v1 that is still running is read consistently, without stopping it and without copying it first: every kind
// reads (read()), then V1Source::verify() checks that nothing read has changed since; if something has, every kind
// reads again. A run whose check finds nothing changed holds what v1 held at one moment, and writes only that: each
// kind keeps what it read, or reads it again (a stream) no further than the snapshot and checked to be the same
// bytes. read() may therefore be called more than once on a kind; each call starts over.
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
