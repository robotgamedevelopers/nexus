// The side-by-side importer: the v1 reader, the v2 root guard and sink, a run, and the state a directory is in.
// importer.h says what each part holds.
#include "importer.h"
#include "clone_tree.h"
#include "importer_v1_state.h"

#include "v1_parsers.h"

#include "../engine/import_hold.h"
#include "../store/fs.h"
#include "../store/store.h"
#include "nexus/vault/types.h"
#include "../../core/crypto/pq_sign.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <tuple>
#include <utility>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

Status from_store(const store::Status& st, std::string_view what) {
    if (st.is_ok()) return Status::Ok();
    if (st.code() == store::Status::Code::Refused) return Status::Refused(std::string(what) + ": " + st.message());
    return Status::IoError(std::string(what) + ": " + st.message());
}

// Splits a relative path into components, refusing absolute paths and "", "." and ".." components.
bool split_rel(std::string_view rel, std::vector<std::string>& parts) {
    parts.clear();
    if (rel.empty()) return true;
    if (rel.front() == '/') return false;
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t slash = rel.find('/', start);
        const std::size_t end = slash == std::string_view::npos ? rel.size() : slash;
        const std::string_view part = rel.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (part.find('\0') != std::string_view::npos) return false;
        parts.emplace_back(part);
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

#if !defined(_WIN32)
class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() {
        if (fd_ >= 0) ::close(fd_);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd_(o.release()) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            if (fd_ >= 0) ::close(fd_);
            fd_ = o.release();
        }
        return *this;
    }
    int get() const { return fd_; }
    int release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

private:
    int fd_;
};

std::string errno_text(int e) { return std::string(std::strerror(e)); }

// An open of v1 that failed. Out of descriptors is Busy here, never taken for a change to v1 (verify maps a refused
// open to "changed"); run_import turns it into a refusal that says why: every v1 file and directory read is held open
// until the run ends (the snapshot, V1Source::verify), and run_import has already raised its own limit as far as the
// system lets it.
Status open_failed(const std::string& what, int e) {
    if (e == EMFILE || e == ENFILE) {
        return Status::Busy(what + ": " + errno_text(e) + ": the import holds every v1 file it reads open for its "
                                                              "snapshot of v1, and ran out of file descriptors",
                               "raise the limit of open files (ulimit -n) and run the import again");
    }
    // One file shut to this login is that file's fault, not the disk's: a kind may go on without it, and says so.
    if (e == EACCES || e == EPERM) return Status::Refused(what + ": " + errno_text(e));
    return Status::IoError(what + ": " + errno_text(e));
}

std::int64_t mtime_ns_of(const struct stat& st) {
#if defined(__APPLE__)
    return static_cast<std::int64_t>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    return static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
}

std::int64_t ctime_ns_of(const struct stat& st) {
#if defined(__APPLE__)
    return static_cast<std::int64_t>(st.st_ctimespec.tv_sec) * 1000000000LL + st.st_ctimespec.tv_nsec;
#else
    return static_cast<std::int64_t>(st.st_ctim.tv_sec) * 1000000000LL + st.st_ctim.tv_nsec;
#endif
}

// A secret file's stamp in the receipt (V1ReadRecord).
std::string stamp_of(const struct stat& st) {
    return std::to_string(static_cast<std::uint64_t>(st.st_ino)) + " " + std::to_string(mtime_ns_of(st)) + " " +
           std::to_string(ctime_ns_of(st));
}

// Reads `length` bytes from the start of `fd`, in pieces of at most kV1StreamPiece, hashing them. A file that ends
// first was cut under the read.
Status pump(int fd, std::string_view rel, std::uint64_t length,
            const std::function<Status(std::string_view)>& piece, std::string& sha256) {
    nexus::core::crypto::Sha256Stream sum;
    std::string buf(static_cast<std::size_t>(std::min<std::uint64_t>(kV1StreamPiece, length)), '\0');
    std::uint64_t done = 0;
    while (done < length) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), length - done));
        const ssize_t got = ::pread(fd, buf.data(), want, static_cast<off_t>(done));
        if (got < 0) {
            if (errno == EINTR) continue;
            return Status::IoError("import: read " + std::string(rel) + ": " + errno_text(errno));
        }
        if (got == 0) {
            return Status::ConcurrentV1Mutation("import: v1 file " + std::string(rel) + " ended at " +
                                                    std::to_string(done) + " of the " + std::to_string(length) +
                                                    " bytes it had when opened: it was cut while it was read",
                                                "run the import again");
        }
        const std::string_view chunk(buf.data(), static_cast<std::size_t>(got));
        sum.update(chunk);
        done += static_cast<std::uint64_t>(got);
        if (piece) {
            if (const Status st = piece(chunk); !st.ok()) return st;
        }
    }
    sha256 = sum.finish_hex();
    return Status::Ok();
}

// The canonical absolute form of an existing directory, or of a not-yet-existing last component under an existing
// parent. `exists` says which.
Status canonical_dir(const std::string& path, std::string& out, bool& exists) {
    exists = false;
    if (path.empty()) return Status::Refused("empty path");
    char buf[PATH_MAX];
    if (::realpath(path.c_str(), buf) != nullptr) {
        struct stat st{};
        if (::stat(buf, &st) != 0) return Status::IoError("stat " + path + ": " + errno_text(errno));
        if (!S_ISDIR(st.st_mode)) return Status::Refused(path + " is not a directory");
        out = buf;
        exists = true;
        return Status::Ok();
    }
    if (errno != ENOENT) return Status::IoError("resolve " + path + ": " + errno_text(errno));
    std::string trimmed = path;
    while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
    const std::size_t slash = trimmed.rfind('/');
    const std::string parent = slash == std::string::npos ? "." : (slash == 0 ? "/" : trimmed.substr(0, slash));
    const std::string leaf = slash == std::string::npos ? trimmed : trimmed.substr(slash + 1);
    if (leaf.empty() || leaf == "." || leaf == "..") return Status::Refused("refusing path " + path);
    if (::realpath(parent.c_str(), buf) == nullptr) {
        return Status::Refused("the directory above " + path + " does not exist");
    }
    out = std::string(buf) + (std::string(buf) == "/" ? "" : "/") + leaf;
    // realpath said ENOENT, so anything here is a symbolic link to nowhere: never made into, never followed.
    struct stat lst{};
    if (::lstat(out.c_str(), &lst) == 0) return Status::Refused(path + " is a symbolic link to nothing");
    if (errno != ENOENT) return Status::IoError("lstat " + path + ": " + errno_text(errno));
    return Status::Ok();
}

// Is the directory (dev, ino) the directory open at `start` (`path`), or one of its ancestors? Walks ".." from the descriptor up
// to the file system's root, so every spelling of a directory (a link, a macOS firmlink such as
// /System/Volumes/Data/Users for /Users, a bind mount) is compared by what it is, not by its name. What is above is asked what it
// is and never opened: the import has nothing to read there, and may not be allowed to (the switch's rehearsal, ~/.nexus).
Status is_self_or_ancestor(int start, const std::string& path, dev_t dev, ino_t ino, bool& found) {
    found = false;
    struct stat st{};
    if (::fstat(start, &st) != 0) return Status::IoError("import: fstat " + path + ": " + errno_text(errno));
    for (std::string up = "..";; up += "/..") {
        if (st.st_dev == dev && st.st_ino == ino) {
            found = true;
            return Status::Ok();
        }
        struct stat above{};
        if (::fstatat(start, up.c_str(), &above, 0) != 0) {
            return Status::IoError("import: stat " + path + "/" + up + ": " + errno_text(errno));
        }
        if (above.st_dev == st.st_dev && above.st_ino == st.st_ino) return Status::Ok();  // the root: its .. is itself
        st = above;
    }
}

Status sync_fd(int fd, const std::string& what) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return Status::Ok();
#endif
    if (::fsync(fd) != 0) return Status::IoError("import: fsync " + what + ": " + errno_text(errno));
    return Status::Ok();
}

store::Status store_os(const char* what, const std::string& path) {
    const int e = errno;
    const std::string msg = std::string(what) + " " + path + ": " + errno_text(e);
    if (e == ENOENT) return store::Status::not_found(msg);
    if (e == EEXIST) return store::Status::refused(msg + " (it already exists; an import makes everything new)");
    if (e == ELOOP || e == ENOTDIR) return store::Status::refused(msg + " (a symbolic link is never followed)");
    return store::Status::failed(msg);
}

class PinnedAppend final : public store::AppendFile {
public:
    PinnedAppend(Fd fd, std::string path) : fd_(std::move(fd)), path_(std::move(path)) {}
    store::Status size(std::uint64_t& bytes) const override {
        struct stat st{};
        if (::fstat(fd_.get(), &st) != 0) return store_os("fstat", path_);
        bytes = static_cast<std::uint64_t>(st.st_size);
        return store::Status::ok();
    }
    store::Status append(store::ByteSpan data) override {
        std::size_t done = 0;
        while (done < data.size()) {
            const ssize_t w = ::write(fd_.get(), data.data() + done, data.size() - done);
            if (w < 0) {
                if (errno == EINTR) continue;
                return store_os("write", path_);
            }
            done += static_cast<std::size_t>(w);
        }
        return store::Status::ok();
    }
    store::Status sync() override {
        const Status st = sync_fd(fd_.get(), path_);
        return st.ok() ? store::Status::ok() : store::Status::failed(st.message);
    }

private:
    Fd fd_;
    std::string path_;
};

// The v2 side's real file system in a run: --to opened once, O_DIRECTORY | O_NOFOLLOW, and every operation made
// relative to that descriptor, each directory below it opened O_DIRECTORY | O_NOFOLLOW in turn. A link or a rename
// put in place of --to, or of any directory under it, after the run opened it cannot redirect an operation. Below
// --to, a directory that already exists is refused (the run checked --to empty) and files are created O_EXCL; a file
// opened again (the store's log) must have one name. The store's lock is taken through the descriptor too
// (store::lock_dir_at).
class PinnedFs final : public store::Fs {
public:
    PinnedFs(std::string root, Fd root_fd) : root_(std::move(root)), root_fd_(std::move(root_fd)) {}

