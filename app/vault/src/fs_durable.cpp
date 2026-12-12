#include "nexus/vault/fs.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::vault::fs {
namespace {

FaultHook& global_fault_hook() {
    static FaultHook hook;
    return hook;
}

Status maybe_fault(FsOp op, const std::string& path) {
    const auto& hook = global_fault_hook();
    if (hook) return hook(op, path);
    return Status::success();
}

std::string parent_dir(const std::string& path) {
    const auto pos = path.find_last_of("/\\");
    if (pos == std::string::npos) return ".";
    if (pos == 0) return "/";
    return path.substr(0, pos);
}

#if !defined(_WIN32)
int sync_fd(int fd) {
#if defined(__APPLE__)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return 0;
#endif
    return ::fsync(fd);
}

// Opens (creating if needed) the temp file `tmp` and returns it holding an exclusive flock, or -1 with err set.
// It retries while another writer renamed or removed the name during the wait, and refuses to write through
// anything but a regular file of ours with one link (a hardlink planted at the temp name is unlinked, not written).
int open_locked_temp(const std::string& tmp, int& err) {
    for (int attempt = 0; attempt < 64; ++attempt) {
        const int fd = ::open(tmp.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) {
            err = errno;
            return -1;
        }
        while (::flock(fd, LOCK_EX) != 0) {
            if (errno == EINTR) continue;
            err = errno;
            ::close(fd);
            return -1;
        }
        struct stat fst{};
        struct stat lst{};
        if (::fstat(fd, &fst) != 0) {
            err = errno;
            ::close(fd);
            return -1;
        }
        if (::lstat(tmp.c_str(), &lst) != 0 || lst.st_dev != fst.st_dev || lst.st_ino != fst.st_ino) {
            ::close(fd); // another writer renamed or removed it while this one waited: take a fresh one
            continue;
        }
        if (!S_ISREG(fst.st_mode) || fst.st_nlink != 1 || fst.st_uid != ::geteuid()) {
            ::unlink(tmp.c_str());
            ::close(fd);
            continue;
        }
        return fd;
    }
    err = EBUSY;
    return -1;
}

struct ScopedFd {
    explicit ScopedFd(int v = -1) : fd(v) {}
    ~ScopedFd() {
        if (fd >= 0) ::close(fd);
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    int release() {
        int out = fd;
        fd = -1;
        return out;
    }
    int fd;
};
#endif

} // namespace

void set_fault_hook_for_test(FaultHook hook) { global_fault_hook() = std::move(hook); }

Status ensure_private_dir(const std::string& path) {
    if (path.empty()) return Status::fail(ErrorCode::invalid_argument, "empty directory path");
    Status f = maybe_fault(FsOp::mkdir_dir, path);
    if (!f.ok()) return f;

#if defined(_WIN32)
    auto is_sep = [](char c) { return c == '/' || c == '\\'; };
    auto is_drive_only = [](const std::string& s) {
        return (s.size() == 2 && s[1] == ':') || (s.size() == 3 && s[1] == ':' && (s[2] == '/' || s[2] == '\\'));
    };
    std::string norm = path;
    while (norm.size() > 1 && is_sep(norm.back()) && !is_drive_only(norm)) norm.pop_back();
    std::size_t unc_skip = 0;
    if (norm.size() >= 2 && is_sep(norm[0]) && is_sep(norm[1])) {
        std::size_t slashes = 0;
        for (std::size_t j = 2; j < norm.size(); ++j) {
            if (is_sep(norm[j]) && ++slashes == 2) {
                unc_skip = j;
                break;
            }
        }
        if (unc_skip == 0) unc_skip = norm.size();
    }
    std::string cur;
    for (std::size_t i = 0; i < norm.size(); ++i) {
        cur.push_back(norm[i]);
        if (!is_sep(norm[i]) && i + 1 < norm.size()) continue;
        std::string comp = cur;
        while (comp.size() > 1 && is_sep(comp.back()) && !is_drive_only(comp)) comp.pop_back();
        if (comp.empty() || comp == "/" || comp == "\\" || is_drive_only(comp) ||
            (unc_skip > 0 && comp.size() <= unc_skip)) {
            continue;
        }
        const DWORD attr = ::GetFileAttributesA(comp.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES) {
            if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                return Status::fail(ErrorCode::io_error, comp + " exists and is not a directory");
            }
            continue;
        }
        if (!::CreateDirectoryA(comp.c_str(), nullptr)) {
            const DWORD e = ::GetLastError();
            if (e != ERROR_ALREADY_EXISTS) {
                return Status::fail(ErrorCode::io_error, "cannot create directory " + comp, {}, {}, {},
                                    "ensure parent directory exists and is writable", static_cast<int>(e));
            }
        }
    }
    const DWORD final_attr = ::GetFileAttributesA(norm.c_str());
    if (final_attr == INVALID_FILE_ATTRIBUTES || !(final_attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (final_attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return Status::fail(ErrorCode::io_error, "refusing symlink or non-directory vault path: " + norm, {}, {}, {},
                            "replace reparse point with a real directory", static_cast<int>(::GetLastError()));
    }
    return Status::success();
#else
    // Create missing parent directories safely without rejecting system ancestors like /tmp or /var -> /private/var.
    std::string cur;
    for (std::size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        if (path[i] == '/' || i + 1 == path.size()) {
            if (cur == "/") continue;
            struct stat st{};
            if (::stat(cur.c_str(), &st) == 0) {
                if (!S_ISDIR(st.st_mode)) {
                    return Status::fail(ErrorCode::io_error, cur + " exists and is not a directory");
                }
            } else if (errno == ENOENT) {
                if (::mkdir(cur.c_str(), 0700) != 0) {
                    if (errno != EEXIST) {
                        return Status::fail(ErrorCode::io_error, "mkdir failed for " + cur, {}, {}, {},
                                            "check parent directory permissions", errno);
                    }
                } else if (::chmod(cur.c_str(), 0700) != 0) {
                    // mkdir's mode is masked by the umask; one that strips owner bits left an unusable directory.
                    return Status::fail(ErrorCode::io_error, "chmod 0700 failed for " + cur, {}, {}, {},
                                        "check parent directory permissions", errno);
                }
            } else {
                return Status::fail(ErrorCode::io_error, "stat failed for " + cur, {}, {}, {}, {}, errno);
            }
        }
    }
    struct stat final_st{};
    if (::lstat(path.c_str(), &final_st) != 0 || S_ISLNK(final_st.st_mode) || !S_ISDIR(final_st.st_mode)) {
        return Status::fail(ErrorCode::io_error, "refusing symlink or non-directory vault path: " + path, {}, {}, {},
                            "replace symlink with a private 0700 directory", errno);
    }
    if (final_st.st_uid != ::geteuid()) {
        return Status::fail(ErrorCode::io_error, "vault directory is owned by another user: " + path);
    }
    if ((final_st.st_mode & 0777) != 0700 && ::chmod(path.c_str(), 0700) != 0) {
        return Status::fail(ErrorCode::io_error, "chmod 0700 failed for " + path, {}, {}, {},
                            "restrict directory permissions to 0700", errno);
    }
    return Status::success();
#endif
}

Status durable_replace(const std::string& path, const void* data, std::size_t len) {
    if (path.empty() || (!data && len > 0)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid path or buffer for durable write");
    }
#if defined(_WIN32)
    const std::string tmp = path + ".tmp";
    if (auto f = maybe_fault(FsOp::open_temp, tmp); !f.ok()) return f;
    HANDLE h = ::CreateFileA(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return Status::fail(ErrorCode::io_error, "cannot open temp file " + tmp, {}, {}, {}, {},
                            static_cast<int>(::GetLastError()));
    }
    if (auto f = maybe_fault(FsOp::write_temp, tmp); !f.ok()) {
        ::CloseHandle(h);
        ::DeleteFileA(tmp.c_str());
        return f;
    }
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::size_t off = 0;
    while (off < len) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(len - off, 1u << 24));
        if (!::WriteFile(h, p + off, chunk, &written, nullptr) || written == 0) {
            const DWORD e = ::GetLastError();
            ::CloseHandle(h);
            ::DeleteFileA(tmp.c_str());
            return Status::fail(ErrorCode::io_error, "write failed for " + tmp, {}, {}, {}, {}, static_cast<int>(e));
        }
        off += written;
    }
    if (auto f = maybe_fault(FsOp::sync_temp, tmp); !f.ok() || !::FlushFileBuffers(h)) {
        const DWORD e = f.ok() ? ::GetLastError() : 0;
        ::CloseHandle(h);
        ::DeleteFileA(tmp.c_str());
        return f.ok() ? Status::fail(ErrorCode::io_error, "FlushFileBuffers failed", {}, {}, {}, {}, static_cast<int>(e))
                      : f;
    }
    ::CloseHandle(h);
    if (auto f = maybe_fault(FsOp::close_temp, tmp); !f.ok()) {
        ::DeleteFileA(tmp.c_str());
        return f;
    }
    if (auto f = maybe_fault(FsOp::rename_temp, path); !f.ok() ||
        !::MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD e = f.ok() ? ::GetLastError() : 0;
        ::DeleteFileA(tmp.c_str());
        return f.ok() ? Status::fail(ErrorCode::io_error, "MoveFileExA failed", {}, {}, {}, {}, static_cast<int>(e)) : f;
    }
    const std::string dir = parent_dir(path);
    if (auto f = maybe_fault(FsOp::sync_dir, dir); !f.ok()) return f;
    HANDLE dh = ::CreateFileA(dir.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dh != INVALID_HANDLE_VALUE) {
        const BOOL flushed = ::FlushFileBuffers(dh);
        const DWORD e = flushed ? 0 : ::GetLastError();
        ::CloseHandle(dh);
        if (!flushed && e != ERROR_ACCESS_DENIED && e != ERROR_INVALID_FUNCTION) {
            return Status::fail(ErrorCode::io_error, "directory FlushFileBuffers failed for " + dir, {}, {}, {},
                                "directory metadata not yet durable; retry flush", static_cast<int>(e));
        }
    }
    return Status::success();
#else
    const std::string tmp = path + ".tmp";
    if (auto f = maybe_fault(FsOp::open_temp, tmp); !f.ok()) return f;
    // The temp name is shared by every writer of `path`, so this writer must own it from open to rename: an flock
    // on the temp inode, held until after the rename, and a check that the name still names the locked inode.
    // Without it a second writer's O_TRUNC truncated the first writer's temp mid-write and the first rename
    // published a mix of both (a torn seat vault or key file).
    int err = 0;
    ScopedFd fd(open_locked_temp(tmp, err));
    if (fd.fd < 0) {
        return Status::fail(ErrorCode::io_error, "cannot open temp file " + tmp, {}, {}, {},
                            "verify vault directory is writable and not a symlink", err);
    }
    if (::fchmod(fd.fd, 0600) != 0 || ::ftruncate(fd.fd, 0) != 0) {
        const int e = errno;
        ::unlink(tmp.c_str());
        return Status::fail(ErrorCode::io_error, "fchmod 0600 or truncate failed on " + tmp, {}, {}, {}, {}, e);
    }
    if (auto f = maybe_fault(FsOp::write_temp, tmp); !f.ok()) {
        ::unlink(tmp.c_str());
        return f;
    }
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::size_t off = 0;
    while (off < len) {
        const ssize_t n = ::write(fd.fd, p + off, std::min<std::size_t>(len - off, 1u << 24));
        if (n < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            ::unlink(tmp.c_str());
            return Status::fail(ErrorCode::io_error, "write failed on " + tmp, {}, {}, {},
                                "free disk space or fix directory permissions and flush pending writes", e);
        }
        off += static_cast<std::size_t>(n);
    }
    if (auto f = maybe_fault(FsOp::sync_temp, tmp); !f.ok()) {
        ::unlink(tmp.c_str());
        return f;
    }
    if (sync_fd(fd.fd) != 0) {
        const int e = errno;
        ::unlink(tmp.c_str());
        return Status::fail(ErrorCode::io_error, "fsync failed on " + tmp, {}, {}, {}, {}, e);
    }
    if (auto f = maybe_fault(FsOp::close_temp, tmp); !f.ok()) {
        ::unlink(tmp.c_str());
        return f;
    }
    if (auto f = maybe_fault(FsOp::rename_temp, path); !f.ok()) {
        ::unlink(tmp.c_str());
        return f;
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        const int e = errno;
        ::unlink(tmp.c_str());
        return Status::fail(ErrorCode::io_error, "rename failed onto " + path, {}, {}, {}, {}, e);
    }
    // The data is fsynced; close (and so unlock) only now, after the rename, so no other writer can reuse the inode
    // while it is still the temp file.
    (void)::close(fd.release());
    const std::string dir = parent_dir(path);
    if (auto f = maybe_fault(FsOp::sync_dir, dir); !f.ok()) return f;
    ScopedFd dfd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (dfd.fd < 0 || sync_fd(dfd.fd) != 0) {
        return Status::fail(ErrorCode::io_error, "directory sync failed for " + dir, {}, {}, {},
                            "directory metadata not yet durable; retry flush", errno);
    }
    return Status::success();
#endif
}

