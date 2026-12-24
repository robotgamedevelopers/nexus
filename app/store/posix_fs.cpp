#if !defined(_WIN32)

#include "fs.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <dirent.h>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#endif
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <vector>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#else
#include <sys/statfs.h>
#endif

namespace nexus::app::store {

namespace {

constexpr std::uint64_t kLockRetryMs = 20;

Status os_error(const char* what, const std::string& path) {
    const int e = errno;
    const std::string msg = std::string(what) + " " + path + ": " + std::strerror(e);
    if (e == ENOENT) {
        return Status::not_found(msg);
    }
    if (e == ENOSPC || e == EDQUOT) {
        return Status::failed(msg + " (free disk space, then reopen the store)");
    }
    if (e == ELOOP
#ifdef EMLINK
        || e == EMLINK
#endif
#ifdef EFTYPE
        || e == EFTYPE
#endif
    ) {
        return Status::failed(path + " is a symbolic link; store files must be regular files");
    }
    return Status::failed(msg);
}

class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(other.release()) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    int get() const { return fd_; }
    void reset(int fd = -1) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }
    int release() {
        const int f = fd_;
        fd_ = -1;
        return f;
    }

private:
    int fd_ = -1;
};

Status full_sync(int fd, const std::string& path) {
#ifdef F_FULLFSYNC
    if (::fcntl(fd, F_FULLFSYNC) == 0) {
        return Status::ok();
    }
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) {
        return os_error("F_FULLFSYNC", path);
    }
#endif
    if (::fsync(fd) != 0) {
        return os_error("fsync", path);
    }
    return Status::ok();
}

Status write_all(int fd, ByteSpan data, const std::string& path) {
    std::size_t done = 0;
    while (done < data.size()) {
        const ssize_t w = ::write(fd, data.data() + done, data.size() - done);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w < 0) {
            return os_error("write", path);
        }
        done += static_cast<std::size_t>(w);
    }
    return Status::ok();
}

std::string unlockable_name(const std::string& type) {
    static const std::pair<const char*, const char*> kNames[] = {
        {"nfs", "NFS network filesystem"},
        {"smb", "SMB network filesystem"},
        {"cifs", "CIFS network filesystem"},
        {"smb2", "SMB2 network filesystem"},
        {"fuse", "FUSE userspace filesystem"},
        {"9p", "9p virtual filesystem"},
        {"ncp", "NCP network filesystem"},
        {"afs", "AFS network filesystem"},
        {"kafs", "kAFS network filesystem"},
        {"ceph", "Ceph network filesystem"},
        {"gpfs", "GPFS cluster filesystem"},
        {"lustre", "Lustre cluster filesystem"},
        {"beegfs", "BeeGFS cluster filesystem"},
        {"coda", "Coda network filesystem"},
        {"vboxsf", "vboxsf shared folder"},
    };
    for (const auto& [name, label] : kNames) {
        if (type == name) {
            return label;
        }
    }
    return {};
}

std::string unlockable_filesystem(int dirfd, const std::string& forced_type) {
    if (!forced_type.empty()) {
        const std::string forced = unlockable_name(forced_type);
        return forced.empty() ? (forced_type + " (forced unlockable)") : forced;
    }
    struct statfs fs{};
    if (::fstatfs(dirfd, &fs) != 0) {
        return {};
    }
#if defined(__APPLE__)
    const std::string type = fs.f_fstypename;
    if ((fs.f_flags & MNT_LOCAL) == 0) {
        return type + ", not a local disk";
    }
    if (type.rfind("macfuse", 0) == 0 || type.rfind("osxfuse", 0) == 0 || type == "fuse") {
        return unlockable_name("fuse");
    }
    return unlockable_name(type);
#else
    switch (static_cast<unsigned long>(fs.f_type)) {
    case 0x6969UL: return unlockable_name("nfs");
    case 0x517BUL: return unlockable_name("smb");
    case 0xFF534D42UL: return unlockable_name("cifs");
    case 0xFE534D42UL: return unlockable_name("smb2");
    case 0x65735546UL: return unlockable_name("fuse");
    case 0x01021997UL: return unlockable_name("9p");
    case 0x564CUL: return unlockable_name("ncp");
    case 0x5346414FUL: return unlockable_name("afs");
    case 0x6B414653UL: return unlockable_name("kafs");
    case 0x00C36400UL: return unlockable_name("ceph");
    case 0x47504653UL: return unlockable_name("gpfs");
    case 0x0BD00BD0UL: return unlockable_name("lustre");
    case 0x19830326UL: return unlockable_name("beegfs");
    case 0x73757245UL: return unlockable_name("coda");
    case 0x786F4256UL: return unlockable_name("vboxsf");
    default: return {};
    }
#endif
}