    store::Status make_dir(const std::string& dir) override {
        if (dir == root_) return store::Status::ok();
        Fd parent;
        std::string leaf;
        if (auto st = parent_of(dir, parent, leaf); !st.is_ok()) return st;
        if (::mkdirat(parent.get(), leaf.c_str(), 0700) != 0) return store_os("mkdir", dir);
        return store::Status::ok();
    }
    store::Status list(const std::string& dir, std::vector<std::string>& names) override {
        names.clear();
        Fd d;
        if (auto st = open_dir(dir, d); !st.is_ok()) return st;
        DIR* listing = ::fdopendir(d.get());
        if (listing == nullptr) return store_os("fdopendir", dir);
        (void)d.release();
        // --to's own descriptor is a duplicate of the run's, sharing its read position: a listing before this one
        // left it at the end, and would make --to read as empty. Every listing starts from the first entry.
        ::rewinddir(listing);
        for (;;) {
            errno = 0;  // a read that fails ends a listing as its end does
            const struct dirent* const e = ::readdir(listing);
            if (e == nullptr) break;
            if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
            names.emplace_back(e->d_name);
        }
        const auto st = errno != 0 ? store_os("list", dir) : store::Status::ok();
        ::closedir(listing);
        if (!st.is_ok()) return st;
        std::sort(names.begin(), names.end());
        return store::Status::ok();
    }
    store::Status read_whole(const std::string& path, store::Bytes& out) override {
        out.clear();
        Fd f;
        if (auto st = open_leaf(path, O_RDONLY | O_NONBLOCK, 0, f); !st.is_ok()) return st;
        struct stat st{};
        if (::fstat(f.get(), &st) != 0) return store_os("fstat", path);
        if (!S_ISREG(st.st_mode)) return store::Status::refused(path + " is not a regular file");
        std::uint8_t chunk[65536];
        for (;;) {
            const ssize_t got = ::read(f.get(), chunk, sizeof(chunk));
            if (got < 0) {
                if (errno == EINTR) continue;
                return store_os("read", path);
            }
            if (got == 0) break;
            out.insert(out.end(), chunk, chunk + got);
        }
        return store::Status::ok();
    }
    store::Status write_new(const std::string& path, store::ByteSpan data) override {
        Fd f;
        if (auto st = open_leaf(path, O_WRONLY | O_CREAT | O_EXCL, 0600, f); !st.is_ok()) return st;
        PinnedAppend file(std::move(f), path);
        if (auto st = file.append(data); !st.is_ok()) return st;
        return file.sync();
    }
    store::Status rename(const std::string& from, const std::string& to) override {
        Fd from_dir, to_dir;
        std::string from_leaf, to_leaf;
        if (auto st = parent_of(from, from_dir, from_leaf); !st.is_ok()) return st;
        if (auto st = parent_of(to, to_dir, to_leaf); !st.is_ok()) return st;
        if (::renameat(from_dir.get(), from_leaf.c_str(), to_dir.get(), to_leaf.c_str()) != 0) {
            return store_os("rename", from + " -> " + to);
        }
        return store::Status::ok();
    }
    store::Status remove(const std::string& path) override {
        Fd parent;
        std::string leaf;
        if (auto st = parent_of(path, parent, leaf); !st.is_ok()) return st;
        if (::unlinkat(parent.get(), leaf.c_str(), 0) != 0) return store_os("unlink", path);
        return store::Status::ok();
    }
    store::Status sync_dir(const std::string& dir) override {
        Fd d;
        if (auto st = open_dir(dir, d); !st.is_ok()) return st;
        const Status st = sync_fd(d.get(), dir);
        return st.ok() ? store::Status::ok() : store::Status::failed(st.message);
    }
    store::Status open_append(const std::string& path, std::unique_ptr<store::AppendFile>& out,
                              std::uint64_t* size_out) override {
        out.reset();
        Fd f;
        if (auto st = open_leaf(path, O_WRONLY | O_CREAT | O_APPEND, 0600, f); !st.is_ok()) return st;
        if (auto st = one_link(f, path); !st.is_ok()) return st;
        auto file = std::make_unique<PinnedAppend>(std::move(f), path);
        if (size_out != nullptr) {
            if (auto st = file->size(*size_out); !st.is_ok()) return st;
        }
        out = std::move(file);
        return store::Status::ok();
    }
    store::Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        Fd f;
        if (auto st = open_leaf(path, O_WRONLY, 0, f); !st.is_ok()) return st;
        if (auto st = one_link(f, path); !st.is_ok()) return st;
        if (::ftruncate(f.get(), static_cast<off_t>(bytes)) != 0) return store_os("ftruncate", path);
        const Status st = sync_fd(f.get(), path);
        return st.ok() ? store::Status::ok() : store::Status::failed(st.message);
    }
    store::Status lock(const std::string& dir, store::LockMode mode, std::unique_ptr<store::FileLock>& out) override {
        // Locked through the descriptor walked to, never by path again: a link or a rename put in place of the
        // directory after the walk cannot move the lock, or the gate file it makes, outside --to.
        Fd d;
        if (auto st = open_dir(dir, d); !st.is_ok()) return st;  // it must be a real directory under --to
        return store::lock_dir_at(d.get(), dir, mode, out);
    }
    store::Status adopt_lock(const std::string& dir, int, std::unique_ptr<store::FileLock>&) override {
        return store::Status::refused("import: no adopted lock under " + dir);
    }
    // ImportSink::place: the directory of `path`, walked to as every other, and nothing at its name.
    Status place(const std::string& path, const ImportSink::Maker& make) const {
        Fd parent;
        std::string leaf;
        if (const auto st = parent_of(path, parent, leaf); !st.is_ok()) return Status::IoError("import: place " + path + ": " + st.message());
        struct stat there{};
        if (::fstatat(parent.get(), leaf.c_str(), &there, AT_SYMLINK_NOFOLLOW) == 0) {
            return Status::Refused("import: " + path + " is there already");
        }
        if (errno != ENOENT) return Status::IoError("import: lstat " + path + ": " + errno_text(errno));
        return make(parent.get(), leaf);
    }
    int root_fd() const noexcept { return root_fd_.get(); }

private:
    // `path` relative to --to, in components; the root itself is no components.
    store::Status components(const std::string& path, std::vector<std::string>& parts) const {
        if (!path_within_root(root_, path)) return store::Status::refused("import: " + path + " is outside " + root_);
        parts.clear();
        if (path == root_) return store::Status::ok();
        if (!split_rel(std::string_view(path).substr(root_.size() + 1), parts)) {
            return store::Status::refused("import: refusing " + path);
        }
        return store::Status::ok();
    }
    store::Status walk(const std::vector<std::string>& parts, std::size_t count, const std::string& path, Fd& out) const {
        Fd cur(::fcntl(root_fd_.get(), F_DUPFD_CLOEXEC, 0));
        if (cur.get() < 0) return store_os("dup", root_);
        for (std::size_t i = 0; i < count; ++i) {
            Fd next(::openat(cur.get(), parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (next.get() < 0) return store_os("open", path);
            cur = std::move(next);
        }
        out = std::move(cur);
        return store::Status::ok();
    }
    store::Status open_dir(const std::string& dir, Fd& out) const {
        std::vector<std::string> parts;
        if (auto st = components(dir, parts); !st.is_ok()) return st;
        return walk(parts, parts.size(), dir, out);
    }
    store::Status parent_of(const std::string& path, Fd& parent, std::string& leaf) const {
        std::vector<std::string> parts;
        if (auto st = components(path, parts); !st.is_ok()) return st;
        if (parts.empty()) return store::Status::refused("import: " + path + " is --to itself");
        leaf = parts.back();
        return walk(parts, parts.size() - 1, path, parent);
    }
    // An existing file these two open without O_EXCL (the store's log, opened again) must be a regular file with one
    // name: a hard link planted under --to to a file outside it has two, and is never written through.
    static store::Status one_link(const Fd& f, const std::string& path) {
        struct stat st{};
        if (::fstat(f.get(), &st) != 0) return store_os("fstat", path);
        if (!S_ISREG(st.st_mode)) return store::Status::refused("import: " + path + " is not a regular file");
        if (st.st_nlink != 1) {
            return store::Status::refused("import: " + path + " has " + std::to_string(st.st_nlink) +
                                          " names (a hard link is never written through)");
        }
        return store::Status::ok();
    }
    store::Status open_leaf(const std::string& path, int flags, mode_t mode, Fd& out) const {
        Fd parent;
        std::string leaf;
        if (auto st = parent_of(path, parent, leaf); !st.is_ok()) return st;
        Fd f(::openat(parent.get(), leaf.c_str(), flags | O_NOFOLLOW | O_CLOEXEC, mode));
        if (f.get() < 0) return store_os("open", path);
        out = std::move(f);
        return store::Status::ok();
    }

    std::string root_;
    Fd root_fd_;
};
#endif

// ---- The root guard ----

class RootedFs final : public store::Fs {
public:
    RootedFs(store::Fs& inner, std::string root) : inner_(inner), root_(std::move(root)) {}

    store::Status make_dir(const std::string& dir) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.make_dir(dir);
    }
    store::Status list(const std::string& dir, std::vector<std::string>& names) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.list(dir, names);
    }
    store::Status read_whole(const std::string& path, store::Bytes& out) override {
        if (!inside(path)) return refuse(path);
        return inner_.read_whole(path, out);
    }
    store::Status write_new(const std::string& path, store::ByteSpan data) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.write_new(path, data);
    }
    store::Status sync_with_new_file(store::AppendFile& append, const std::string& path,
                                     store::ByteSpan data) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.sync_with_new_file(append, path, data);
    }
    store::Status rename(const std::string& from, const std::string& to) override {
        if (!inside(from) || from == root_) return refuse(from);
        if (!inside(to) || to == root_) return refuse(to);
        return inner_.rename(from, to);
    }
    store::Status remove(const std::string& path) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.remove(path);
    }
    store::Status sync_dir(const std::string& dir) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.sync_dir(dir);
    }
    store::Status open_append(const std::string& path, std::unique_ptr<store::AppendFile>& out,
                              std::uint64_t* size_out) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.open_append(path, out, size_out);
    }
    store::Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        if (!inside(path) || path == root_) return refuse(path);
        return inner_.truncate_and_sync(path, bytes);
    }
    store::Status lock(const std::string& dir, store::LockMode mode, std::unique_ptr<store::FileLock>& out) override {
        if (!inside(dir)) return refuse(dir);
        return inner_.lock(dir, mode, out);
    }
    store::Status adopt_lock(const std::string& dir, int, std::unique_ptr<store::FileLock>&) override {
        return refuse(dir);  // a descriptor from elsewhere is never the importer's
    }

private:
    bool inside(const std::string& path) const { return path_within_root(root_, path); }
    store::Status refuse(const std::string& path) const {
        return store::Status::refused("import: refusing " + path + ", which is outside " + root_);
    }

    store::Fs& inner_;
    std::string root_;
};

// ---- The receipt ----