Status check_private_regular_file(const std::string& path, std::uint64_t expected_uid) {
    if (path.empty()) return Status::fail(ErrorCode::invalid_argument, "empty path");
#if defined(_WIN32)
    DWORD attr = ::GetFileAttributesA(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return Status::fail(ErrorCode::missing_key, "file not found: " + path, {}, {}, {}, {},
                            static_cast<int>(::GetLastError()));
    }
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return Status::fail(ErrorCode::io_error, "unsafe or non-regular file: " + path);
    }
    (void)expected_uid;
    return Status::success();
#else
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return Status::fail(errno == ENOENT ? ErrorCode::missing_key : ErrorCode::io_error,
                            "cannot stat " + path, {}, {}, {}, "ensure private regular file exists", errno);
    }
    if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
        return Status::fail(ErrorCode::io_error, "refusing symlink or non-regular file: " + path, {}, {}, {},
                            "replace with a regular 0600 file");
    }
    if (st.st_nlink != 1) {
        return Status::fail(ErrorCode::io_error, "refusing hardlinked private file: " + path);
    }
    const std::uint64_t uid = (expected_uid == ~std::uint64_t{0}) ? static_cast<std::uint64_t>(::geteuid()) : expected_uid;
    if (static_cast<std::uint64_t>(st.st_uid) != uid) {
        return Status::fail(ErrorCode::io_error, "wrong owner on private file: " + path);
    }
    if ((st.st_mode & 0077) != 0) {
        return Status::fail(ErrorCode::io_error, "private file permissions too open (require 0600): " + path, {}, {}, {},
                            "run: chmod 600 " + path);
    }
    return Status::success();