// Verifies on a second independent open file description that our exclusive flock actually blocks competitors.
Status verify_lock_enforced(int dirfd, const std::string& dir, bool test_ignored) {
    if (test_ignored) {
        return Status::failed("lock on " + dir + " is not enforced by the filesystem");
    }
    Fd probe(::openat(dirfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (probe.get() < 0) {
        return os_error("openat(.)", dir);
    }
    if (::flock(probe.get(), LOCK_EX | LOCK_NB) == 0) {
        return Status::failed("flock on " + dir + " allowed a second exclusive lock; filesystem cannot guard single writer");
    }
    if (errno != EWOULDBLOCK) {
        return os_error("flock(probe)", dir);
    }
    return Status::ok();
}

// The descriptors of the directories this file layer holds locked, by path. A compaction's worker calls the file
// layer while the owner thread locks and unlocks: every reader takes a duplicate under the mutex, so a concurrent
// unlock can neither tear the map nor close a descriptor in use.
struct Roots {
    std::mutex mu;
    std::map<std::string, int> fds;

    int dup_of(const std::string& dir) {
        std::lock_guard<std::mutex> g(mu);
        const auto it = fds.find(dir);
        if (it == fds.end()) {
            errno = ENOENT;
            return -1;
        }
        return ::fcntl(it->second, F_DUPFD_CLOEXEC, 0);
    }

    // A descriptor of its own: a duplicate would share a locked directory's flock and hold it on after the store closed.
    int open_any() {
        std::lock_guard<std::mutex> g(mu);
        return fds.empty() ? ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)
                           : ::openat(fds.begin()->second, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
};

class PosixAppendFile : public AppendFile {
public:
    PosixAppendFile(Fd fd, Fd parent, std::string path)
        : fd_(std::move(fd)), parent_(std::move(parent)), path_(std::move(path)), name_(name_of(path_)) {}
    Status size(std::uint64_t& bytes) const override {
        struct stat held{};
        if (::fstat(fd_.get(), &held) != 0) return os_error("fstat", path_);
        struct stat named{};
        if (::fstatat(parent_.get(), name_.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno != ENOENT) return os_error("fstatat", path_);
            return Status::refused("journal log " + path_ + " is missing; restore it and reopen");
        }
        if (held.st_dev != named.st_dev || held.st_ino != named.st_ino) {
            return Status::refused("journal log " + path_ + " was replaced; restore it and reopen");
        }
        bytes = static_cast<std::uint64_t>(held.st_size);
        return Status::ok();
    }
    Status append(ByteSpan data) override { return write_all(fd_.get(), data, path_); }
    Status sync() override { return full_sync(fd_.get(), path_); }

private:
    Fd fd_;
    Fd parent_;
    std::string path_;
    std::string name_;
};

class PosixReadFile : public ReadFile {
public:
    PosixReadFile(Fd fd, std::string path, std::uint64_t size) : fd_(std::move(fd)), path_(std::move(path)), size_(size) {}
    std::uint64_t size() const override { return size_; }
    Status read_at(std::uint64_t offset, std::uint8_t* buf, std::size_t cap, std::size_t& got) override {
        got = 0;
        if (offset >= size_ || cap == 0) return Status::ok();
        for (;;) {
            const ssize_t r = ::pread(fd_.get(), buf, cap, static_cast<off_t>(offset));
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return os_error("pread", path_);
            got = static_cast<std::size_t>(r);
            return Status::ok();
        }
    }

private:
    Fd fd_;
    std::string path_;
    std::uint64_t size_;
};

class PosixLock : public FileLock {
public:
    PosixLock(Fd fd, std::shared_ptr<Roots> roots, std::string dir)
        : fd_(std::move(fd)), roots_(std::move(roots)), dir_(std::move(dir)) {
        std::lock_guard<std::mutex> g(roots_->mu);
        roots_->fds.emplace(dir_, fd_.get());
    }

    ~PosixLock() override { erase_root(); }

    Status alive() const override {
        if (fd_.get() < 0) {
            return Status::failed("store " + dir_ + ": lock was released");
        }
        struct stat st{};
        if (::fstat(fd_.get(), &st) != 0) {
            return os_error("fstat", dir_);
        }
        bool gone = st.st_nlink == 0;
#if defined(__APPLE__)
        char path[MAXPATHLEN] = {};
        struct stat now{};
        if (!gone && ::fcntl(fd_.get(), F_GETPATH, path) == 0) {
            gone = ::stat(path, &now) != 0 || now.st_dev != st.st_dev || now.st_ino != st.st_ino;
        }
#endif
        if (gone) {
            return Status::failed("store " + dir_ + ": directory was removed while held");
        }
        return Status::ok();
    }

    int descriptor() const override { return fd_.get(); }

    void abandon_for_test() override {
        erase_root();
        fd_.reset();
    }

private:
    void erase_root() {
        std::lock_guard<std::mutex> g(roots_->mu);
        auto it = roots_->fds.find(dir_);
        if (it != roots_->fds.end() && it->second == fd_.get()) {
            roots_->fds.erase(it);
        }
    }

    Fd fd_;
    std::shared_ptr<Roots> roots_;
    std::string dir_;
};

class PosixFs : public Fs {
public:
    explicit PosixFs(PosixFsOptions options)
        : options_(std::move(options)), roots_(std::make_shared<Roots>()) {
        if (!options_.now_ms) {
            options_.now_ms = [] {
                return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            };
        }
        if (!options_.sleep_ms) {
            options_.sleep_ms = [](std::uint64_t ms) {
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            };
        }
    }

    Status make_dir(const std::string& dir) override {
        if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
            return os_error("mkdir", dir);
        }
        return Status::ok();
    }

    Status list(const std::string& dir, std::vector<std::string>& names) override {
        names.clear();
        Fd dirfd;
        int raw = AT_FDCWD;
        const Fd root(opened_or_spare([&] { return roots_->dup_of(dir); }));
        if (root.get() >= 0) {
            raw = opened_or_spare([&] { return ::openat(root.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC); });
        } else {
            raw = opened_or_spare([&] { return ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); });
        }
        if (raw < 0) {
            return os_error("opendir", dir);
        }
        dirfd.reset(raw);
        DIR* d = ::fdopendir(dirfd.get());
        if (d == nullptr) {
            return os_error("fdopendir", dir);
        }
        dirfd.release();
        while (struct dirent* e = ::readdir(d)) {
            if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) {
                continue;
            }
            names.emplace_back(e->d_name);
        }
        ::closedir(d);
        std::sort(names.begin(), names.end());
        return Status::ok();
    }

    Status read_whole(const std::string& path, Bytes& out) override {
        out.clear();
        Fd opened;
        Status s = open_pinned(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0, opened);
        if (!s.is_ok()) {
            return s;
        }
        struct stat st{};
        if (::fstat(opened.get(), &st) != 0) {
            return os_error("fstat", path);
        }
        if (!S_ISREG(st.st_mode)) {
            return Status::failed(path + " is not a regular file");
        }
        if (st.st_size <= 0) {
            return Status::ok();
        }
        out.resize(static_cast<std::size_t>(st.st_size));
        std::size_t got = 0;
        while (got < out.size()) {
            const ssize_t r = ::pread(opened.get(), out.data() + got, out.size() - got, static_cast<off_t>(got));
            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r < 0) {
                return os_error("pread", path);
            }
            if (r == 0) {
                break;
            }
            got += static_cast<std::size_t>(r);
        }
        out.resize(got);
        return Status::ok();
    }

    Status read_range(const std::string& path, std::uint64_t offset, std::uint64_t length, Bytes& out) override {
        out.clear();
        Fd opened;
        Status s = open_pinned(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0, opened);
        if (!s.is_ok()) return s;
        struct stat st{};
        if (::fstat(opened.get(), &st) != 0) return os_error("fstat", path);
        if (!S_ISREG(st.st_mode)) return Status::failed(path + " is not a regular file");
        const std::uint64_t size = st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0;
        if (offset >= size) return Status::ok();
        out.resize(static_cast<std::size_t>(std::min(length, size - offset)));
        std::size_t got = 0;
        while (got < out.size()) {
            const ssize_t r = ::pread(opened.get(), out.data() + got, out.size() - got,
                                      static_cast<off_t>(offset + got));
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return os_error("pread", path);
            if (r == 0) break;
            got += static_cast<std::size_t>(r);
        }
        out.resize(got);
        return Status::ok();
    }

    Status write_new(const std::string& path, ByteSpan data) override {
        Fd opened;
        const Status opened_file = open_new(path, opened);
        if (!opened_file.is_ok()) return opened_file;
        return write_and_sync(opened.get(), path, data);
    }

    Status write_new_streamed(const std::string& path, const PieceProducer& produce) override {
        Fd opened;
        const Status opened_file = open_new(path, opened);
        if (!opened_file.is_ok()) return opened_file;
        const int fd = opened.get();
        const Status made = produce([fd, &path](ByteSpan piece) { return write_all(fd, piece, path); });
        if (!made.is_ok()) return made;
        return full_sync(fd, path);
    }

    Status open_read(const std::string& path, std::unique_ptr<ReadFile>& out) override {
        out.reset();
        Fd opened;
        Status s = open_pinned(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0, opened);
        if (!s.is_ok()) {
            return s;
        }
        struct stat st{};
        if (::fstat(opened.get(), &st) != 0) {
            return os_error("fstat", path);
        }
        if (!S_ISREG(st.st_mode)) {
            return Status::failed(path + " is not a regular file");
        }
        const std::uint64_t size = st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0;
        out = std::make_unique<PosixReadFile>(std::move(opened), path, size);
        return Status::ok();
    }

