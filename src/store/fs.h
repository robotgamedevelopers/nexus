#pragma once
#include "store/codec.h"
#include "store/status.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace nexus::store {

// The filesystem the store writes through: the seam that lets the unit tests run on MemFs, in memory, and crash it
// at any write or fsync. Paths are "dir/name"; every rename stays inside one directory.
//
// What the store relies on, and what MemFs reproduces:
//   - bytes written to a file are durable once sync(file) returns; before that a crash may keep any prefix of them,
//     with any run of the kept bytes damaged (a torn write), or lose them all;
//   - a create, rename or remove is durable once sync_dir(dir) returns; before that a crash may keep any subset of
//     the directory's pending changes, applied in order; a rename is atomic (both names change or neither);
//   - make_dir is durable when it returns.
//
// A file the store appends to all the time (the journal's log) is opened once, by open_append, and kept open: an
// AppendFile is that file, not its name, as an open descriptor is. Once another file is renamed over its name, or the
// filesystem crashes, the AppendFile still refers to what it opened, so its owner opens the name again.
class AppendFile {
public:
    virtual ~AppendFile() = default;
    virtual Status append(std::span<const std::uint8_t> data) = 0;
    virtual Status sync() = 0;
};

// A directory held and locked, for as long as this object lives: on the real filesystem, a descriptor of the
// directory itself, opened once, with flock on it. Destroying it releases the lock; so does the end of the process that
// holds it, for any reason, which is why no lock is ever left behind to be cleaned up. While it lives, every call of
// the Fs that made it on a name in that directory ("dir/name", and the directory itself) goes through that descriptor
// (openat, renameat, unlinkat, fstatat), never through the directory's name again: what the lock is on and what is
// read and written are one directory, wherever it is moved and whatever is put at its old name.
class FileLock {
public:
    virtual ~FileLock() = default;
    // Ok while the held directory still has a name; Failed, saying so, once it was removed while held (writes into it
    // succeed and can never be found again). The store asks it at each durable write (Store::commit, Store::flush).
    virtual Status alive() const { return Status::ok(); }
    // The descriptor the lock is held on: -1 where there is none (MemFs). A server that swaps its build in place
    // (docs/builds.md, "The swap") hands it to the image it execs, which takes the lock back by it (Fs::adopt_lock).
    virtual int descriptor() const { return -1; }
};

// The writers' gate: a file of this name in a store's directory, reached through its descriptor, locked exclusive by a
// writer for as long as it waits for the store's lock, and shared by a reader for the moment of taking the store's lock
// (never waiting). So a reader that comes while a writer waits gives way (Refused) instead of joining the readers the
// writer waits for, and a stream of overlapping readers cannot keep a writer out: it waits only for those that held the
// store when it began. A writer makes it; a reader never does (no gate: no writer of this build has waited there).
constexpr const char* kGateName = "gate";

// Exclusive: one holder and no other, the store's writer. Shared: any number of holders and no exclusive one, a
// reader that changes nothing.
enum class LockMode { Shared, Exclusive };

// What an opener does when its exclusive lock is refused (Fs::lock, models/store/StoreLock.tla LockTry):
// `exclusive_free` false, then `shared_free` whether a shared lock is to be had at that moment. A shared lock to be had
// means only readers hold it (a reader holds it for the milliseconds of its copy, at most kReaderCopyMs in store.h), so
// the opener tries again until `waited_ms` reaches `reader_wait_ms` and then gives up (Readers: a start that failed,
// not another server); no shared lock means a writer holds it, and the opener is refused at once (Busy). Time is an
// argument: the unit tests give it.
enum class LockStep { Take, Wait, Busy, Readers };
constexpr std::uint64_t kLockReaderWaitMs = 2000;
constexpr std::uint64_t kLockRetryMs = 10;
// The most a reader holds the shared lock for (Store::inspect's copy, which gives up past it and fails itself): well
// inside kLockReaderWaitMs, so that a writer's wait outlasts every reader that had the lock when it began. A judgement
// against the store's size (its log is compacted past 4 MiB, a copy of which takes milliseconds), not measured.
constexpr std::uint64_t kReaderCopyLimitMs = 500;
// The most a reader reads at once under the shared lock: between chunks it asks the clock against kReaderCopyLimitMs.
constexpr std::uint64_t kReaderChunkBytes = 256 * 1024;
LockStep next_lock_step(bool exclusive_free, bool shared_free, std::uint64_t waited_ms,
                        std::uint64_t reader_wait_ms = kLockReaderWaitMs);