std::string receipt_text(const ImportReport& rep) {
    std::string out = "nexus-import 1\n";
    out += "from\t" + std::to_string(rep.from_inode) + "\t" + rep.from + "\n";
    // Whether v1 was stopped, so that everything is here (V1Source::stopped), and the home its secrets were read in: the
    // gate's (importer_gate.cpp).
    out += std::string("stopped\t") + (rep.stopped ? "1" : "0") + "\n";
    if (!rep.home.empty()) out += "home\t" + rep.home + "\n";
    if (!rep.client.empty()) out += "client\t" + rep.client + "\n";
    // The store it wrote, by what is in it and not by its place: the last sequence and v2's server id, drawn for this import.
    out += "store\t" + (rep.store ? "1\t" + std::to_string(rep.store_seq) + "\t" + (rep.server.empty() ? "-" : rep.server)
                                  : std::string("0")) + "\n";
    for (const auto& [name, tally] : rep.kinds) {
        out += "kind\t" + name + "\t" + std::to_string(tally.count) + "\t" + tally.sha256 + "\n";
    }
    for (const auto& [name, line] : rep.notices) {
        std::string one = line;
        std::replace_if(one.begin(), one.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
        out += "notice\t" + name + "\t" + one + "\n";
    }
    for (const auto& r : rep.v1_reads) {
        out += "read\t" + r.rel_path + "\t" + std::to_string(r.size) + "\t" + r.sha256 +
               (r.stamp.empty() ? std::string() : "\t" + r.stamp) + "\n";
    }
    for (const auto& l : rep.v1_links) {
        out += "link\t" + l.rel_path + "\t" + l.target + "\n";
    }
    for (const auto& n : rep.notes) {
        out += "note\t" + n + "\n";
    }
    return out;
}

bool valid_kind_name(std::string_view name) {
    if (name.empty()) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

void tell(ImportObserver* obs, std::string_view step, std::string_view kind = {}) {
    if (obs != nullptr) obs->on_step(step, kind);
}

}  // namespace

// ---- V1Source ----

V1Source::~V1Source() {
#if !defined(_WIN32)
    if (root_fd_ >= 0) ::close(root_fd_);
    for (const auto& f : files_seen_) {
        if (f.pin >= 0) ::close(f.pin);
    }
    for (const auto& d : dirs_seen_) {
        if (d.pin >= 0) ::close(d.pin);
    }
#endif
}

Status V1Source::open(const std::string& v1_dir, std::unique_ptr<V1Source>& out) {
    out.reset();
#if defined(_WIN32)
    (void)v1_dir;
    return Status::Refused("import: not built for Windows");
#else
    std::string canon;
    bool exists = false;
    if (const Status st = canonical_dir(v1_dir, canon, exists); !st.ok()) return st;
    if (!exists) return Status::Refused("import: the v1 directory " + v1_dir + " does not exist");
    const int fd = ::open(canon.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return Status::IoError("import: open " + canon + ": " + errno_text(errno));
    std::unique_ptr<V1Source> src(new V1Source());
    src->root_ = canon;
    src->root_fd_ = fd;
    out = std::move(src);
    return Status::Ok();
#endif
}

Status V1Source::open_parent(std::string_view rel, int& dir_fd, std::string& leaf, bool& exists) const {
    dir_fd = -1;
    exists = false;
#if defined(_WIN32)
    (void)rel;
    (void)leaf;
    return Status::Refused("import: not built for Windows");
#else
    std::vector<std::string> parts;
    if (!split_rel(rel, parts) || parts.empty()) {
        return Status::Refused("import: refusing v1 path \"" + std::string(rel) + "\"");
    }
    leaf = parts.back();
    Fd cur(::fcntl(root_fd_, F_DUPFD_CLOEXEC, 0));
    if (cur.get() < 0) return open_failed("import: dup", errno);
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        const int next = ::openat(cur.get(), parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            if (errno == ENOENT) return Status::Ok();
            if (errno == ELOOP || errno == ENOTDIR) {
                return Status::Refused("import: v1 path " + std::string(rel) + ": " + parts[i] +
                                       " is not a directory (a symbolic link is never followed)");
            }
            return open_failed("import: open " + std::string(rel), errno);
        }
        Fd replaced(next);
        std::swap(cur, replaced);
    }
    dir_fd = cur.release();
    exists = true;
    return Status::Ok();
#endif
}

Status V1Source::read_file_bounded(std::string_view rel, std::size_t max_bytes, std::string& out, bool& exists) {
    V1ReadBounds bounds;
    bounds.max_bytes = max_bytes;
    return read_file(rel, out, exists, V1Growth::Replaced, bounds);
}

Status V1Source::read_file(std::string_view rel, std::string& out, bool& exists, V1Growth growth,
                           const V1ReadBounds& bounds) {
    out.clear();
    return stream_file(
        rel,
        [&out](std::string_view piece) {
            out.append(piece.data(), piece.size());
            return Status::Ok();
        },
        exists, kV1WholeFile, growth, bounds);
}

#if !defined(_WIN32)
// Whether the file `st`, named `leaf` in `dir`, has beside it the name v1's own write of it began under.
static bool has_tmp_name(int dir, const std::string& leaf, const struct stat& st) {
    const int fd = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    DIR* list = ::fdopendir(fd);
    if (list == nullptr) {
        ::close(fd);
        return false;
    }
    bool found = false;
    while (const dirent* e = found ? nullptr : ::readdir(list)) {
        const std::string name = e->d_name;
        struct stat other {};
        found = name.size() > leaf.size() + 5 && name.compare(0, leaf.size() + 1, leaf + ".") == 0 &&
                name.compare(name.size() - 4, 4, ".tmp") == 0 &&
                ::fstatat(dir, e->d_name, &other, AT_SYMLINK_NOFOLLOW) == 0 && other.st_dev == st.st_dev &&
                other.st_ino == st.st_ino;
    }
    ::closedir(list);
    return found;
}
#endif

Status V1Source::read_secret(std::string_view rel, std::size_t max_bytes, vault::SecretBytes& out, bool& exists) {
    out.clear();
    exists = false;
#if defined(_WIN32)
    (void)rel;
    (void)max_bytes;
    return Status::Refused("import: not built for Windows");
#else
    if (sealed_) return Status::Refused("import: v1 file " + std::string(rel) + " holds a secret and is read once, in read()");
    int raw = -1;
    if (const Status st = open_leaf(rel, raw, exists); !st.ok()) return st;
    FileSeen seen;
    seen.rel = std::string(rel);
    if (!exists) {
        files_seen_.push_back(std::move(seen));
        reads_.push_back(V1ReadRecord{std::string(rel), 0, std::string(kV1Absent), {}});
        return Status::Ok();
    }
    Fd fd(raw);
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) return Status::IoError("import: fstat " + std::string(rel) + ": " + errno_text(errno));
    const auto size = static_cast<std::uint64_t>(st.st_size);
    if (size > max_bytes) {
        return Status::Refused("import: v1 file " + std::string(rel) + " is " + std::to_string(size) +
                               " bytes, which exceeds the " + std::to_string(max_bytes) + " it is read within");
    }
    vault::SecretBytes bytes(static_cast<std::size_t>(size));  // read in place: no other buffer ever holds it
    for (std::size_t at = 0; at < bytes.size();) {
        const ssize_t got = ::read(fd.get(), bytes.data() + at, bytes.size() - at);
        if (got < 0) {
            if (errno == EINTR) continue;
            return Status::IoError("import: read " + std::string(rel) + ": " + errno_text(errno));
        }
        if (got == 0) {
            return Status::ConcurrentV1Mutation("import: v1 file " + std::string(rel) + " was cut while it was read",
                                                "run the import again");
        }
        at += static_cast<std::size_t>(got);
    }
    seen.exists = true;
    seen.dev = static_cast<std::uint64_t>(st.st_dev);
    seen.ino = static_cast<std::uint64_t>(st.st_ino);
    seen.size = seen.length = size;
    seen.mtime_ns = mtime_ns_of(st);
    seen.ctime_ns = ctime_ns_of(st);
    seen.pin = fd.release();
    files_seen_.push_back(std::move(seen));
    reads_.push_back(V1ReadRecord{std::string(rel), size, "-", stamp_of(st)});
    out = std::move(bytes);
    return Status::Ok();
#endif
}

Status V1Source::stamp_file(std::string_view rel, std::uint64_t& size, std::string& stamp, bool& exists) const {
    size = 0;
    stamp.clear();
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    int raw = -1;
    if (const Status st = open_leaf(rel, raw, exists); !st.ok() || !exists) return st;
    const Fd fd(raw);
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) return Status::IoError("import: fstat " + std::string(rel) + ": " + errno_text(errno));
    size = static_cast<std::uint64_t>(st.st_size);
    stamp = stamp_of(st);
    return Status::Ok();
#endif
}

Status V1Source::saw_file(std::string_view rel, std::uint64_t& size, bool& exists) {
    if (sealed_) return Status::Refused("import: v1 file " + std::string(rel) + " looked at after the snapshot was taken");
    std::string stamp;
    if (const Status st = stamp_file(rel, size, stamp, exists); !st.ok()) return st;
    if (exists) reads_.push_back(V1ReadRecord{std::string(rel), size, "-", stamp});
    return Status::Ok();
}

Status V1Source::clone_to(std::string_view rel, int to_dir, const std::string& to_name) const {
#if defined(_WIN32)
    (void)rel;
    (void)to_dir;
    (void)to_name;
    return Status::Refused("import: not built for Windows");
#else
    int parent_raw = -1;
    std::string leaf;
    bool exists = false;
    if (const Status st = open_parent(rel, parent_raw, leaf, exists); !st.ok()) return st;
    if (!exists) return Status::ConcurrentV1Mutation("import: v1 " + std::string(rel) + " is gone", "run the import again");
    const Fd parent(parent_raw);
    return clone_entry(parent.get(), leaf, to_dir, to_name, "v1's " + std::string(rel));
#endif
}