#ifdef __APPLE__
    Status sync_with_new_file(AppendFile& append, const std::string& path, ByteSpan data) override {
        Fd staged;
        const Status opened_file = open_new(path, staged);
        if (!opened_file.is_ok()) return opened_file;

        // Both pre-publication flushes are independent. The directory rename
        // still waits for both to finish, and each keeps its full durability barrier.
        struct Flushes {
            AppendFile& append;
            int staged;
            const std::string& path;
            ByteSpan data;
            Status wal;
            Status floor;
        } flushes{append, staged.get(), path, data, Status::ok(), Status::ok()};
        dispatch_apply_f(2, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), &flushes, [](void* context, std::size_t index) {
            auto& flush = *static_cast<Flushes*>(context);
            if (index == 0) {
                flush.wal = flush.append.sync();
            } else {
                flush.floor = write_and_sync(flush.staged, flush.path, flush.data);
            }
        });
        if (!flushes.wal.is_ok()) return flushes.wal;
        return flushes.floor;
    }
#endif

    Status rename(const std::string& from, const std::string& to) override {
        const std::string fd_dir = dir_of(from);
        const std::string td_dir = dir_of(to);
        if (fd_dir != td_dir) {
            return Status::refused("cross-directory rename not supported: " + from);
        }
        Fd temp;
        int dfd = dir_handle(fd_dir, temp);
        if (dfd < 0) {
            return os_error("open", fd_dir);
        }
        if (::renameat(dfd, name_of(from).c_str(), dfd, name_of(to).c_str()) != 0) {
            return os_error("renameat", from + " -> " + to);
        }
        return Status::ok();
    }

    Status remove(const std::string& path) override {
        Fd temp;
        const std::string d = dir_of(path);
        int dfd = dir_handle(d, temp);
        if (dfd < 0) {
            return os_error("open", d);
        }
        if (::unlinkat(dfd, name_of(path).c_str(), 0) != 0) {
            return os_error("unlinkat", path);
        }
        return Status::ok();
    }

    Status sync_dir(const std::string& dir) override {
        const Fd root(opened_or_spare([&] { return roots_->dup_of(dir); }));
        if (root.get() >= 0) {
            return full_sync(root.get(), dir);
        }
        Fd dfd(opened_or_spare([&] { return ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); }));
        if (dfd.get() < 0) {
            return os_error("open", dir);
        }
        return full_sync(dfd.get(), dir);
    }

    Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                       std::uint64_t* size_out) override {
        out.reset();
        const std::string dir = dir_of(path);
        Fd temp;
        const int dirfd = dir_handle(dir, temp);
        if (dirfd < 0) return os_error("open", dir);
        Fd parent(opened_or_spare([&] { return ::fcntl(dirfd, F_DUPFD_CLOEXEC, 0); }));
        if (parent.get() < 0) return os_error("fcntl F_DUPFD_CLOEXEC", dir);
        const std::string name = name_of(path);
        Fd opened(opened_or_spare([&] {
            return ::openat(parent.get(), name.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
        }));
        if (opened.get() < 0) return os_error("openat", path);
        struct stat st{};
        if (::fstat(opened.get(), &st) != 0) {
            return os_error("fstat", path);
        }
        if (!S_ISREG(st.st_mode)) {
            return Status::failed(path + " is not a regular file");
        }
        if (size_out != nullptr) {
            *size_out = st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0;
        }
        out = std::make_unique<PosixAppendFile>(std::move(opened), std::move(parent), path);
        return Status::ok();
    }

    Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        Fd opened;
        Status s = open_pinned(path, O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0, opened);
        if (!s.is_ok()) {
            return s;
        }
        if (::ftruncate(opened.get(), static_cast<off_t>(bytes)) != 0) {
            return os_error("ftruncate", path);
        }
        return full_sync(opened.get(), path);
    }

    Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) override {
        out.reset();
        Fd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (fd.get() < 0) {
            return os_error("open", dir);
        }
        return lock_fd(std::move(fd), dir, mode, out);
    }

    // lock() on a directory already open: the lock is taken on what `fd` is, whatever `dir` names now.
    Status lock_fd(Fd fd, const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) {
        out.reset();
        const std::string bad_fs = unlockable_filesystem(fd.get(), options_.test_fs_type);
        if (!bad_fs.empty()) {
            return Status::failed(dir + " is on " + bad_fs + "; keep nexus store on a local disk");
        }
        const bool exclusive = mode == LockMode::Exclusive;
        const std::uint64_t start = options_.now_ms();
        Fd gate;
        if (!options_.test_no_gate) {
            int gfd = ::openat(fd.get(), kGateName, (exclusive ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC);
            for (int tries = 0; exclusive && gfd < 0 && errno == ENOENT && tries < 64; ++tries) {
                gfd = ::openat(fd.get(), kGateName, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
                if (gfd < 0 && errno == EEXIST) {
                    gfd = ::openat(fd.get(), kGateName, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
                }
            }
            if (gfd < 0 && (exclusive || errno != ENOENT)) {
                return os_error("openat(gate)", dir);
            }
            gate.reset(gfd);
        }
        if (gate.get() >= 0 && !exclusive) {
            while (::flock(gate.get(), LOCK_SH | LOCK_NB) != 0) {
                if (errno == EINTR) continue;
                if (errno == EWOULDBLOCK) {
                    return Status::refused(dir + " has a writer waiting for the store lock");
                }
                return os_error("flock(gate)", dir);
            }
        }
        if (exclusive && gate.get() >= 0) {
            for (;;) {
                if (::flock(gate.get(), LOCK_EX | LOCK_NB) == 0) {
                    break;
                }
                if (errno == EINTR) continue;
                if (errno != EWOULDBLOCK) return os_error("flock(gate)", dir);
                if (::flock(gate.get(), LOCK_SH | LOCK_NB) != 0) {
                    return Status::busy(dir + " is being opened by another writer holding its gate");
                }
                ::flock(gate.get(), LOCK_UN);
                if (options_.now_ms() - start >= options_.reader_wait_ms) {
                    return Status::busy(dir + " is held by readers past timeout");
                }
                options_.sleep_ms(kLockRetryMs);
            }
        }
        const int want = exclusive ? LOCK_EX : LOCK_SH;
        for (;;) {
            if (::flock(fd.get(), want | LOCK_NB) == 0) {
                break;
            }
            if (errno == EINTR) continue;
            if (errno != EWOULDBLOCK) {
                return os_error("flock", dir);
            }
            bool shared_free = false;
            if (exclusive && ::flock(fd.get(), LOCK_SH | LOCK_NB) == 0) {
                shared_free = true;
                ::flock(fd.get(), LOCK_UN);
            }
            if (!exclusive || !shared_free) {
                return Status::busy(dir + " is locked by another writer");
            }
            if (options_.now_ms() - start >= options_.reader_wait_ms) {
                return Status::busy(dir + " is held by readers past timeout");
            }
            options_.sleep_ms(kLockRetryMs);
        }
        if (exclusive) {
            Status kept = verify_lock_enforced(fd.get(), dir, options_.test_locks_ignored);
            if (!kept.is_ok()) {
                return kept;
            }
        }
        out = std::make_unique<PosixLock>(std::move(fd), roots_, dir);
        return Status::ok();
    }

    Status adopt_lock(const std::string& dir, int descriptor, std::unique_ptr<FileLock>& out) override {
        out.reset();
        struct stat held{};
        struct stat named{};
        if (descriptor < 0 || ::fstat(descriptor, &held) != 0 || !S_ISDIR(held.st_mode)) {
            return Status::failed("handed lock descriptor for " + dir + " is not an open directory");
        }
        if (::stat(dir.c_str(), &named) != 0 || named.st_dev != held.st_dev || named.st_ino != held.st_ino) {
            return Status::failed("handed lock descriptor does not match " + dir);
        }
        if (::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
            return Status::busy("store " + dir + " is held by another process");
        }
        Status kept = verify_lock_enforced(descriptor, dir, options_.test_locks_ignored);
        if (!kept.is_ok()) {
            return kept;
        }
        const int copy = ::fcntl(descriptor, F_DUPFD_CLOEXEC, 0);
        if (copy < 0) {
            return os_error("fcntl F_DUPFD_CLOEXEC", dir);
        }
        out = std::make_unique<PosixLock>(Fd(copy), roots_, dir);
        return Status::ok();
    }

    // Spare descriptors, given up one at a time when the process has no other left (opened below) and taken again here.
    // A commit needs two at a time (its directory and a file), publishing a compaction four (the new log and its
    // directory, the old log and its directory); the rest are for a compaction's worker, which may open files meanwhile.
    Status ready_to_commit() override {
        std::lock_guard<std::mutex> lock(spares_mu_);
        while (spares_.size() < kSpares) {
            Fd spare(roots_->open_any());
            if (spare.get() < 0) break;
            spares_.push_back(std::move(spare));
        }
        if (spares_.size() >= kSparesNeeded) return Status::ok();
        return Status::refused("the server has no descriptor left for the store; nothing was written, retry");
    }

private:
    static constexpr std::size_t kSpares = 8;
    static constexpr std::size_t kSparesNeeded = 4;

    // `open_call`'s descriptor; when the process (or the system) has none left, with a spare one given up for it.
    template <class OpenCall>
    int opened_or_spare(OpenCall&& open_call) const {
        int fd = open_call();
        if (fd >= 0 || (errno != EMFILE && errno != ENFILE)) return fd;
        std::lock_guard<std::mutex> lock(spares_mu_);
        while (!spares_.empty()) {
            spares_.pop_back();
            fd = open_call();
            if (fd >= 0 || (errno != EMFILE && errno != ENFILE)) return fd;
        }
        return fd;
    }

    int dir_handle(const std::string& dir, Fd& owned_temp) const {
        owned_temp.reset(opened_or_spare([&] { return roots_->dup_of(dir); }));
        if (owned_temp.get() >= 0) {
            return owned_temp.get();
        }
        owned_temp.reset(opened_or_spare([&] { return ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); }));
        return owned_temp.get();
    }

    Status open_new(const std::string& path, Fd& opened) const {
        return open_pinned(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600, opened);
    }

    static Status write_and_sync(int fd, const std::string& path, ByteSpan data) {
        const Status written = write_all(fd, data, path);
        if (!written.is_ok()) return written;
        return full_sync(fd, path);
    }

    Status open_pinned(const std::string& path, int flags, mode_t mode, Fd& out) const {
        Fd temp;
        const std::string d = dir_of(path);
        const int dfd = dir_handle(d, temp);
        if (dfd < 0) {
            return os_error("open", d);
        }
        const std::string name = name_of(path);
        const int r = opened_or_spare([&] {
            return (flags & O_CREAT) != 0 ? ::openat(dfd, name.c_str(), flags, mode)
                                          : ::openat(dfd, name.c_str(), flags);
        });
        if (r < 0) {
            return os_error("openat", path);
        }
        out.reset(r);
        return Status::ok();
    }

    PosixFsOptions options_;
    std::shared_ptr<Roots> roots_;
    mutable std::mutex spares_mu_;
    mutable std::vector<Fd> spares_;
};

} // namespace

std::unique_ptr<Fs> make_os_fs(PosixFsOptions options) {
    return std::make_unique<PosixFs>(std::move(options));
}

Status lock_dir_at(int dir_fd, const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out,
                   PosixFsOptions options) {
    out.reset();
    struct stat st{};
    if (dir_fd < 0 || ::fstat(dir_fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return Status::failed("lock " + dir + ": the descriptor is not an open directory");
    }
    Fd fd(::fcntl(dir_fd, F_DUPFD_CLOEXEC, 0));
    if (fd.get() < 0) {
        return os_error("fcntl F_DUPFD_CLOEXEC", dir);
    }
    PosixFs fs(std::move(options));
    return fs.lock_fd(std::move(fd), dir, mode, out);
}

} // namespace nexus::app::store

#endif // !_WIN32
