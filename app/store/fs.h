#pragma once

#include "codec.h"
#include "status.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::store {

inline constexpr const char* kGateName = "gate";

class AppendFile {
public:
    virtual ~AppendFile() = default;
    // Check the current length of the file this handle still names.
    virtual Status size(std::uint64_t& bytes) const = 0;
    // Advisory capacity check on the held file's filesystem. Refuse known shortages before writing.
    virtual Status check_disk_headroom(std::uint64_t, std::uint64_t) const { return Status::ok(); }
    virtual Status append(ByteSpan data) = 0;
    virtual Status sync() = 0;

protected:
    static Status check_disk_blocks(const std::string& path, std::uint64_t available_blocks,
                                    std::uint64_t block_bytes, std::uint64_t data_bytes,
                                    std::uint64_t scratch_bytes);
};

// A file read by position, a piece at a time (a snapshot of any size is never read whole).
class ReadFile {
public:
    virtual ~ReadFile() = default;
    virtual std::uint64_t size() const = 0;
    // Up to cap bytes at offset; got is 0 only at the end of the file.
    virtual Status read_at(std::uint64_t offset, std::uint8_t* buf, std::size_t cap, std::size_t& got) = 0;
};

// Pieces of a file being written, in order, and of one being read.
using PieceSink = std::function<Status(ByteSpan)>;
using PieceProducer = std::function<Status(const PieceSink&)>;
using PieceSource = std::function<Status(std::uint8_t* buf, std::size_t cap, std::size_t& got)>;

class FileLock {
public:
    virtual ~FileLock() = default;
    virtual Status alive() const { return Status::ok(); }
    virtual int descriptor() const { return -1; }
    // Test hook: drops the lock without normal close/cleanup steps to simulate process death.
    virtual void abandon_for_test() {}
};

enum class LockMode { Shared, Exclusive };

struct PosixFsOptions {
    std::string test_fs_type;       // test seam: force filesystem name rejection (e.g. "nfs", "fuse")
    bool test_locks_ignored = false;
    bool test_no_gate = false;
    std::uint64_t reader_wait_ms = 2000;
    std::function<std::uint64_t()> now_ms;
    std::function<void(std::uint64_t)> sleep_ms;
};

// Virtual filesystem boundary (PosixFs, Win32Fs, MemFs) enforcing single-writer locks,
// descriptor-pinned O_NOFOLLOW file operations, explicit durability flushes, and crash simulation.
class Fs {
public:
    virtual ~Fs() = default;

    virtual Status make_dir(const std::string& dir) = 0;
    virtual Status list(const std::string& dir, std::vector<std::string>& names) = 0;
    virtual Status read_whole(const std::string& path, Bytes& out) = 0;
    virtual Status write_new(const std::string& path, ByteSpan data) = 0;
    // Asked before a commit writes its first byte: Refused when the descriptors the rest of the commit needs cannot be
    // had, so that running out is a refusal with nothing written and never a store that failed. PosixFs keeps spare
    // ones open for this; other filesystems have nothing to keep.
    virtual Status ready_to_commit() { return Status::ok(); }
    // Flush a newly written staging file and the append file before publication.
    // Both must be durable on success. The staging name must remain unpublished.
    virtual Status sync_with_new_file(AppendFile& append, const std::string& path, ByteSpan data) {
        const Status synced = append.sync();
        if (!synced.is_ok()) return synced;
        return write_new(path, data);
    }
    // write_new for a file handed over in pieces: `produce` gives each piece to the sink in order, and the file is
    // synced only if it returns ok (else it is left unpublished, for the caller to remove). The default gathers the
    // pieces and calls write_new, one buffer; PosixFs writes each piece as it comes, so its memory stays one piece.
    virtual Status write_new_streamed(const std::string& path, const PieceProducer& produce);
    // Opens a file to read by position. The default reads it whole through read_whole; PosixFs reads it piece by
    // piece.
    virtual Status open_read(const std::string& path, std::unique_ptr<ReadFile>& out);
    virtual Status rename(const std::string& from, const std::string& to) = 0;
    virtual Status remove(const std::string& path) = 0;
    virtual Status sync_dir(const std::string& dir) = 0;
    virtual Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                               std::uint64_t* size_out = nullptr) = 0;
    virtual Status truncate_and_sync(const std::string& path, std::uint64_t bytes) = 0;

    virtual Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) = 0;
    virtual Status adopt_lock(const std::string& dir, int descriptor, std::unique_ptr<FileLock>& out) = 0;
};

std::unique_ptr<Fs> make_os_fs(PosixFsOptions options = {});