Status V1Source::open_leaf(std::string_view rel, int& fd, bool& exists) const {
    fd = -1;
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    int parent_raw = -1;
    std::string leaf;
    bool parent_exists = false;
    if (const Status st = open_parent(rel, parent_raw, leaf, parent_exists); !st.ok()) return st;
    if (!parent_exists) return Status::Ok();
    Fd parent(parent_raw);
    // What the leaf is, before anything opens it: only a regular file is opened (never a device or a pipe, whose
    // open alone can act), and it must still be the same file once open.
    struct stat before{};
    if (::fstatat(parent.get(), leaf.c_str(), &before, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) return Status::Ok();
        return Status::IoError("import: lstat " + std::string(rel) + ": " + errno_text(errno));
    }
    if (S_ISLNK(before.st_mode)) {
        return Status::Refused("import: v1 file " + std::string(rel) + " is a symbolic link; it is not followed");
    }
    if (!S_ISREG(before.st_mode)) return Status::Refused("import: v1 path " + std::string(rel) + " is not a regular file");
    const int raw = ::openat(parent.get(), leaf.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (raw < 0) return open_failed("import: open " + std::string(rel), errno);
    Fd opened(raw);
    struct stat st{};
    if (::fstat(opened.get(), &st) != 0) {
        return Status::IoError("import: fstat " + std::string(rel) + ": " + errno_text(errno));
    }
    // No name left: v1 renamed a new file over it between the open and here.
    if (!S_ISREG(st.st_mode) || st.st_dev != before.st_dev || st.st_ino != before.st_ino || st.st_nlink == 0) {
        return Status::ConcurrentV1Mutation("import: v1 file " + std::string(rel) + " changed while it was opened",
                                            "run the import again");
    }
    // v1 never links one of its files twice: a second link is one planted to a file outside v1, read through it. But a write
    // of a cairn's note (v1.0.80 tools/cairn/store.go writeNew) links "<name>" to its "<name>.<hex>.tmp" and then takes that
    // name away: cut between the two, the file has both, and is whole.
    if (st.st_nlink != 1 && !(st.st_nlink == 2 && has_tmp_name(parent.get(), leaf, st))) {
        return Status::Refused("import: v1 file " + std::string(rel) + " has " + std::to_string(st.st_nlink) +
                               " links; a file with more than one is not read");
    }
    fd = opened.release();
    exists = true;
    return Status::Ok();
#endif
}

void V1Source::saw(FileSeen seen) {
    file_at_.emplace(seen.rel, files_seen_.size());
    files_seen_.push_back(std::move(seen));
}

Status V1Source::stream_file(std::string_view rel, const std::function<Status(std::string_view)>& piece, bool& exists,
                             std::uint64_t limit, V1Growth growth, const V1ReadBounds& bounds) {
    exists = false;
#if defined(_WIN32)
    (void)rel;
    (void)piece;
    (void)limit;
    (void)growth;
    (void)bounds;
    return Status::Refused("import: not built for Windows");
#else
    // A file read before is read again from the file held open since, no further than then. After the snapshot that is
    // the only read there is. Before it, it keeps two kinds that read one append-only file agreeing: v1 may have
    // appended between the two reads, which verify() rightly does not call a change.
    const FileSeen* before = nullptr;
    for (auto [at, end] = file_at_.equal_range(rel); at != end; ++at) {
        const FileSeen& f = files_seen_[at->second];
        if (f.exists && (sealed_ || std::min(limit, f.size) <= f.length)) {
            before = &f;
            break;
        }
    }
    if (sealed_ && before == nullptr) {
        return Status::Refused("import: v1 file " + std::string(rel) +
                               " was not read before the snapshot was taken; a kind reads in read() every v1 "
                               "file it needs");
    }
    if (before != nullptr) {
        // From the file held open since it was read: what v1 has done to the path since does not matter.
        std::string sha;
        const std::uint64_t length = std::min(limit, before->length);
        Fd again;
        if (before->pin < 0) {  // V1Growth::Still
            const Status changed = Status::ConcurrentV1Mutation("import: v1 changed " + std::string(rel) +
                                                                    " during the import", "run the import again");
            int raw = -1;
            bool there = false;
            if (const Status st = open_leaf(rel, raw, there); !st.ok()) {
                return st.code == StatusCode::Refused ? changed : st;
            }
            again = Fd(raw);
            struct stat st{};
            if (!there || ::fstat(again.get(), &st) != 0 || static_cast<std::uint64_t>(st.st_dev) != before->dev ||
                static_cast<std::uint64_t>(st.st_ino) != before->ino ||
                static_cast<std::uint64_t>(st.st_size) != before->size || mtime_ns_of(st) != before->mtime_ns ||
                ctime_ns_of(st) != before->ctime_ns) {
                return changed;
            }
        }
        if (const Status pumped = pump(before->pin < 0 ? again.get() : before->pin, rel, length, piece, sha); !pumped.ok()) return pumped;
        if (length == before->length && sha != before->sha256) {
            return Status::ConcurrentV1Mutation("import: v1 changed " + std::string(rel) + " in place during the import",
                                                "remove the new directory and run the import again");
        }
        exists = true;
        reads_.push_back(V1ReadRecord{std::string(rel), length, sha, {}});
        return Status::Ok();
    }
    int raw = -1;
    if (const Status st = open_leaf(rel, raw, exists); !st.ok()) return st;
    if (!exists) {
        FileSeen seen;
        seen.rel = std::string(rel);
        saw(std::move(seen));
        saw_none(rel);  // so that one made after the import is seen by the release
        return Status::Ok();
    }
    Fd fd(raw);
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) return Status::IoError("import: fstat " + std::string(rel) + ": " + errno_text(errno));
    if (growth == V1Growth::Still && !stopped_) {
        return Status::Refused("import: v1 file " + std::string(rel) + " is read only once v1 is stopped");
    }
    // The bounds, on the file as it is open and before a byte of it is read; the read goes no further than this length.
    const auto size = static_cast<std::uint64_t>(st.st_size);
    if (size > bounds.max_bytes) {
        return Status::Refused("import: v1 file " + std::string(rel) + " is " + std::to_string(size) +
                               " bytes, which exceeds the " + std::to_string(bounds.max_bytes) + " it is read within");
    }
    if (bounds.own_only && (st.st_uid != ::geteuid() || (st.st_mode & 0022) != 0)) {
        return Status::Refused("import: v1 file " + std::string(rel) +
                                   " is not a file of this login's that only it can write, which v1 itself refuses to use",
                               "look at what it says; if it is right, make it this login's with mode 0600, else take it out");
    }
    if (bounds.exact && size != bounds.size) {
        return Status::Refused("import: v1 file " + std::string(rel) + " is " + std::to_string(size) +
                               " bytes, not the " + std::to_string(bounds.size) + " v1 recorded for it");
    }
    FileSeen seen;
    seen.rel = std::string(rel);
    seen.exists = true;
    seen.growth = growth;
    seen.dev = static_cast<std::uint64_t>(st.st_dev);
    seen.ino = static_cast<std::uint64_t>(st.st_ino);
    seen.size = size;
    seen.mtime_ns = mtime_ns_of(st);
    seen.ctime_ns = ctime_ns_of(st);
    // The length at the open: what a running v1 appends from here on is not part of this read.
    const std::uint64_t length = std::min<std::uint64_t>(seen.size, limit);
    if (const Status pumped = pump(fd.get(), rel, length, piece, seen.sha256); !pumped.ok()) return pumped;
    seen.length = length;
    reads_.push_back(V1ReadRecord{std::string(rel), length, seen.sha256, {}});
    if (growth != V1Growth::Still) seen.pin = fd.release();
    saw(std::move(seen));
    return Status::Ok();
#endif
}

Status V1Source::check_file(const FileSeen& seen, bool& same) const {
    same = false;
#if defined(_WIN32)
    (void)seen;
    return Status::Refused("import: not built for Windows");
#else
    int raw = -1;
    bool exists = false;
    const Status opened = open_leaf(seen.rel, raw, exists);
    if (opened.code == StatusCode::Refused || opened.code == StatusCode::ConcurrentV1Mutation) {
        return Status::Ok();  // now a link, not a file, or replaced as it was opened: changed
    }
    if (!opened.ok()) return opened;
    if (!exists || !seen.exists) {
        same = exists == seen.exists;
        return Status::Ok();
    }
    Fd fd(raw);
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) return Status::IoError("import: fstat " + seen.rel + ": " + errno_text(errno));
    if (static_cast<std::uint64_t>(st.st_dev) != seen.dev || static_cast<std::uint64_t>(st.st_ino) != seen.ino) {
        return Status::Ok();
    }
    const std::uint64_t size = static_cast<std::uint64_t>(st.st_size);
    if (seen.growth != V1Growth::Appends) {
        same = size == seen.size && mtime_ns_of(st) == seen.mtime_ns && ctime_ns_of(st) == seen.ctime_ns;
        return Status::Ok();
    }
    if (size < seen.length) return Status::Ok();
    std::string sha;
    const Status pumped = pump(fd.get(), seen.rel, seen.length, nullptr, sha);
    if (pumped.code == StatusCode::ConcurrentV1Mutation) return Status::Ok();
    if (!pumped.ok()) return pumped;
    same = sha == seen.sha256;
    return Status::Ok();
#endif
}

void V1Source::note_missing(std::string_view rel) {
    FileSeen seen;
    seen.rel = std::string(rel);
    saw(std::move(seen));
}

Status V1Source::prefix_sha256(std::string_view rel, std::uint64_t length, std::string& sha256) const {
    sha256.clear();
#if defined(_WIN32)
    (void)rel;
    (void)length;
    return Status::Refused("import: not built for Windows");
#else
    for (const auto& f : files_seen_) {
        if (f.rel != rel || !f.exists || f.pin < 0) continue;
        if (length > f.length) break;
        return pump(f.pin, rel, length, nullptr, sha256);
    }
    return Status::Refused("import: v1 file " + std::string(rel) + " was not read as far as " + std::to_string(length) +
                           " bytes");
#endif
}

Status V1Source::list_dir_kept(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists, V1Growth growth) {
    if (const Status st = list_dir(rel, out, exists, growth); !st.ok()) return st;
    std::vector<std::string> names;
    for (const V1DirEntry& e : out) names.push_back(e.name + "\n");
    std::sort(names.begin(), names.end());
    std::string all;
    for (const std::string& n : names) all += n;
    reads_.push_back(V1ReadRecord{std::string(rel) + "/", out.size(), exists ? sha256_hex_str(all) : std::string(kV1Absent), {}});
    return Status::Ok();
}

void V1Source::set_run(std::unique_ptr<V1Source> client, std::unique_ptr<V1Source> home, bool stopped, std::string to) {
    to_ = std::move(to);
    client_ = std::move(client);
    home_ = std::move(home);
    stopped_ = stopped;
    if (client_) client_->stopped_ = stopped;
    if (home_) home_->stopped_ = stopped;
}

std::vector<std::pair<std::string, V1Source*>> V1Source::others() const {
    std::vector<std::pair<std::string, V1Source*>> all;
    if (client_) all.emplace_back("client:", client_.get());
    if (home_) all.emplace_back("home:", home_.get());
    for (const auto& [dir, profile] : profiles_) all.emplace_back("profile:" + dir + "/", profile.get());
    return all;
}