#endif
}

Status secure_read_file(const std::string& path, std::size_t max_bytes, SecretBytes& out, bool require_mode_0600) {
    out.clear();
    if (path.empty() || max_bytes == 0) return Status::fail(ErrorCode::invalid_argument, "invalid read arguments");
#if defined(_WIN32)
    HANDLE h = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = ::GetLastError();
        return Status::fail(e == ERROR_FILE_NOT_FOUND ? ErrorCode::missing_key : ErrorCode::io_error,
                            "cannot open " + path, {}, {}, {}, {}, static_cast<int>(e));
    }
    LARGE_INTEGER sz{};
    if (!::GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || static_cast<std::uint64_t>(sz.QuadPart) > max_bytes) {
        ::CloseHandle(h);
        return Status::fail(ErrorCode::io_error, "file exceeds size limit: " + path);
    }
    out.resize(static_cast<std::size_t>(sz.QuadPart));
    DWORD got = 0;
    if (sz.QuadPart > 0 && !::ReadFile(h, out.data(), static_cast<DWORD>(sz.QuadPart), &got, nullptr)) {
        const DWORD e = ::GetLastError();
        ::CloseHandle(h);
        out.clear();
        return Status::fail(ErrorCode::io_error, "read failed: " + path, {}, {}, {}, {}, static_cast<int>(e));
    }
    ::CloseHandle(h);
    (void)require_mode_0600;
    return Status::success();