class Fs {
public:
    virtual ~Fs() = default;
    // The directory `dir` held and locked (FileLock above), never waiting on a writer: Ok and `out` the hold; Busy when
    // a writer holds it (for a shared lock, and for an exclusive one when no shared lock is to be had); Failed when only
    // readers held it for all of an exclusive lock's wait (next_lock_step's Readers), saying so; Failed when locks
    // cannot be trusted where the directory is (a network filesystem, one that passes locks to another program, or one
    // where a second exclusive lock is granted beside this one), saying so, so that nothing runs unlocked. An exclusive
    // lock takes the writers' gate (kGateName) first and holds it until it has the store's lock, Busy when another
    // writer holds the gate; a shared lock is Refused when a writer holds the gate. Nothing is made but the gate, by a
    // writer, and `dir` must exist.
    virtual Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) = 0;
    // The swap (docs/builds.md, "The swap"): the exclusive lock on `dir` taken back from `fd`, a descriptor of `dir`
    // this process was handed across an exec with the lock held on it. Never waits and makes nothing: Failed, saying
    // why, when `fd` is not open, not a directory, not `dir`, or holds no lock that is this process's alone (another
    // holds `dir`). Taken, the hold is on a close-on-exec copy of `fd` (the same open file description, so the same
    // lock); `fd` itself stays its owner's, open and holding the lock whatever becomes of the hold, so a process that
    // cannot go on with the store (an image swapped to that cannot replay it) can still hand the lock back.
    virtual Status adopt_lock(const std::string& dir, int fd, std::unique_ptr<FileLock>& out) {
        (void)fd;
        out.reset();
        return Status::failed("this filesystem holds no descriptors, so no lock on " + dir + " can be handed to it");
    }
    virtual Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out) = 0;  // NotFound if missing
    virtual Status make_dir(const std::string& dir) = 0;   // with its parents; nothing if it is there
    // Its files and directories, by name. NotFound if missing.
    virtual Status list(const std::string& dir, std::vector<std::string>& names) = 0;
    virtual Status size(const std::string& path, std::uint64_t& out) = 0;               // NotFound if missing
    // Up to `n` bytes from `off` (fewer at the end of the file). NotFound if missing.
    virtual Status read(const std::string& path, std::uint64_t off, std::uint64_t n, Bytes& out) = 0;
    virtual Status create(const std::string& path) = 0;    // a new empty file; Failed if the name is taken
    virtual Status append(const std::string& path, std::span<const std::uint8_t> data) = 0;
    virtual Status truncate(const std::string& path, std::uint64_t size) = 0;
    virtual Status sync(const std::string& path) = 0;
    virtual Status sync_dir(const std::string& dir) = 0;
    virtual Status rename(const std::string& from, const std::string& to) = 0;  // replaces `to`
    virtual Status remove(const std::string& path) = 0;
    // Removes an empty directory; NotFound if missing, Failed if non-empty.
    virtual Status remove_dir(const std::string& dir) {
        return Status::failed("remove_dir is not supported on " + dir);
    }
    // A new file holding `data`, durable when this returns: created mode 0600 (Failed if the name is taken, a symbolic
    // link among them), written and synced through the one descriptor that created it, never opened again by name.
    virtual Status write_new(const std::string& path, std::span<const std::uint8_t> data) = 0;
    // `dir`, private: made 0700 with its parents if missing. Failed if it is a symbolic link, not a directory, not the
    // server's user's, or open to anyone else (any of its mode's 077 bits set).
    virtual Status private_dir(const std::string& dir) = 0;

    Status read_all(const std::string& path, Bytes& out) {
        return read(path, 0, std::numeric_limits<std::uint64_t>::max(), out);
    }
};

// The real filesystem (POSIX). sync is F_FULLFSYNC on macOS, which flushes the drive's cache too (plain fsync there
// does not survive a power cut); fsync elsewhere.
//
// Its options are seams for the tests; the server passes none. `now_ms` and `sleep_ms` are the clock and the pause of
// an exclusive lock's wait on readers (the steady clock and a real sleep when empty; the trace walk gives its own, so
// that time is an argument), and `reader_wait_ms` its length. `test_fs_type` makes every directory look as if it were
// on that filesystem (a Linux name: "nfs", "fuse", ...), and `test_locks_ignored` makes the check after a lock see its
// second exclusive lock granted, as on a filesystem that takes no locks: the refusals' own tests. `test_no_gate` takes
// no gate (kGateName), the build before it: only the trace walk's reversed fault (--faulty-no-gate) sets it.
struct PosixOptions {
    std::function<std::uint64_t()> now_ms;
    std::function<void(std::uint64_t)> sleep_ms;
    std::uint64_t reader_wait_ms = kLockReaderWaitMs;
    std::string test_fs_type;
    bool test_locks_ignored = false;
    bool test_no_gate = false;
};
std::unique_ptr<Fs> make_posix_fs(PosixOptions options = {});
// Classify the captured errno independently of the syscall, including in deterministic tests.
Status posix_error(const char* what, const std::string& path, int error);