Status V1Source::open_profile(const std::string& dir, const std::string& name, V1Source*& out) {
    out = nullptr;
    if (dir.empty() || dir.front() != '/' || dir.find('\t') != std::string::npos || name.find('/') != std::string::npos) {
        return Status::Refused("import: refusing the profile file " + dir + "/" + name);
    }
    auto held = profiles_.find(dir);
    if (held == profiles_.end()) {
        if (sealed_) return Status::Refused("import: the profile " + dir + " was not read before");
        std::error_code ec;
        const std::string plain = dir.substr(0, dir.find_last_not_of('/') + 1);  // v1 sees a link through its slash
        const auto is = std::filesystem::symlink_status(plain, ec).type();
        if (is == std::filesystem::file_type::none) return Status::IoError("import: lstat the profile " + dir + ": " + ec.message());
        if (is != std::filesystem::file_type::directory) return Status::Ok();
        std::unique_ptr<V1Source> made;
        if (const Status st = V1Source::open(plain, made); !st.ok()) return st;
#if !defined(_WIN32)
        struct stat opened {}, now {};
        if (::fstat(made->root_fd_, &opened) != 0 || ::lstat(plain.c_str(), &now) != 0 || !S_ISDIR(now.st_mode) ||
            now.st_dev != opened.st_dev || now.st_ino != opened.st_ino) {
            return Status::ConcurrentV1Mutation("import: the profile " + dir + " changed while it was opened", "run the import again");
        }
#endif
        made->stopped_ = stopped_;
        held = profiles_.emplace(dir, std::move(made)).first;
    }
    out = held->second.get();
    return Status::Ok();
}

Status V1Source::read_profile_file(const std::string& dir, const std::string& name, std::size_t max_bytes, std::string& out,
                                   bool& exists) {
    out.clear();
    exists = false;
    V1Source* profile = nullptr;
    if (const Status st = open_profile(dir, name, profile); !st.ok()) return st;
    if (profile != nullptr) {
        if (const Status st = profile->read_file_bounded(name, max_bytes, out, exists); !st.ok()) return st;
    }
    // Not there: said in the receipt, so that one made after the import is seen by the release.
    if (!exists) reads_.push_back({"profile:" + dir + "/" + name, 0, std::string(kV1Absent), ""});
    return Status::Ok();
}

Status V1Source::read_profile_secret(const std::string& dir, const std::string& name, std::size_t max_bytes,
                                     vault::SecretBytes& out, bool& exists) {
    exists = false;
    V1Source* profile = nullptr;
    if (const Status st = open_profile(dir, name, profile); !st.ok()) return st;
    if (profile == nullptr) {
        reads_.push_back({"profile:" + dir + "/" + name, 0, std::string(kV1Absent), ""});
        return Status::Ok();
    }
    return profile->read_secret(name, max_bytes, out, exists);  // which says one that is not there itself
}

bool V1Source::profile_has(const std::string& dir, const std::string& name) const {
    std::error_code ec;
    const auto type = std::filesystem::symlink_status(dir + "/" + name, ec).type();
    return type != std::filesystem::file_type::not_found && type != std::filesystem::file_type::none;
}

std::vector<V1ReadRecord> V1Source::all_reads() const {
    std::vector<V1ReadRecord> all = reads_;
    for (const auto& [name, other] : others()) {
        for (V1ReadRecord r : other->reads_) {
            r.rel_path = name + r.rel_path;
            all.push_back(std::move(r));
        }
    }
    return all;
}

void V1Source::seal() noexcept {
    sealed_ = true;
    for (const auto& [name, other] : others()) other->sealed_ = true;
}

Status V1Source::verify(std::string& changed) {
    changed.clear();
    for (const auto& [name, other] : others()) {
        if (const Status st = other->verify(changed); !st.ok()) return st;
        if (!changed.empty()) {
            changed = name + changed;
            return Status::Ok();
        }
    }
    for (const auto& f : files_seen_) {
        bool same = false;
        if (const Status st = check_file(f, same); !st.ok()) return st;
        if (!same) {
            changed = f.rel;
            return Status::Ok();
        }
    }
    for (const auto& d : dirs_seen_) {
        std::vector<V1DirEntry> now;
        bool exists = false;
        const Status st = list_entries(d.rel, now, exists);
        if (!st.ok() && st.code != StatusCode::Refused && st.code != StatusCode::ConcurrentV1Mutation) return st;
        bool same = st.ok() && exists == d.exists && now.size() == d.entries.size();
#if !defined(_WIN32)
        if (same && exists) {
            int raw = -1;
            bool there = false;
            if (const Status opened = open_dir_at(d.rel, raw, there); !opened.ok() && opened.code != StatusCode::Refused) {
                return opened;
            }
            Fd dir(raw);
            struct stat now_st{};
            same = there && ::fstat(dir.get(), &now_st) == 0 &&
                   static_cast<std::uint64_t>(now_st.st_dev) == d.dev &&
                   static_cast<std::uint64_t>(now_st.st_ino) == d.ino && mtime_ns_of(now_st) == d.mtime_ns &&
                   ctime_ns_of(now_st) == d.ctime_ns;
        }
#endif
        for (std::size_t i = 0; same && i < now.size(); ++i) {
            same = now[i].name == d.entries[i].name && now[i].type == d.entries[i].type;
        }
        if (!same) {
            changed = d.rel.empty() ? std::string(".") : d.rel;
            return Status::Ok();
        }
    }
#if !defined(_WIN32)
    for (const auto& l : links_) {
        int parent_raw = -1;
        std::string leaf;
        bool parent_exists = false;
        const Status st = open_parent(l.rel_path, parent_raw, leaf, parent_exists);
        if (!st.ok() && st.code != StatusCode::Refused) return st;
        bool same = false;
        if (st.ok() && parent_exists) {
            Fd parent(parent_raw);
            std::string target(l.target.size() + 2, '\0');
            const ssize_t n = ::readlinkat(parent.get(), leaf.c_str(), target.data(), target.size());
            same = n >= 0 && static_cast<std::size_t>(n) == l.target.size() &&
                   target.compare(0, l.target.size(), l.target) == 0;
        }
        if (!same) {
            changed = l.rel_path;
            return Status::Ok();
        }
    }
#endif
    return Status::Ok();
}

Status V1Source::open_dir_parts(const std::vector<std::string>& parts, int& dir_fd, bool& exists) const {
    dir_fd = -1;
    exists = false;
#if defined(_WIN32)
    (void)parts;
    return Status::Refused("import: not built for Windows");
#else
    Fd cur(::fcntl(root_fd_, F_DUPFD_CLOEXEC, 0));
    if (cur.get() < 0) return open_failed("import: dup", errno);
    for (const auto& part : parts) {
        const int next = ::openat(cur.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            if (errno == ENOENT) return Status::Ok();
            return open_failed("import: open " + part, errno);
        }
        Fd replaced(next);
        std::swap(cur, replaced);
    }
    dir_fd = cur.release();
    exists = true;
    return Status::Ok();
#endif
}

Status V1Source::resolve(std::string_view rel, std::string& out, bool& exists) {
    out.clear();
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    if (sealed_) {
        return Status::Refused("import: v1 path " + std::string(rel) +
                               " resolved after the snapshot was taken; a kind resolves links in read()");
    }
    std::vector<std::string> start;
    if (!split_rel(rel, start) || start.empty()) {
        return Status::Refused("import: refusing v1 path \"" + std::string(rel) + "\"");
    }
    const std::string what = "import: v1 path " + std::string(rel);
    std::vector<std::string> done;                                // resolved: real directories (and a last entry)
    std::vector<std::string> todo(start.rbegin(), start.rend());  // still to walk, the next one last
    int hops = 0;
    bool followed = false;
    while (!todo.empty()) {
        const std::string part = todo.back();
        todo.pop_back();
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            if (done.empty()) return Status::Refused(what + " leads out of the v1 directory (\"..\" above it)");
            done.pop_back();
            continue;
        }
        int dir_raw = -1;
        bool dir_exists = false;
        if (const Status st = open_dir_parts(done, dir_raw, dir_exists); !st.ok()) return st;
        if (!dir_exists) {
            if (followed) return Status::Refused(what + " is a symbolic link to nothing");
            note_missing(rel);
            return Status::Ok();
        }
        Fd dir(dir_raw);
        struct stat st{};
        if (::fstatat(dir.get(), part.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno != ENOENT) return Status::IoError(what + ": stat " + part + ": " + errno_text(errno));
            if (followed) return Status::Refused(what + " is a symbolic link to nothing");
            note_missing(rel);
            return Status::Ok();
        }
        if (S_ISLNK(st.st_mode)) {
            if (++hops > kV1MaxLinkHops) {
                return Status::Refused(what + " passes through more than " + std::to_string(kV1MaxLinkHops) +
                                       " symbolic links (a loop)");
            }
            std::string target(static_cast<std::size_t>(st.st_size > 0 ? st.st_size : 0) + 256, '\0');
            const ssize_t n = ::readlinkat(dir.get(), part.c_str(), target.data(), target.size());
            if (n < 0) return Status::IoError(what + ": readlink " + part + ": " + errno_text(errno));
            if (static_cast<std::size_t>(n) >= target.size()) {
                return Status::ConcurrentV1Mutation(what + ": the link " + part + " changed while it was read",
                                                    "run the import again");
            }
            target.resize(static_cast<std::size_t>(n));
            std::string link_rel;
            for (const auto& d : done) link_rel += d + "/";
            links_.push_back(V1LinkRecord{link_rel + part, target});
            followed = true;
            if (target.empty() || target.find('\0') != std::string::npos) {
                return Status::Refused(what + ": the link " + link_rel + part + " has no target");
            }
            std::string_view rest(target);
            if (rest.front() == '/') {
                // An absolute target is taken only when it names a place inside the v1 directory, plainly (no ".",
                // ".." or empty component).
                if (!path_within_root(root_, target) || target == root_) {
                    return Status::Refused(what + ": the link " + link_rel + part + " points outside the v1 directory (" +
                                           target + ")");
                }
                rest.remove_prefix(root_ == "/" ? 1 : root_.size() + 1);
                done.clear();
            }
            // The target's parts go first, in order, before what was still to walk.
            std::vector<std::string> parts;
            std::size_t at = 0;
            while (at <= rest.size()) {
                const std::size_t slash = rest.find('/', at);
                const std::size_t end = slash == std::string_view::npos ? rest.size() : slash;
                parts.emplace_back(rest.substr(at, end - at));
                if (slash == std::string_view::npos) break;
                at = slash + 1;
            }
            for (auto it = parts.rbegin(); it != parts.rend(); ++it) todo.push_back(*it);
            continue;
        }
        if (!S_ISDIR(st.st_mode) && !todo.empty()) {
            return Status::Refused(what + ": " + part + " is not a directory");
        }
        done.push_back(part);
    }
    if (done.empty()) return Status::Refused(what + " names the v1 directory itself");
    for (std::size_t i = 0; i < done.size(); ++i) out += (i == 0 ? "" : "/") + done[i];
    exists = true;
    return Status::Ok();