#else
    ScopedFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (fd.fd < 0) {
        return Status::fail(errno == ENOENT ? ErrorCode::missing_key : ErrorCode::io_error,
                            "cannot open " + path, {}, {}, {}, "ensure file exists and is not a symlink", errno);
    }
    struct stat st{};
    if (::fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        return Status::fail(ErrorCode::io_error, "not a regular file: " + path, {}, {}, {}, {}, errno);
    }
    if (st.st_uid != ::geteuid()) {
        return Status::fail(ErrorCode::io_error, "file owned by another user: " + path);
    }
    if (require_mode_0600 && (st.st_mode & 0077) != 0) {
        return Status::fail(ErrorCode::io_error, "refusing secret/key file readable by group/others: " + path, {}, {}, {},
                            "chmod 600 " + path);
    }
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        return Status::fail(ErrorCode::io_error, "file exceeds max size: " + path);
    }
    out.resize(static_cast<std::size_t>(st.st_size));
    std::size_t off = 0;
    while (off < out.size()) {
        const ssize_t n = ::read(fd.fd, out.data() + off, out.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            out.clear();
            return Status::fail(ErrorCode::io_error, "read error on " + path, {}, {}, {}, {}, errno);
        }
        if (n == 0) break;
        off += static_cast<std::size_t>(n);
    }
    out.resize(off);
    return Status::success();