#if !defined(_WIN32)
// The store's lock (PosixFs::lock) taken on a directory the caller already holds open (`dir_fd`, duplicated: the
// caller keeps its own), never by opening `dir` again: a link or a rename put in place of `dir` after the caller
// opened and checked it cannot move the lock, or the gate file it makes, elsewhere. `dir` only names it in messages.
// The importer's pinned file system locks through the descriptor it walked to (app/migration/importer.cpp, row 5.3).
Status lock_dir_at(int dir_fd, const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out,
                   PosixFsOptions options = {});
#endif

// Deterministic splitmix64 PRNG for unit tests and trace walks (zero OS/clock dependence).
class Rng {
public:
    explicit Rng(std::uint64_t seed = 1) : s_(seed) {}
    std::uint64_t next();
    std::uint64_t below(std::uint64_t n) { return n == 0 ? 0 : (next() % n); }

private:
    std::uint64_t s_;
};

// In-memory crash-simulating filesystem: models pending vs durable bytes/directory entries,
// partial torn tail writes, arbitrary mid-file disk corruption, I/O errors, and lock races.
class MemFs : public Fs {
public:
    struct DirOp {
        std::string dir;
        std::string from;
        std::string to;
        int inode = 0;
    };

    enum class TailFate { Revert, KeepTornPrefix, CorruptTornTail };

    struct CrashPlan {
        std::vector<bool> keep_dir_ops;
        TailFate tail_fate = TailFate::Revert;
        std::uint64_t keep_unsynced_bytes = 0;
        std::uint64_t corrupt_offset_from_durable = 0;
    };

    Status make_dir(const std::string& dir) override;
    Status list(const std::string& dir, std::vector<std::string>& names) override;
    Status read_whole(const std::string& path, Bytes& out) override;
    Status write_new(const std::string& path, ByteSpan data) override;
    Status rename(const std::string& from, const std::string& to) override;
    Status remove(const std::string& path) override;
    Status sync_dir(const std::string& dir) override;
    Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                       std::uint64_t* size_out = nullptr) override;
    Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override;

    Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) override;
    Status adopt_lock(const std::string& dir, int descriptor, std::unique_ptr<FileLock>& out) override;

    // Fault & simulation controls
    void crash(const CrashPlan& plan);
    void clean_reboot() { crash(CrashPlan{}); }
    // The process dies here: every later operation (write, sync, rename, remove, directory sync, truncate, open, mkdir,
    // read, list) fails until crash() brings the disk back as it was durably.
    void kill() { dead_ = true; }
    void corrupt_durable(const std::string& path, std::uint64_t offset, std::uint8_t xor_mask = 0x5Au);
    void fail_next_write(int count = 1) { fail_write_ = count; }
    // As a full disk: the file is made, holds what fitted, and the write fails.
    void fail_next_write_half() { fail_half_ = true; }
    void fail_sync_at(std::uint64_t call_no) { fail_sync_at_ = call_no; }
    void fail_next_sync(int count = 1) { fail_sync_ = count; }
    void fail_next_truncate(bool fail = true) { fail_truncate_ = fail; }
    // Every step this says yes to fails, with nothing of it done.
    void set_fail(std::function<bool(const char*, const std::string&)> fails) { fails_ = std::move(fails); }
    void mark_dir_removed(const std::string& dir);
    void set_unlockable(bool v) { unlockable_ = v; }
    void clear_faults();
    void set_step_observer(std::function<void(const char*, const std::string&)> cb) { on_step_ = std::move(cb); }

    std::uint64_t durable_size(const std::string& path) const;
    std::uint64_t pending_dir_op_count() const { return pending_ops_.size(); }
    bool is_locked_exclusive(const std::string& dir) const;

    struct Inode {
        Bytes live;
        Bytes durable;
        bool sync_pending = false;
    };

    struct DirState {
        std::map<std::string, int> live_entries;
        std::map<std::string, int> durable_entries;
        bool unlinked = false;
        int exclusive_holders = 0;
        int shared_holders = 0;
    };

private:
    friend class MemAppendFile;
    friend class MemLock;

    Status step(const char* what, const std::string& path);
    int new_inode(Bytes initial_live, Bytes initial_dur, bool pending);
    int resolve_live_inode(const std::string& path) const;

    int next_inode_ = 1;
    std::map<int, Inode> inodes_;
    std::map<std::string, DirState> dirs_;
    std::vector<DirOp> pending_ops_;

    bool dead_ = false;
    bool unlockable_ = false;
    int fail_write_ = 0;
    bool fail_half_ = false;
    int fail_sync_ = 0;
    std::uint64_t calls_ = 0;
    std::uint64_t fail_sync_at_ = 0;
    bool fail_truncate_ = false;
    std::function<bool(const char*, const std::string&)> fails_;
    std::function<void(const char*, const std::string&)> on_step_;
};

std::string dir_of(const std::string& path);
std::string name_of(const std::string& path);

} // namespace nexus::app::store