// The store lock's two checks of where a lock lives, for any directory locked with flock on its own descriptor (the
// store's, and the builds directory's: server/builds.h). POSIX, beside PosixFs.
//   unlockable_filesystem: what the filesystem of the directory open at `dirfd` is, in words, when locks there cannot
//     be trusted (a network filesystem, or one that passes locks to another program); empty when it is none of those.
//     `test_fs_type` is PosixOptions' seam (a Linux name: "nfs", "fuse", ...).
//   locks_kept: the lock just taken on `dirfd` checked where it is: a second exclusive lock on another descriptor of the
//     directory must be refused. Failed, saying that `who` would not be kept out, when it is granted (or
//     `test_locks_ignored`), or neither granted nor refused.
std::string unlockable_filesystem(int dirfd, const std::string& test_fs_type = std::string());
Status locks_kept(int dirfd, const std::string& dir, const std::string& who, bool test_locks_ignored = false);

std::string dir_of(const std::string& path);
std::string name_of(const std::string& path);

// A deterministic pseudo-random source for crash choices and walks: splitmix64, from a seed alone.
class Rng {
public:
    explicit Rng(std::uint64_t seed) : s_(seed) {}
    std::uint64_t next();
    std::uint64_t below(std::uint64_t n) { return n == 0 ? 0 : next() % n; }

private:
    std::uint64_t s_;
};

// The filesystem in memory, for the unit tests and the trace walk. Each file holds the bytes a reader sees now and
// the bytes that survive a crash; each directory holds its names now, its names that survive, and the changes in
// between, in order.
//
// Crash injection: fail_at(k) makes the k-th mutating call from now (create, append, truncate, sync, sync_dir,
// rename, remove, and an AppendFile's append and sync; 1 is the next one) fail without effect, as if the process died
// just before it, and every later call fail too. crash() then turns what is volatile into one state a real crash
// could leave, and the store is reopened on it.
//
// An AppendFile is bound to the file it opened (its inode), as a descriptor is: after a rename over its name it writes
// to the file that is no longer named, whose bytes no crash keeps; after crash() every AppendFile opened before it
// refuses, as the process that held it is gone. A store that does not open its log again after a compaction or a
// crash loses records in the unit tests as it would on disk.
class MemFs : public Fs {
public:
    // How one file came through a crash. `revert`: the durable bytes and nothing written since. Otherwise the bytes
    // the file shares with its durable ones, then `keep` more of those written since, with [bad_from, bad_to)
    // (absolute offsets, empty when equal) damaged.
    struct FileFate {
        bool revert = false;
        std::uint64_t keep = 0;
        std::uint64_t bad_from = 0;
        std::uint64_t bad_to = 0;
    };
    // One crash: per directory, which of its pending changes (by index) survive; per surviving file (by path), its
    // fate. A file or directory not named keeps its durable state.
    struct CrashPlan {
        std::map<std::string, std::vector<bool>> dir_keep;
        std::map<std::string, bool> rmdir_keep;
        std::map<std::string, FileFate> files;
    };
    struct DirOp {
        std::string from;  // removed or renamed name ("" for a create)
        std::string to;    // created or renamed-to name ("" for a remove)
        int ino = -1;
    };

    // A copy is the disk as it is now, for the tests to crash in different ways: the AppendFiles open on this one
    // stay with it, and none is open on the copy; nor is any lock held on the copy.
    MemFs() = default;
    MemFs(const MemFs& other);
    MemFs& operator=(const MemFs&) = delete;