#endif
}

Status secure_read_public_file(const std::string& path, std::size_t max_bytes, std::string& out) {
    SecretBytes tmp;
    Status s = secure_read_file(path, max_bytes, tmp, false);
    if (!s.ok()) return s;
    out.assign(reinterpret_cast<const char*>(tmp.data()), tmp.size());
    return Status::success();
}

SlotLock::~SlotLock() { release(); }

SlotLock::SlotLock(SlotLock&& other) noexcept : handle_(other.handle_) { other.handle_ = -1; }

SlotLock& SlotLock::operator=(SlotLock&& other) noexcept {
    if (this != &other) {
        release();
        handle_ = other.handle_;
        other.handle_ = -1;
    }
    return *this;
}

Status SlotLock::acquire(const std::string& lock_path, SlotLock& out) {
    out.release();
    if (lock_path.empty()) return Status::fail(ErrorCode::invalid_argument, "empty lock path");
#if defined(_WIN32)
    HANDLE h = ::CreateFileA(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return Status::fail(ErrorCode::io_error, "cannot open lock " + lock_path, {}, {}, {}, {},
                            static_cast<int>(::GetLastError()));
    }
    OVERLAPPED ov{};
    if (!::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
        const DWORD e = ::GetLastError();
        ::CloseHandle(h);
        return Status::fail((e == ERROR_LOCK_VIOLATION || e == ERROR_IO_PENDING) ? ErrorCode::lock_busy
                                                                                 : ErrorCode::io_error,
                            "vault lock unavailable: " + lock_path, {}, {}, {}, {}, static_cast<int>(e));
    }
    out.handle_ = reinterpret_cast<std::intptr_t>(h);
    return Status::success();
#else
    const int fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return Status::fail(ErrorCode::io_error, "cannot open lock " + lock_path, {}, {}, {}, {}, errno);
    }
    while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EINTR) continue;
        const int e = errno;
        ::close(fd);
        return Status::fail(e == EWOULDBLOCK ? ErrorCode::lock_busy : ErrorCode::io_error,
                            "vault lock unavailable: " + lock_path, {}, {}, {}, {}, e);
    }
    out.handle_ = static_cast<std::intptr_t>(fd);
    return Status::success();
#endif
}

void SlotLock::release() noexcept {
    if (handle_ == -1) return;
#if defined(_WIN32)
    OVERLAPPED ov{};
    HANDLE h = reinterpret_cast<HANDLE>(handle_);
    ::UnlockFileEx(h, 0, 1, 0, &ov);
    ::CloseHandle(h);
#else
    ::close(static_cast<int>(handle_));
#endif
    handle_ = -1;
}

} // namespace nexus::app::vault::fs