#endif
}

Status V1Source::open_dir_at(std::string_view rel, int& fd, bool& exists) const {
    fd = -1;
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    if (rel.empty()) {
        fd = ::openat(root_fd_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return open_failed("import: open v1 directory", errno);
        exists = true;
        return Status::Ok();
    }
    int parent_raw = -1;
    std::string leaf;
    bool parent_exists = false;
    if (const Status st = open_parent(rel, parent_raw, leaf, parent_exists); !st.ok()) return st;
    if (!parent_exists) return Status::Ok();
    Fd parent(parent_raw);
    fd = ::openat(parent.get(), leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return Status::Ok();
        if (errno == ELOOP || errno == ENOTDIR) {
            return Status::Refused("import: v1 path " + std::string(rel) + " is not a directory");
        }
        return open_failed("import: open " + std::string(rel), errno);
    }
    exists = true;
    return Status::Ok();
#endif
}

Status V1Source::list_dir(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists, V1Growth growth) {
    if (sealed_) {
        return Status::Refused("import: v1 directory " + std::string(rel) +
                               " listed after the snapshot was taken; a kind lists directories in read()");
    }
    if (growth == V1Growth::Still && !stopped_) {
        return Status::Refused("import: v1 directory " + std::string(rel) + " is listed only once v1 is stopped");
    }
    // The directory is opened first and held: a listing taken after it opened is of this directory or newer.
    DirSeen seen;
    seen.rel = std::string(rel);
#if !defined(_WIN32)
    if (const Status st = open_dir_at(rel, seen.pin, seen.exists); !st.ok()) return st;
    if (seen.exists) {
        struct stat st{};
        if (::fstat(seen.pin, &st) != 0) {
            const Status failed = Status::IoError("import: fstat " + std::string(rel) + ": " + errno_text(errno));
            ::close(seen.pin);
            return failed;
        }
        seen.dev = static_cast<std::uint64_t>(st.st_dev);
        seen.ino = static_cast<std::uint64_t>(st.st_ino);
        seen.mtime_ns = mtime_ns_of(st);
        seen.ctime_ns = ctime_ns_of(st);
    }
#endif
    const Status listed = list_entries(rel, out, exists);
    if (!listed.ok()) {
#if !defined(_WIN32)
        if (seen.pin >= 0) ::close(seen.pin);
#endif
        return listed;
    }
    seen.entries = out;
#if !defined(_WIN32)
    if (growth == V1Growth::Still && seen.pin >= 0) {
        ::close(seen.pin);
        seen.pin = -1;
    }
#endif
    dirs_seen_.push_back(std::move(seen));
    return Status::Ok();
}

Status V1Source::list_entries(std::string_view rel, std::vector<V1DirEntry>& out, bool& exists) const {
    out.clear();
    exists = false;
#if defined(_WIN32)
    (void)rel;
    return Status::Refused("import: not built for Windows");
#else
    Fd dir;
    if (rel.empty()) {
        dir = Fd(::openat(root_fd_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (dir.get() < 0) return open_failed("import: open v1 directory", errno);
    } else {
        int parent_raw = -1;
        std::string leaf;
        bool parent_exists = false;
        if (const Status st = open_parent(rel, parent_raw, leaf, parent_exists); !st.ok()) return st;
        if (!parent_exists) return Status::Ok();
        Fd parent(parent_raw);
        struct stat before{};
        if (::fstatat(parent.get(), leaf.c_str(), &before, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) return Status::Ok();
            return Status::IoError("import: lstat " + std::string(rel) + ": " + errno_text(errno));
        }
        if (!S_ISDIR(before.st_mode)) return Status::Refused("import: v1 path " + std::string(rel) + " is not a directory");
        const int raw = ::openat(parent.get(), leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (raw < 0) return open_failed("import: open " + std::string(rel), errno);
        Fd opened(raw);
        struct stat st{};
        if (::fstat(opened.get(), &st) != 0 || st.st_dev != before.st_dev || st.st_ino != before.st_ino) {
            return Status::ConcurrentV1Mutation("import: v1 directory " + std::string(rel) + " changed while it was opened",
                                                "run the import again");
        }
        std::swap(dir, opened);
    }
    const int listing_fd = ::fcntl(dir.get(), F_DUPFD_CLOEXEC, 0);
    if (listing_fd < 0) return open_failed("import: dup", errno);
    DIR* d = ::fdopendir(listing_fd);
    if (d == nullptr) {
        ::close(listing_fd);
        return Status::IoError("import: fdopendir " + std::string(rel) + ": " + errno_text(errno));
    }
    for (;;) {
        errno = 0;  // a read that fails ends a listing as its end does: what v1 has more would be missed unsaid
        const struct dirent* const e = ::readdir(d);
        if (e == nullptr) break;
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        struct stat st{};
        V1DirEntry entry;
        entry.name = e->d_name;
        if (::fstatat(dir.get(), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISLNK(st.st_mode)) entry.type = V1DirEntry::Type::Symlink;
            else if (S_ISDIR(st.st_mode)) entry.type = V1DirEntry::Type::Dir;
            else if (S_ISREG(st.st_mode)) entry.type = V1DirEntry::Type::File;
            entry.shared = S_ISREG(st.st_mode) && st.st_nlink != 1;
            entry.executable = S_ISREG(st.st_mode) && (st.st_mode & S_IXUSR) != 0;
        } else if (errno != ENOENT) {  // what it is nobody saw: it is not passed over as what no kind takes
            const Status failed = Status::IoError("import: lstat " + std::string(rel) + "/" + entry.name + ": " + errno_text(errno));
            ::closedir(d);
            return failed;
        }
        out.push_back(std::move(entry));
    }
    if (errno != 0) {
        const Status failed = Status::IoError("import: list " + std::string(rel) + ": " + errno_text(errno));
        ::closedir(d);
        return failed;
    }
    ::closedir(d);
    std::sort(out.begin(), out.end(), [](const V1DirEntry& a, const V1DirEntry& b) { return a.name < b.name; });
    exists = true;
    return Status::Ok();
#endif
}

// ---- The root guard and the sink ----

bool path_within_root(std::string_view root, std::string_view path) noexcept {
    if (root.empty() || root.front() != '/' || path.empty() || path.front() != '/') return false;
    // Neither may carry a ".", ".." or empty component (a trailing slash included), so the prefix test is exact.
    auto clean = [](std::string_view p) {
        if (p == "/") return true;
        std::size_t start = 1;
        while (start <= p.size()) {
            const std::size_t slash = p.find('/', start);
            const std::size_t end = slash == std::string_view::npos ? p.size() : slash;
            const std::string_view part = p.substr(start, end - start);
            if (part.empty() || part == "." || part == "..") return false;
            if (slash == std::string_view::npos) break;
            start = slash + 1;
        }
        return true;
    };
    if (!clean(root) || !clean(path)) return false;
    if (path == root) return true;
    if (root == "/") return true;
    return path.size() > root.size() && path.substr(0, root.size()) == root && path[root.size()] == '/';
}

std::unique_ptr<store::Fs> make_rooted_fs(store::Fs& inner, std::string root) {
    return std::make_unique<RootedFs>(inner, std::move(root));
}

Status ImportSink::abs_path(std::string_view rel, std::string& out) const {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts) || parts.empty()) {
        return Status::Refused("import: refusing v2 path \"" + std::string(rel) + "\"");
    }
    out = root_;
    for (const auto& p : parts) out += "/" + p;
    return Status::Ok();
}

Status ImportSink::make_dirs(std::string_view rel) {
    std::vector<std::string> parts;
    if (!split_rel(rel, parts) || parts.empty()) {
        return Status::Refused("import: refusing v2 directory \"" + std::string(rel) + "\"");
    }
    std::string path = root_;
    for (const auto& p : parts) {
        path += "/" + p;
        if (made_.count(path) != 0) continue;
        if (const Status st = from_store(fs_.make_dir(path), "import: make " + path); !st.ok()) return st;
        made_.insert(path);
    }
    return Status::Ok();
}

Status ImportSink::place(std::string_view rel, const Maker& make) {
    std::string path;
    if (const Status st = abs_path(rel, path); !st.ok()) return st;
    if (!placer_) return Status::Refused("import: nothing can be placed at " + path);
    return placer_(path, make);
}

Status ImportSink::write_file(std::string_view rel, std::string_view bytes) {
    std::string path;
    if (const Status st = abs_path(rel, path); !st.ok()) return st;
    const store::ByteSpan span{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    if (const Status st = from_store(fs_.write_new(path, span), "import: write " + path); !st.ok()) return st;
    const std::size_t slash = path.rfind('/');
    return from_store(fs_.sync_dir(path.substr(0, slash)), "import: sync " + path.substr(0, slash));
}

ImportFile::ImportFile(std::unique_ptr<store::AppendFile> file, store::Fs& fs, std::string path, std::string dir)
    : file_(std::move(file)), fs_(fs), path_(std::move(path)), dir_(std::move(dir)) {}

ImportFile::ImportFile(int fd, store::Fs& fs, std::string path) : fd_(fd), fs_(fs), path_(std::move(path)) {}

#if defined(_WIN32)
ImportFile::~ImportFile() = default;
#else
ImportFile::~ImportFile() {
    if (fd_ >= 0) ::close(fd_);
}
#endif

Status ImportFile::append(std::string_view bytes) {
    if (bytes.empty()) return Status::Ok();
#if !defined(_WIN32)
    while (fd_ >= 0 && !bytes.empty()) {
        const ssize_t n = ::write(fd_, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Status::IoError("import: write " + path_ + ": " + errno_text(errno));
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    if (fd_ >= 0) return Status::Ok();
#endif
    const store::ByteSpan span{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    return from_store(file_->append(span), "import: write " + path_);
}

Status ImportFile::finish() {
#if !defined(_WIN32)
    if (fd_ >= 0) {
        // Handed to the drive here, and made to stay there once for all of them (sync_all): the full sync of each took a switch of
        // some thousand small files half a minute.
        const bool ok = ::fsync(fd_) == 0;
        const int why = errno;
        const bool closed = ::close(std::exchange(fd_, -1)) == 0;
        if (ok && closed) return Status::Ok();
        return Status::IoError("import: sync " + path_ + ": " + errno_text(ok ? errno : why));
    }
#endif
    if (const Status st = from_store(file_->sync(), "import: sync " + path_); !st.ok()) return st;
    return from_store(fs_.sync_dir(dir_), "import: sync " + dir_);
}

Status ImportSink::create_file(std::string_view rel, std::unique_ptr<ImportFile>& out) {
    out.reset();
    std::string path;
    if (const Status st = abs_path(rel, path); !st.ok()) return st;
#if !defined(_WIN32)
    if (placer_) {
        int fd = -1;
        if (const Status st = placer_(path, [&](int dir, const std::string& name) {
                fd = ::openat(dir, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
                return fd >= 0 ? Status::Ok() : Status::IoError("import: make " + path + ": " + errno_text(errno));
            });
            !st.ok()) {
            return st;
        }
        out = std::make_unique<ImportFile>(fd, fs_, path);
        return Status::Ok();
    }
#endif
    // Made new and empty first (refused if anything is there), then opened to append to.
    if (const Status st = from_store(fs_.write_new(path, store::ByteSpan{}), "import: make " + path); !st.ok()) {
        return st;
    }
    std::unique_ptr<store::AppendFile> file;
    std::uint64_t size = 0;
    if (const Status st = from_store(fs_.open_append(path, file, &size), "import: open " + path); !st.ok()) return st;
    if (size != 0) return Status::IoError("import: " + path + " was not empty when opened to write");
    out = std::make_unique<ImportFile>(std::move(file), fs_, path, path.substr(0, path.rfind('/')));
    return Status::Ok();
}

// ---- The state of a directory ----

const char* import_state_tla_name(ImportState s) noexcept {
    switch (s) {
    case ImportState::NotStarted:
        return "empty";
    case ImportState::InProgress:
        return "in_progress";
    case ImportState::Complete:
        return "complete";
    case ImportState::Foreign:
        return "foreign";
    }
    return "unknown";
}

Status import_state_of(store::Fs& fs, const std::string& dir, ImportState& out) {
    out = ImportState::NotStarted;
    std::vector<std::string> names;
    const store::Status listed = fs.list(dir, names);
    if (!listed.is_ok()) {
        if (listed.code() == store::Status::Code::NotFound) return Status::Ok();
        return from_store(listed, "import: list " + dir);
    }
    if (names.empty()) return Status::Ok();
    const bool marker = std::find(names.begin(), names.end(), kImportMarkerName) != names.end();
    const bool receipt = std::find(names.begin(), names.end(), kImportReceiptName) != names.end();
    out = marker ? ImportState::InProgress : (receipt ? ImportState::Complete : ImportState::Foreign);
    return Status::Ok();
}

Status check_state_dir_openable(const std::string& state_dir) {
#if defined(_WIN32)
    (void)state_dir;
    return Status::Ok();
#else
    struct stat st{};
    const std::string marker = state_dir + "/" + kImportMarkerName;
    if (::lstat(marker.c_str(), &st) == 0) {
        // A cut run that carried secrets left its vault's wrapping key too: unused, but it opens what the vault holds.
        const std::string wrap = state_dir + "-vault-wrap";
        const bool key = ::lstat(wrap.c_str(), &st) == 0;
        return Status::Refused("state directory " + state_dir +
                                   " holds an import that did not finish (" + kImportMarkerName + ")",
                               "remove the directory" + (key ? " and " + wrap + ", its vault's wrapping key," : std::string()) +
                                   " and run nexus-engine import again");
    }
    if (errno != ENOENT && errno != ENOTDIR) {
        return Status::IoError("state directory " + state_dir + ": cannot check for " + kImportMarkerName + ": " +
                               errno_text(errno));
    }
    return Status::Ok();
#endif
}

// ---- A run ----

// Every v1 file and directory a run reads is held open until the run ends (V1Source::verify): the soft limit of open
// files goes up to the hard limit first. Where the system takes no more than OPEN_MAX (macOS with an unlimited hard
// limit), that. A limit that cannot be raised stays as it is; running out is then a refusal that says so.
void raise_open_file_limit() {
#if !defined(_WIN32)
    struct rlimit lim{};
    if (::getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_cur == lim.rlim_max) return;
    struct rlimit want = lim;
    want.rlim_cur = lim.rlim_max;
    if (::setrlimit(RLIMIT_NOFILE, &want) == 0) return;
#if defined(OPEN_MAX)
    if (lim.rlim_cur < static_cast<rlim_t>(OPEN_MAX) && static_cast<rlim_t>(OPEN_MAX) <= lim.rlim_max) {
        want.rlim_cur = static_cast<rlim_t>(OPEN_MAX);
        (void)::setrlimit(RLIMIT_NOFILE, &want);
    }
#endif
#endif
}

Status run_import(const ImportOptions& opts, ImportReport& report) {
    report = ImportReport{};
    tell(opts.observer, "begin");
#if defined(_WIN32)
    return Status::Refused("import: not built for Windows");
#else
    raise_open_file_limit();
    std::vector<std::unique_ptr<ImportKind>> own_kinds;
    std::vector<std::unique_ptr<ImportKind>>* kinds = opts.kinds;
    if (kinds == nullptr) {
        own_kinds = default_import_kinds();
        kinds = &own_kinds;
    }
    {
        std::set<std::string, std::less<>> names;
        for (const auto& k : *kinds) {
            if (!valid_kind_name(k->name()) || !names.insert(std::string(k->name())).second) {
                tell(opts.observer, "refuse");
                return Status::Refused("import: kind name \"" + std::string(k->name()) + "\" is not valid or unique");
            }
        }
    }

    // --from and --to: neither may be, or hold, the other, compared by (device, inode) up the parent chain.
    std::unique_ptr<V1Source> v1;
    if (const Status st = V1Source::open(opts.from, v1); !st.ok()) {
        tell(opts.observer, "refuse");
        return st;
    }
    std::string to;
    bool to_exists = false;
    if (const Status st = canonical_dir(opts.to, to, to_exists); !st.ok()) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: --to " + opts.to + ": " + st.message);
    }
    report.from = v1->root();
    report.to = to;
    const std::size_t slash = to.rfind('/');
    const std::string to_parent = slash == 0 ? "/" : to.substr(0, slash);
    const std::string to_leaf = to.substr(slash + 1);
    Fd parent(::open(to_parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (parent.get() < 0) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: --to's directory " + to_parent + ": " + errno_text(errno));
    }
    struct stat v1_st{};
    if (::fstat(v1->root_fd(), &v1_st) != 0) {
        tell(opts.observer, "refuse");
        return Status::IoError("import: fstat " + v1->root() + ": " + errno_text(errno));
    }
    report.from_inode = static_cast<std::uint64_t>(v1_st.st_ino);
    const Status overlap = Status::Refused("import: --to " + to + " and --from " + v1->root() +
                                           " overlap; the v2 state directory must be separate from v1's");
    {
        // --to inside v1 (or v1 itself): v1's root is --to's parent or one of its ancestors, or --to itself.
        bool found = false;
        if (const Status st = is_self_or_ancestor(parent.get(), to_parent, v1_st.st_dev, v1_st.st_ino, found); !st.ok()) {
            tell(opts.observer, "refuse");
            return st;
        }
        struct stat to_st{};
        if (!found && to_exists) {
            if (::fstatat(parent.get(), to_leaf.c_str(), &to_st, AT_SYMLINK_NOFOLLOW) != 0) {
                tell(opts.observer, "refuse");
                return Status::IoError("import: lstat " + to + ": " + errno_text(errno));
            }
            found = to_st.st_dev == v1_st.st_dev && to_st.st_ino == v1_st.st_ino;
            // v1 inside --to: --to is v1's root or one of its ancestors.
            if (!found) {
                if (const Status st = is_self_or_ancestor(v1->root_fd(), v1->root(), to_st.st_dev, to_st.st_ino, found); !st.ok()) {
                    tell(opts.observer, "refuse");
                    return st;
                }
            }
        }
        if (found) {
            tell(opts.observer, "refuse");
            return overlap;
        }
    }

    // The other two directories, opened anew with v1's for each read of it. --to may be in the home (it is by default),
    // never hold it; and neither may hold the other with the window's.
    const auto open_others = [&](V1Source& run, bool stopped) {
        std::unique_ptr<V1Source> client, home;
        for (const auto& [dir, out, inside_ok] :
             {std::tuple<const std::string*, std::unique_ptr<V1Source>*, bool>{&opts.client_dir, &client, false},
              std::tuple<const std::string*, std::unique_ptr<V1Source>*, bool>{&opts.home_dir, &home, true}}) {
            if (dir->empty()) continue;
            if (const Status st = V1Source::open(*dir, *out); !st.ok()) return st;
            struct stat other{};
            if (::fstat((*out)->root_fd(), &other) != 0) return Status::IoError("import: fstat " + *dir + ": " + errno_text(errno));
            bool found = false;
            if (!inside_ok) {
                if (const Status st = is_self_or_ancestor(parent.get(), to_parent, other.st_dev, other.st_ino, found); !st.ok()) return st;
            }
            struct stat to_st{};
            const bool to_there = !found && ::fstatat(parent.get(), to_leaf.c_str(), &to_st, AT_SYMLINK_NOFOLLOW) == 0;
            if (!found && !to_there && errno != ENOENT) return Status::IoError("import: lstat " + to + ": " + errno_text(errno));
            if (to_there) {
                if (const Status st = is_self_or_ancestor((*out)->root_fd(), (*out)->root(), to_st.st_dev, to_st.st_ino, found); !st.ok()) {
                    return st;
                }
            }
            if (found) {
                return Status::Refused("import: --to " + to + " and " + *dir +
                                       " overlap; the v2 state directory must be separate from v1's");
            }
        }
        run.set_run(std::move(client), std::move(home), stopped, to);
        run.set_domain(opts.mas_owner, opts.workspace_org);
        run.set_profile(opts.profile);
        return Status::Ok();
    };
    // v1's own store lock, tried once and kept to the end of the run (V1Source::stopped). A v1 with no store directory
    // cannot be confirmed stopped, and one that holds its lock is running: read as a running one.
    Fd v1_lock(::openat(v1->root_fd(), "store", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    const bool stopped = !opts.trial && v1_lock.get() >= 0 && ::flock(v1_lock.get(), LOCK_EX | LOCK_NB) == 0;
    report.stopped = stopped;
    if (const Status st = open_others(*v1, stopped); !st.ok()) {
        tell(opts.observer, "refuse");
        return st;
    }

    // Read every kind first: bad v1 data refuses with --to untouched. Then the snapshot: v1 may still be running, so
    // the run checks that v1 still holds everything this read of it read (V1Source::verify). Every item was read
    // before the check began and found unchanged when the check reached it, so at the moment the check began v1 held
    // all of it at once: each file as read (an append-only file with what was read as its start). If v1 changed
    // something, every kind reads again, from a fresh look at v1. No copy is made: v1 replaces its files by rename
    // and otherwise only appends (V1Growth), so a file found unchanged is the file that was read.
    const int attempts = opts.snapshot_attempts < 1 ? 1 : opts.snapshot_attempts;
    // For a look alone: what refused in a read that v1 wrote into, and in how many reads it did, in the same words.
    Status unsure = Status::Ok();
    int unsure_times = 0;
    for (int attempt = 1;; ++attempt) {
        if (attempt > 1) {
            // The last read's held files go first: a read again never holds two reads' descriptors at once.
            v1.reset();
            std::unique_ptr<V1Source> again;
            if (const Status st = V1Source::open(opts.from, again); !st.ok()) {
                tell(opts.observer, "refuse");
                return st;
            }
            struct stat again_st{};
            if (::fstat(again->root_fd(), &again_st) != 0 || again_st.st_dev != v1_st.st_dev ||
                again_st.st_ino != v1_st.st_ino || again->root() != report.from) {
                tell(opts.observer, "refuse");
                return Status::Refused("import: --from " + opts.from + " is now " + again->root() + ", not " +
                                       report.from + " as when the import began");
            }
            v1 = std::move(again);
            if (const Status st = open_others(*v1, stopped); !st.ok()) {
                tell(opts.observer, "refuse");
                return st;
            }
        }
        std::string changed;
        bool all_read = true;
        // What every kind refuses, so that one run says all there is to put right.
        Status bad = Status::Ok();
        for (auto& k : *kinds) {
            const Status st = k->read(*v1);
            if (st.code == StatusCode::Busy) {
                tell(opts.observer, "refuse");
                return Status::Refused(st.message, st.fix);
            }
            if (st.code == StatusCode::ConcurrentV1Mutation) {
                changed = st.message;  // a file cut while it was read
                all_read = false;
                break;
            }
            if (!st.ok()) {
                // Bad v1 data, or files read at different moments that do not agree (an AI read before v1 changed
                // ais.json, its account after): only a refusal from what v1 held at one moment stands.
                if (const Status checked = v1->verify(changed); !checked.ok()) {
                    tell(opts.observer, "refuse");
                    return checked.code == StatusCode::Busy ? Status::Refused(checked.message, checked.fix) : checked;
                }
                if (!changed.empty()) {
                    unsure_times = st.message == unsure.message ? unsure_times + 1 : 1;
                    unsure = st;
                    all_read = false;
                    break;
                }
                if (bad.ok()) {
                    bad = st;
                } else if (st.message != bad.message) {
                    bad.message += "; and " + st.message + (st.fix.empty() ? "" : " (" + st.fix + ")");
                }
                if (st.code == StatusCode::IoError) break;
                continue;
            }
            tell(opts.observer, "read_kind", k->name());
        }
        if (changed.empty() && !bad.ok()) {
            tell(opts.observer, "refuse");
            return bad;
        }
        if (changed.empty() && !opts.test_skip_verify) {
            if (const Status st = v1->verify(changed); !st.ok()) {
                tell(opts.observer, "refuse");
                return st.code == StatusCode::Busy ? Status::Refused(st.message, st.fix) : st;
            }
        }
        if (changed.empty()) break;
        // v1 runs and writes: it never held still for one moment. A look then goes by each file, which v1 replaces whole or appends to, and
        // each was read whole: all of them read and none refused is well; refused each time in the same words is that refusal.
        if (attempt >= attempts && opts.look_only && (all_read || unsure_times == attempts)) {
            if (!all_read) {
                tell(opts.observer, "refuse");
                return unsure;
            }
            report.notices.emplace_back("look", "v1 wrote during each of " + std::to_string(attempts) + " looks (last: " + changed +
                                                    "): each of its files was read whole, and not all at one moment");
            return Status::Ok();
        }
        if (attempt >= attempts) {
            tell(opts.observer, "refuse");
            return Status::ConcurrentV1Mutation("import: v1 changed what the import read (last: " + changed +
                                                    ") during each of " + std::to_string(attempts) +
                                                    " reads of it; nothing was written",
                                                "run the import again, or when v1 is quieter");
        }
        tell(opts.observer, "v1_changed", changed);
    }
    v1->seal();
    tell(opts.observer, "verified");
    if (opts.look_only) return Status::Ok();

    // Pin --to: made (if absent) and opened through the descriptor of its parent, O_DIRECTORY | O_NOFOLLOW, once.
    // Another run making it first is fine here: the emptiness check and the exclusive marker decide between them.
    if (!to_exists && ::mkdirat(parent.get(), to_leaf.c_str(), 0700) != 0 && errno != EEXIST) {
        tell(opts.observer, "refuse");
        return Status::IoError("import: make " + to + ": " + errno_text(errno));
    }
    Fd to_fd(::openat(parent.get(), to_leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (to_fd.get() < 0) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: open " + to + ": " + errno_text(errno) + " (a symbolic link is never followed)");
    }
    struct stat pinned_st{};
    if (::fstat(to_fd.get(), &pinned_st) != 0 || (pinned_st.st_dev == v1_st.st_dev && pinned_st.st_ino == v1_st.st_ino)) {
        tell(opts.observer, "refuse");
        return overlap;
    }
    PinnedFs pinned(to, std::move(to_fd));
    store::Fs* base = &pinned;
    if (opts.wrap_v2_fs) {
        if (store::Fs* wrapped = opts.wrap_v2_fs(pinned)) base = wrapped;
    }
    const std::unique_ptr<store::Fs> rooted = make_rooted_fs(*base, to);

    // --to must be empty; nothing has been written yet.
    ImportState state = ImportState::NotStarted;
    if (const Status st = import_state_of(*rooted, to, state); !st.ok()) {
        tell(opts.observer, "refuse");
        return st;
    }
    if (state != ImportState::NotStarted) {
        tell(opts.observer, "refuse");
        return Status::Refused("import: --to " + to + " is not empty (" + import_state_tla_name(state) +
                                   "); an import goes into a new directory",
                               "name a directory that does not exist yet");
    }

    // The marker, created O_EXCL: of two runs into one empty --to, only one gets here. From here every failure
    // leaves the marker: the directory is in progress until the marker goes, last.
    ImportSink sink(*rooted, to, [&to, &pinned_st] {
        struct stat now{};
        if (::lstat(to.c_str(), &now) == 0 && now.st_dev == pinned_st.st_dev && now.st_ino == pinned_st.st_ino) {
            return Status::Ok();
        }
        return Status::Refused("import: --to " + to + " is no longer the directory this import opened");
    });
    sink.set_placer([&pinned](const std::string& path, const ImportSink::Maker& make) { return pinned.place(path, make); },
                    [&pinned] { return sync_disk(pinned.root_fd()); });
    if (const Status st = sink.write_file(kImportMarkerName, "nexus-import in progress\n"); !st.ok()) {
        if (st.code == StatusCode::Refused) {
            tell(opts.observer, "refuse");
            return Status::Refused("import: --to " + to + " already holds an import's marker: another import is "
                                   "writing it (" + st.message + ")");
        }
        return st;
    }
    tell(opts.observer, "start");

    for (auto& k : *kinds) {
        if (const Status st = k->write(*v1, sink); !st.ok()) return st;
        report.kinds.emplace_back(std::string(k->name()), k->tally());
        for (const std::string& n : k->notices()) report.notices.emplace_back(std::string(k->name()), n);
        for (std::string& n : k->notes()) report.notes.push_back(std::move(n));
        tell(opts.observer, "write_kind", k->name());
    }
    report.v1_reads = v1->all_reads();
    if (v1->home() != nullptr) report.home = v1->home()->root();
    if (v1->client() != nullptr) report.client = v1->client()->root();
    report.v1_links = v1->links();
    std::vector<std::string> wrote;
    if (const Status st = from_store(sink.fs().list(to, wrote), "import: list " + to); !st.ok()) return st;
    report.store = std::find(wrote.begin(), wrote.end(), "store") != wrote.end();
    if (!report.store && sink.kept_store()) {
        return Status::IoError("import: the v2 store that was written is not listed in " + to + ": the import is not sealed");
    }
    if (report.store) {
        if (sink.kept_store()) {
            if (const Status st = from_store(sink.kept_store()->close(), "import: close the v2 store"); !st.ok()) return st;
            sink.keep_store(nullptr);
        }
        std::unique_ptr<store::Store> written;  // read back from the disk
        store::OpenOptions so;
        so.create_if_missing = false;
        if (const Status st = from_store(store::Store::open(*rooted, to + "/store", so, written), "import: read the v2 store back");
            !st.ok()) {
            return st;
        }
        // The hold is with the sessions, in one commit with them (app/engine/import_hold.h). An import without any has it too:
        // its timers are due as well.
        if (!written->get(engine::kImportHoldKind, engine::kImportHoldKey)) {
            const auto held = written->transact([](store::Transaction& tx) {
                return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'});
            });
            if (const Status st = from_store(held, "import: the hold"); !st.ok()) return st;
        }
        // It ends with a snapshot, which the store reads back by its checksum: one that is a log alone has nothing to go by when the
        // log's beginning is damaged.
        if (const Status st = from_store(written->compact(), "import: the store's snapshot"); !st.ok()) return st;
        report.store_seq = written->seq();
        if (const Status st = v2_server_of(*written, report.server); !st.ok()) return st;
    }

    if (const Status st = sink.sync_all(); !st.ok()) return st;
    if (const Status st = sink.write_file(kImportReceiptName, receipt_text(report)); !st.ok()) return st;
    tell(opts.observer, "seal");
    if (const Status st = from_store(rooted->remove(to + "/" + kImportMarkerName), "import: remove marker"); !st.ok()) {
        return st;
    }
    if (const Status st = from_store(rooted->sync_dir(to), "import: sync " + to); !st.ok()) return st;
    // The directory's own name too, and the vault's key's beside it.
    if (::fsync(parent.get()) != 0) return Status::IoError("import: sync the directory " + to + " is in: " + errno_text(errno));
    tell(opts.observer, "unmark");
    return Status::Ok();
#endif
}

}  // namespace nexus::app::migration