    // Locks are on directories, kept apart from the files as flock keeps them apart from the bytes: nothing is made
    // for one, and taking one is no mutating call (fail_at does not count it). Each process of a test on one MemFs
    // holds its own FileLock: destroying it is that process ending; crash() ends every process, and every lock goes.
    // MemFs has no clock to wait on: an exclusive lock refused while only shared ones are held fails at once, as
    // PosixFs does when its wait runs out. MemFs keeps a directory by its name (it has no rename of directories), so
    // the hold's descriptor is the name here; the real filesystem's is tested on the real one.
    Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) override;
    // The holders of the lock on `dir` now: exclusive (0 or 1) and shared.
    std::uint64_t lock_holders(const std::string& dir, LockMode mode) const;

    Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out) override;
    Status make_dir(const std::string& dir) override;
    Status list(const std::string& dir, std::vector<std::string>& names) override;
    Status size(const std::string& path, std::uint64_t& out) override;
    Status read(const std::string& path, std::uint64_t off, std::uint64_t n, Bytes& out) override;
    Status create(const std::string& path) override;
    Status append(const std::string& path, std::span<const std::uint8_t> data) override;
    Status truncate(const std::string& path, std::uint64_t size) override;
    Status sync(const std::string& path) override;
    Status sync_dir(const std::string& dir) override;
    Status rename(const std::string& from, const std::string& to) override;
    Status remove(const std::string& path) override;
    Status remove_dir(const std::string& dir) override;
    Status write_new(const std::string& path, std::span<const std::uint8_t> data) override;   // create, append, sync
    Status private_dir(const std::string& dir) override;                                      // make_dir

    void fail_at(std::uint64_t k);       // 0: never
    // An I/O error, not a crash: the k-th mutating call from now, if it is a sync (a file's, or an AppendFile's), fails
    // and the process goes on. The bytes it was to make durable stay readable, as a page cache keeps them, and never
    // reach the disk (Linux marks those pages clean after a failed fsync): a later sync writes them damaged, a crash
    // keeps them damaged, and a truncate below them drops them. 0: never.
    void fail_sync_at(std::uint64_t k);
    // An I/O error, not a crash: the next truncate fails without effect and the process goes on (the cut after a
    // failed sync failing too: Journal.tla TruncFail).
    void fail_next_truncate(bool on = true) { fail_truncate_ = on; }
    // The process ends with no crash (killed, or exiting after a failure): its AppendFiles and locks go, and the files
    // and directories stay exactly as they are, durable or not, as the kernel keeps them for the next process.
    void exit();
    bool crashed() const { return dead_; }
    std::uint64_t calls() const { return calls_; }  // mutating calls made (or failed) so far

    // A plan drawn from `rng`: each pending directory change kept or not, each changed file reverted or torn.
    CrashPlan plan(Rng& rng) const;
    // A plan that keeps everything volatile (the machine did not crash; the process did) or nothing (`all`
    // false): what a kill -9 leaves, and the harshest crash.
    CrashPlan plan_all(bool all) const;
    void crash(const CrashPlan& plan);   // applies the plan; the filesystem is live again

    // For the trace walk and the tests: the bytes now and the durable bytes of a file; the names of a directory.
    bool has(const std::string& path) const;
    const Bytes& data(const std::string& path) const;
    const Bytes& durable(const std::string& path) const;
    const std::vector<DirOp>& pending(const std::string& dir) const;
    std::map<std::string, std::uint64_t> sizes(const std::string& dir) const;  // each name's size now
    // Damages one byte of a file's durable copy and its live copy (a disk fault the store must report, not hide).
    void corrupt(const std::string& path, std::uint64_t off);
    // The same, as a damage that never undoes another at that byte (corrupt's twice does): for the trace walk, where
    // the spec's damage is for good.
    void rot(const std::string& path, std::uint64_t off);

private:
    struct File {
        Bytes data;
        Bytes dur;
        std::uint64_t lost_from = 0;    // [lost_from, lost_to): bytes a failed sync left readable that never reach
        std::uint64_t lost_to = 0;      // the disk (fail_sync_at)
    };
    struct Dir {
        bool present = true;
        bool present_dur = true;
        std::map<std::string, int> now;
        std::map<std::string, int> dur;
        std::vector<DirOp> pending;
    };
    class Open;
    class Held;
    struct Locks {
        std::uint64_t exclusive = 0;
        std::uint64_t shared = 0;
    };
    Status step(const char* what, const std::string& path);
    Status synced(File& f, Status s);   // a sync's step done: its effect on f, as fail_sync_at says
    File* file(const std::string& path);
    const File* file(const std::string& path) const;
    int new_file();
    void collect();

    std::map<std::string, Dir> dirs_;
    std::vector<File> files_;
    std::vector<bool> live_;
    std::map<int, int> opened_;     // inode: AppendFiles open on it (kept alive while any is)
    std::map<std::string, Locks> locks_;    // path: the locks held on it, in this epoch
    std::uint64_t epoch_ = 0;       // crashes so far: an AppendFile from an earlier epoch refuses
    std::uint64_t calls_ = 0;
    std::uint64_t fail_at_ = 0;
    std::uint64_t fail_sync_at_ = 0;
    bool fail_truncate_ = false;
    bool sync_failed_ = false;      // the call step() just failed was fail_sync_at's
    bool dead_ = false;
};

} // namespace nexus::store
