// nexus core, layer 1: the platform on POSIX (Linux, macOS, iOS, FreeBSD, Android). platform.h says what each call
// promises; the comments here say how.
#include "internal.h"
#include "platform/local_timeout.h"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>
#include <thread>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <Availability.h>
#include <TargetConditionals.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <spawn.h>
// posix_spawn_file_actions_addchdir from macOS 26, the _np name before it (deprecated from 26); neither on iOS.
#if TARGET_OS_OSX && __MAC_OS_X_VERSION_MIN_REQUIRED >= 260000
#define CORE_SPAWN_ADDCHDIR posix_spawn_file_actions_addchdir
#elif TARGET_OS_OSX
#define CORE_SPAWN_ADDCHDIR posix_spawn_file_actions_addchdir_np
#endif
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__) || defined(__FreeBSD__)
#include <sys/sysctl.h>
#endif
#if defined(__FreeBSD__)
#include <sys/user.h>
#endif

#if !defined(__APPLE__)
extern char** environ;
#endif

namespace nexus::core::platform { namespace {

// The process's environment. On Apple through _NSGetEnviron: a dylib or framework cannot link the `environ` symbol.
char** process_environment() {
#if defined(__APPLE__)
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

Code code_for(int err) { if (err == EAGAIN || err == EWOULDBLOCK) return Code::busy;
    switch (err) { case ENOENT: case ENOTDIR: return Code::not_found;
        case ENAMETOOLONG: return Code::too_long;
        case EEXIST: return Code::exists;
        case EISDIR: case ELOOP: return Code::invalid;
        case EPIPE: case ECONNRESET: return Code::closed;
        default: return Code::os; } }

[[maybe_unused]] inline std::string pick_err_msg(int rc, const char* buf, int err) { return rc == 0 ? std::string(buf) : ("errno " + std::to_string(err)); }
[[maybe_unused]] inline std::string pick_err_msg(const char* msg, const char*, int) { return msg != nullptr ? std::string(msg) : std::string(); }
Status refuse(Code code, int err, const std::string& what) { char buf[128] = {};
    std::string msg = err != 0 ? pick_err_msg(::strerror_r(err, buf, sizeof buf), buf, err) : std::string(); return Status{code, err, err != 0 ? what + ": " + msg : what}; }
int open_eintr(const char* path, int flags, mode_t mode = 0) {
    int fd; while ((fd = ::open(path, flags, mode)) < 0 && errno == EINTR) {} return fd;
}

Status from_errno(const std::string& what) {
    int err = errno; return refuse(code_for(err), err, what);
}

bool has_nul(const std::string& s) { return s.find('\0') != std::string::npos; }
bool bad_file_path(const std::string& p) { return p.empty() || has_nul(p) || p.back() == '/'; }

int set_cloexec(int fd) {
    int result;
    while ((result = ::fcntl(fd, F_SETFD, FD_CLOEXEC)) < 0 && errno == EINTR) {
    }
    return result;
}

// fsync, and on Apple F_FULLFSYNC, which asks the drive to empty its own cache (fsync there does not).
int sync_fd(int fd) {
#if defined(__APPLE__)
    for (;;) { if (::fcntl(fd, F_FULLFSYNC) == 0) return 0; if (errno != EINTR) break; }
#endif
    for (;;) { if (::fsync(fd) == 0) return 0; if (errno != EINTR) return -1; }
}

std::string directory_of(const std::string& path) {
    std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? "." : (slash == 0 ? "/" : path.substr(0, slash));
}
std::string trim_slashes(std::string p) { while (p.size() > 1 && p.back() == '/') p.pop_back(); return p; }
Status sync_parent_dir(const std::string& path, const std::string& call, bool required) {
    const std::string dir = directory_of(path);
    int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    while (dfd < 0 && errno == EINTR) dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return required ? from_errno(call + ": open directory " + dir) : Status{};
    Handle dh(dfd);
    if (sync_fd(dfd) != 0 && required) return from_errno(call + ": fsync directory " + dir);
    return Status{};
}

}  // namespace

void Handle::reset(native_handle h) {
    if (h_ != invalid_handle) ::close(static_cast<int>(h_));
    h_ = h;
}

// ---- Durable files ----

namespace internal {

Status durable_replace_until(const std::string& path, const void* data, std::size_t size, int stop_after,
                             StepSeen seen, void* context, bool executable) {
    const std::string call = "durable_replace " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    struct stat st;
    if (::lstat(path.c_str(), &st) == 0 && !S_ISREG(st.st_mode))
        return refuse(Code::invalid, 0, call + (S_ISDIR(st.st_mode) ? ": a directory" : ": not a regular file"));
    auto reached = [&](int step) { if (seen != nullptr) seen(step, context); return stop_after == step; };
    auto stopped = [&](int step) { return refuse(Code::os, 0, call + ": stopped after step " + std::to_string(step)); };
    const std::string temp = temp_path(path);
    struct stat tst;
    if (::lstat(temp.c_str(), &tst) == 0) {
        if (S_ISDIR(tst.st_mode)) { if (::rmdir(temp.c_str()) != 0) return refuse(Code::exists, errno, call + ": unsafe temporary directory " + temp); }
        else if (!S_ISREG(tst.st_mode) || tst.st_nlink != 1) return refuse(Code::exists, 0, call + ": unsafe temporary path " + temp);
        else ::unlink(temp.c_str());
    }
    const mode_t mode = executable ? 0700 : 0600;
    int fd = open_eintr(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, mode);
    if (fd < 0) return errno == ENXIO ? refuse(Code::invalid, ENXIO, call + ": temporary path is a FIFO/device") : from_errno(call + ": open " + temp);
    Handle file(fd);
    if (::fstat(fd, &tst) != 0 || !S_ISREG(tst.st_mode) || tst.st_nlink != 1) {
        file.reset(); return refuse(Code::invalid, 0, call + ": temporary path is not an exclusive regular file");
    }
    auto give_up = [&](const std::string& step) { Status s = from_errno(call + ": " + step); file.reset(); ::unlink(temp.c_str()); return s; };
    int chmod_rc;
    while ((chmod_rc = ::fchmod(fd, mode)) != 0 && errno == EINTR) {}
    if (chmod_rc != 0) return give_up("fchmod " + temp);
    if (reached(open_temp)) return stopped(open_temp);
    const char* bytes = static_cast<const char*>(data);
    for (std::size_t done = 0; done < size;) {
        ssize_t n = ::write(fd, bytes + done, std::min<std::size_t>(size - done, 1u << 30));
        if (n < 0) { if (errno == EINTR) continue; return give_up("write " + temp); }
        if (n == 0) return give_up("write " + temp);
        done += static_cast<std::size_t>(n);
    }
    if (reached(write_temp)) return stopped(write_temp);
    if (sync_fd(fd) != 0) return give_up("fsync " + temp);
    if (reached(sync_temp)) return stopped(sync_temp);
    if (::close(static_cast<int>(file.release())) != 0 && errno != EINTR) return give_up("close " + temp);
    if (reached(close_temp)) return stopped(close_temp);
    if (::rename(temp.c_str(), path.c_str()) != 0) return give_up("rename " + temp);
    if (reached(rename_temp)) return stopped(rename_temp);
    if (Status ss = sync_parent_dir(path, call, true); !ss.ok()) return ss;
    if (reached(sync_dir)) return stopped(sync_dir);
    return Status{};
}

}  // namespace internal

Status durable_make_directory(const std::string& path) {
    const std::string call = "durable_make_directory " + path; if (path.empty() || has_nul(path)) return refuse(Code::invalid, 0, call + ": not a directory path");
    const std::string trimmed = trim_slashes(path);
    if (::mkdir(trimmed.c_str(), 0700) != 0) {
        int err = errno; struct stat st;
        if (err != EEXIST) return refuse(code_for(err), err, call + ": mkdir");
        if (::lstat(trimmed.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
            return refuse(Code::exists, 0, call + ": something that is not a directory is there");
    }
    return sync_parent_dir(trimmed, call, true);
}

Status read_file(const std::string& path, std::size_t limit, std::string& out) {
    const std::string call = "read_file " + path; if (path.empty() || has_nul(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    int fd = open_eintr(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return from_errno(call);
    Handle file(fd);
    struct stat st;
    if (::fstat(fd, &st) != 0) return from_errno(call + ": fstat");
    if (!S_ISREG(st.st_mode)) return refuse(Code::invalid, 0, call + (S_ISDIR(st.st_mode) ? ": a directory" : ": not a regular file"));
    std::string bytes;
    char buffer[65536];
    for (;;) {
        ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0) { if (errno == EINTR) continue; return from_errno(call + ": read"); }
        if (n == 0) break;
        if (static_cast<std::size_t>(n) > limit - bytes.size()) return refuse(Code::too_long, 0, call + ": larger than " + std::to_string(limit) + " bytes");
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
    out = std::move(bytes); return Status{};
}

Status read_file_tail(const std::string& path, std::size_t limit, std::string& out) {
    out.clear(); const std::string call = "read_file_tail " + path;
    if (path.empty() || has_nul(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    int fd = open_eintr(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return from_errno(call);
    Handle file(fd); struct stat st{};
    if (::fstat(fd, &st) != 0) return from_errno(call + ": fstat");
    if (!S_ISREG(st.st_mode)) return refuse(Code::invalid, 0, call + ": not a regular file");
    if (limit == 0 || st.st_size <= 0) return Status{};
    const std::uint64_t sz = static_cast<std::uint64_t>(st.st_size), skip = sz > limit ? sz - limit : 0;
    if (skip > 0 && ::lseek(fd, static_cast<off_t>(skip), SEEK_SET) < 0) return from_errno(call + ": lseek");
    std::string bytes; char buffer[65536];
    while (bytes.size() < limit) {
        ssize_t n = ::read(fd, buffer, std::min<std::size_t>(sizeof buffer, limit - bytes.size()));
        if (n < 0) { if (errno == EINTR) continue; return from_errno(call + ": read"); }
        if (n == 0) break;
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
    out = std::move(bytes); return Status{};
}

bool is_no_space(const Status& status) { return status.os_error == ENOSPC || status.os_error == EDQUOT; }

Status list_directory(const std::string& path, std::vector<std::string>& entries) {
    entries.clear();
    const std::string call = "list_directory " + path; if (path.empty() || has_nul(path)) return refuse(Code::invalid, 0, call + ": not a directory path");
    DIR* dir = ::opendir(path.c_str());
    if (dir == nullptr) return from_errno(call);
    while (struct dirent* ent = ::readdir(dir)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        entries.emplace_back(ent->d_name);
    }
    ::closedir(dir);
    return Status{};
}

Status remove_tree(const std::string& path) {
    const std::string call = "remove_tree " + path; if (path.empty() || has_nul(path) || path == "/") return refuse(Code::invalid, 0, call + ": invalid path");
    const std::string trimmed = trim_slashes(path);
    struct stat st{};
    if (::lstat(trimmed.c_str(), &st) != 0) return errno == ENOENT ? Status{} : from_errno(call);
    if (S_ISDIR(st.st_mode)) {
        std::vector<std::string> children;
        if (Status s = list_directory(trimmed, children); !s.ok()) return s;
        for (const std::string& name : children) if (Status s = remove_tree(trimmed + "/" + name); !s.ok()) return s;
        if (::rmdir(trimmed.c_str()) != 0 && errno != ENOENT) return from_errno(call + ": rmdir");
    } else if (::unlink(trimmed.c_str()) != 0 && errno != ENOENT) return from_errno(call + ": unlink");
    return sync_parent_dir(trimmed, call, false);
}

Status file_size(const std::string& path, std::uint64_t& size_out) {
    size_out = 0;
    const std::string call = "file_size " + path; if (path.empty() || has_nul(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return from_errno(call);
    if (S_ISDIR(st.st_mode)) return refuse(Code::invalid, 0, call + ": a directory");
    size_out = static_cast<std::uint64_t>(st.st_size);
    return Status{};
}

namespace internal {
Status preallocate_file_until(const std::string& path, std::uint64_t bytes, std::uint64_t fail_after_chunks) {
    const std::string call = "preallocate_file " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    struct stat pre{};
    const bool existed = (::lstat(path.c_str(), &pre) == 0);
    if (existed && S_ISDIR(pre.st_mode)) return refuse(Code::invalid, 0, call + ": a directory");
    int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return from_errno(call);
    Handle file(fd);
    struct stat st{};
    if (::fstat(fd, &st) != 0) return from_errno(call + ": fstat");
    std::uint64_t cur = static_cast<std::uint64_t>(st.st_size);
    if (cur < bytes) {
        static constexpr char kZeros[16384]{};
        std::uint64_t off = cur, chunks = 0;
        while (off < bytes) {
            const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(bytes - off, sizeof kZeros));
            const bool injected = fail_after_chunks > 0 && chunks >= fail_after_chunks;
            ssize_t n = injected ? (errno = ENOSPC, -1) : ::pwrite(fd, kZeros, chunk, static_cast<off_t>(off));
            if (n < 0) {
                if (errno == EINTR) continue;
                Status s = from_errno(call + ": pwrite");
                // What it wrote is given back: a file that was there goes back to its size, a new one goes.
                if (existed && ::ftruncate(fd, static_cast<off_t>(cur)) != 0) {
                    // The grow failed and so did giving it back: the file keeps what it took; the write's error is
                    // the one that matters.
                }
                file.reset();
                if (!existed) ::unlink(path.c_str());
                return s;
            }
            off += static_cast<std::size_t>(n);
            ++chunks;
        }
    }
    if (sync_fd(fd) != 0) return from_errno(call + ": fsync");
    return sync_parent_dir(path, call, true);
}
}  // namespace internal

Status preallocate_file(const std::string& path, std::uint64_t bytes) {
    return internal::preallocate_file_until(path, bytes, 0);
}

Status free_space(const std::string& path, std::uint64_t& bytes) {
    struct statvfs st {};
    if (::statvfs(path.c_str(), &st) != 0) {
        return from_errno("free_space " + path);
    }
    bytes = static_cast<std::uint64_t>(st.f_bavail) * static_cast<std::uint64_t>(st.f_frsize);
    return Status{};
}

Status overwrite_file_inplace(const std::string& path, const void* data, std::size_t size) {
    const std::string call = "overwrite_file_inplace " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return from_errno(call);
    Handle file(fd);
    struct stat st{};
    if (::fstat(fd, &st) != 0) return from_errno(call + ": fstat");
    if (!S_ISREG(st.st_mode)) return refuse(Code::invalid, 0, call + ": not a regular file");
    if (static_cast<std::uint64_t>(size) > static_cast<std::uint64_t>(st.st_size)) {
        return refuse(Code::too_long, 0, call + ": payload exceeds preallocated slot");
    }
    const auto* bytes = static_cast<const char*>(data);
    for (std::size_t done = 0; done < size;) {
        ssize_t n = ::pwrite(fd, bytes + done, std::min<std::size_t>(size - done, 1u << 30), static_cast<off_t>(done));
        if (n < 0) { if (errno == EINTR) continue; return from_errno(call + ": pwrite"); }
        done += static_cast<std::size_t>(n);
    }
    if (sync_fd(fd) != 0) return from_errno(call + ": fsync");
    return Status{};
}

Status truncate_file(const std::string& path, std::uint64_t size) {
    const std::string call = "truncate_file " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return from_errno(call);
    Handle file(fd);
    if (::ftruncate(fd, static_cast<off_t>(size)) != 0) return from_errno(call + ": ftruncate");
    if (sync_fd(fd) != 0) return from_errno(call + ": fsync");
    return sync_parent_dir(path, call, false);
}

Status remove_file(const std::string& path) {
    const std::string call = "remove_file " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": invalid path");
    if (::unlink(path.c_str()) != 0) return errno == ENOENT ? Status{} : from_errno(call);
    return sync_parent_dir(path, call, false);
}

bool directory_exists(const std::string& path) {
    if (path.empty() || has_nul(path)) return false;
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

Status random_bytes(void* dst, std::size_t count) {
    if (count == 0) return Status{};
    if (dst == nullptr) return refuse(Code::invalid, 0, "random_bytes: null destination");
#if defined(__APPLE__) || defined(__FreeBSD__)
    ::arc4random_buf(dst, count);
    return Status{};
#else
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return from_errno("random_bytes: open /dev/urandom");
    Handle h(fd);
    auto* out = static_cast<unsigned char*>(dst);
    std::size_t done = 0;
    while (done < count) {
        ssize_t n = ::read(fd, out + done, count - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return from_errno("random_bytes: read /dev/urandom");
        }
        if (n == 0) return refuse(Code::os, 0, "random_bytes: unexpected EOF on /dev/urandom");
        done += static_cast<std::size_t>(n);
    }
    return Status{};
#endif
}

std::int64_t current_process_id() { return static_cast<std::int64_t>(::getpid()); }
std::int64_t process_session_id(std::int64_t pid) {
    pid_t r = ::getsid(static_cast<pid_t>(pid <= 0 ? 0 : pid));
    return r > 0 ? static_cast<std::int64_t>(r) : 0;
}
bool handle_open(native_handle h) { return h >= 0 && h <= INT_MAX && ::fcntl(static_cast<int>(h), F_GETFD) >= 0; }
bool has_open_path_under(const std::string& dir) {
    std::string pfx = trim_slashes(dir);
    if (pfx.empty() || has_nul(pfx)) return false;
    char rp_buf[4096]{};
    const std::string canon = ::realpath(pfx.c_str(), rp_buf) ? trim_slashes(rp_buf) : std::string();
    auto match = [&](const std::string& t) {
        auto m1 = [&](const std::string& b) { return !b.empty() && (t == b || (t.size() > b.size() && t.compare(0, b.size(), b) == 0 && t[b.size()] == '/')); };
        return m1(pfx) || m1(canon);
    };
#if defined(__APPLE__) && defined(F_GETPATH)
    for (int fd = 0; fd < 256; ++fd) { char p[PATH_MAX]{}; if (::fcntl(fd, F_GETPATH, p) == 0 && match(p)) return true; }
#elif defined(__FreeBSD__) && defined(F_KINFO)
    for (int fd = 0; fd < 256; ++fd) { struct kinfo_file kf{}; kf.kf_structsize = sizeof kf; if (::fcntl(fd, F_KINFO, &kf) == 0 && match(kf.kf_path)) return true; }
#else
    if (DIR* d = ::opendir("/proc/self/fd")) {
        const int dfd = ::dirfd(d);
        while (struct dirent* e = ::readdir(d)) {
            if (std::atoi(e->d_name) == dfd) continue;
            char lnk[4096]{}; ssize_t n = ::readlink((std::string("/proc/self/fd/") + e->d_name).c_str(), lnk, sizeof lnk - 1);
            if (n > 0 && match(std::string(lnk, static_cast<std::size_t>(n)))) { ::closedir(d); return true; }
        }
        ::closedir(d);
    }
#endif
    return false;
}
Status ancestor_pids(std::vector<std::int64_t>& out) {
    out.clear();
#if !defined(__APPLE__) && !defined(__FreeBSD__)
    std::string self_text;
    if (Status ss = read_file("/proc/self/stat", 4096, self_text); !ss.ok()) return ss;
#endif
    pid_t cur = ::getppid();
    for (int depth = 0; depth < 64 && cur > 1; ++depth) {
        out.push_back(static_cast<std::int64_t>(cur)); pid_t next = 0;
#if defined(__APPLE__)
        int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, cur}; struct kinfo_proc kp{}; std::size_t len = sizeof kp;
        if (::sysctl(mib, 4, &kp, &len, nullptr, 0) != 0) { if (depth == 0 && errno != ESRCH) return from_errno("ancestor_pids"); break; }
        if (len == 0) break;
        next = kp.kp_eproc.e_ppid;
#elif defined(__FreeBSD__)
        int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, cur}; struct kinfo_proc kp{}; std::size_t len = sizeof kp;
        if (::sysctl(mib, 4, &kp, &len, nullptr, 0) != 0) { if (depth == 0 && errno != ESRCH) return from_errno("ancestor_pids"); break; }
        if (len == 0) break;
        next = kp.ki_ppid;
#else
        std::string text;
        if (!read_file("/proc/" + std::to_string(cur) + "/stat", 4096, text).ok()) break;
        std::size_t rp = text.rfind(')');
        if (rp == std::string::npos || rp + 2 >= text.size()) break;
        const char* p = text.c_str() + rp + 2;
        while (*p != '\0' && *p != ' ') ++p;
        while (*p == ' ') ++p;
        char* end = nullptr; long pp = std::strtol(p, &end, 10);
        if (end == p) break;
        next = static_cast<pid_t>(pp);
#endif
        if (next <= 0 || next == cur) break;
        cur = next;
    }
    return Status{};
}

Status read_lock_holder_pid(const std::string& path, bool& held, std::int64_t& pid) {
    held = false;
    pid = 0;
    const std::string call = "read_lock_holder " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": invalid path");
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? Status{} : from_errno(call);
    Handle file(fd);
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) { ::flock(fd, LOCK_UN); return Status{}; }
    if (errno != EWOULDBLOCK && errno != EAGAIN) return from_errno(call + ": flock");
    held = true;
    char holder[32] = {};
    ssize_t n = ::pread(fd, holder, sizeof holder - 1, 0);
    if (n > 0) {
        char* end = nullptr;
        long parsed = std::strtol(holder, &end, 10);
        if (end != holder && parsed > 0) pid = static_cast<std::int64_t>(parsed);
    }
    return Status{};
}

namespace internal {
int group_then_open_gate(int pid, SetGroup set_group, int gate_fd) {
    int answer;
    while ((answer = set_group(pid, pid)) != 0 && errno == EINTR) {}
    if (answer != 0) return errno;
    // The caller has SIGPIPE blocked. A child killed before it read leaves the gate with no reader: the write answers
    // EPIPE and raises a SIGPIPE that would stay pending and kill this process once the mask is put back, so a SIGPIPE
    // that this write raised (none was pending before it) is taken here.
    sigset_t pipe_only, pending_before;
    sigemptyset(&pipe_only);
    sigaddset(&pipe_only, SIGPIPE);
    sigemptyset(&pending_before);
    (void)::sigpending(&pending_before);
    const char go = 'G';
    ssize_t n;
    while ((n = ::write(gate_fd, &go, 1)) < 0 && errno == EINTR) {}
    if (n == 1) return 0;
    const int err = n < 0 ? errno : EIO;
    sigset_t pending_after;
    sigemptyset(&pending_after);
    if (err == EPIPE && !sigismember(&pending_before, SIGPIPE) && ::sigpending(&pending_after) == 0 &&
        sigismember(&pending_after, SIGPIPE)) {
        int taken = 0;
        (void)::sigwait(&pipe_only, &taken);
    }
    return err;
}

bool wait_for_gate(int gate_fd) {
    char go = 0;
    ssize_t n;
    while ((n = ::read(gate_fd, &go, 1)) < 0 && errno == EINTR) {}
    return n == 1 && go == 'G';
}

Status open_spare_handle(Handle& out) {
    int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return from_errno("reserve_fd: open /dev/null");
    out = Handle(fd);
    return Status{};
}
}  // namespace internal

// ---- The single-owner lock ----

// flock locks the open file description: the kernel drops it when the last descriptor of it closes, which happens
// when the holder dies. O_CLOEXEC keeps a child from holding a copy past its parent's death (CoreLock.tla, the
// "inherit" witness), and the file is never unlinked, so two holders can never lock two different files at one path
// (the "unlink" witness).
Status Lock::try_acquire(const std::string& path, Lock& out) {
    const std::string call = "lock " + path; if (bad_file_path(path)) return refuse(Code::invalid, 0, call + ": not a file path");
    struct stat lst;
    if (::lstat(path.c_str(), &lst) == 0 && (!S_ISREG(lst.st_mode) || lst.st_nlink != 1)) {
        return refuse(Code::invalid, 0, call + ": lock path is not an exclusive regular file");
    }
    int fd = open_eintr(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return from_errno(call);
    Handle file(fd);
    if (::fstat(fd, &lst) != 0 || !S_ISREG(lst.st_mode) || lst.st_nlink != 1) {
        return refuse(Code::invalid, 0, call + ": lock path is not an exclusive regular file");
    }
    int flk;
    while ((flk = ::flock(fd, LOCK_EX | LOCK_NB)) != 0 && errno == EINTR) {}
    if (flk != 0) {
        int err = errno;
        if (err != EWOULDBLOCK && err != EAGAIN) return refuse(code_for(err), err, call + ": flock");
        char holder[32] = {};
        ssize_t n;
        while ((n = ::pread(fd, holder, sizeof holder - 1, 0)) < 0 && errno == EINTR) {}
        std::string who = n > 0 ? std::string(holder, static_cast<std::size_t>(n)) : std::string();
        who.erase(std::remove(who.begin(), who.end(), '\n'), who.end());
        return refuse(Code::busy, 0, call + ": held" + (who.empty() ? std::string() : " by process " + who));
    }
    const std::string pid = std::to_string(::getpid()) + "\n";
    int trc = 0;
    while ((trc = ::ftruncate(fd, 0)) != 0 && errno == EINTR) {}
    const int trunc_err = (trc != 0) ? errno : 0;
    if (trc != 0 && trunc_err != ENOSPC && trunc_err != EDQUOT) return from_errno(call + ": write the holder's process id");
    ssize_t pw = 0;
    while ((pw = ::pwrite(fd, pid.data(), pid.size(), 0)) < 0 && errno == EINTR) {}
    const int wr_err = (pw < 0) ? errno : EIO;
    if (pw != static_cast<ssize_t>(pid.size()) && wr_err != ENOSPC && wr_err != EDQUOT && trunc_err != ENOSPC && trunc_err != EDQUOT) {
        errno = wr_err;
        return from_errno(call + ": write the holder's process id");
    }
    out.release();
    out.file_ = std::move(file);
    return Status{};
}

void Lock::release() {
    if (!file_.valid()) return;
    int fd = static_cast<int>(file_.get());
    // Empty the holder's id while still holding: once unlocked, the next holder writes its own.
    if (::ftruncate(fd, 0) != 0) {
        // Only the message of a later refusal is affected; the lock itself is released below.
    }
    ::flock(fd, LOCK_UN);
    file_.reset();
}

// ---- Processes ----

namespace {

ExitStatus decode(int raw) {
    ExitStatus status;
    if (WIFSIGNALED(raw)) {
        status.signaled = true;
        status.code = WTERMSIG(raw);
    } else status.code = WEXITSTATUS(raw);
    return status;
}

#if !defined(__APPLE__) || TARGET_OS_OSX
// Closes every descriptor from `low` to `high` inclusive, in the child after fork (async-signal-safe calls only).
void close_span(int low, int high, int open_max) {
    if (low > high) return;
#if defined(__FreeBSD__)
    if (::close_range(static_cast<unsigned>(low), static_cast<unsigned>(high), 0) == 0) return;
#elif defined(__linux__) && defined(SYS_close_range)
    if (::syscall(SYS_close_range, static_cast<unsigned>(low), static_cast<unsigned>(high), 0u) == 0) return;
#endif
    int last = std::min(high, open_max - 1);
    for (int fd = low; fd <= last; ++fd) ::close(fd);
}

// setpgid, as internal::group_then_open_gate takes it.
int set_group(int pid, int pgid) {
    return ::setpgid(static_cast<pid_t>(pid), static_cast<pid_t>(pgid));
}

[[noreturn]] void child_fail(int report, int err) {
    ssize_t ignored = ::write(report, &err, sizeof err);
    (void)ignored;
    ::_exit(127);
}
#endif

}  // namespace

struct Process::DeferredReap {
    pid_t pid = 0;
    DeferredReap* next = nullptr;
    struct Worker;
    static Worker& worker();
};

struct Process::DeferredReap::Worker {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
    pthread_t thread{};
    bool started = false, stopping = false;
    DeferredReap* incoming = nullptr;

    // A held manager or record may end while a child is pending. Join only when the program image shuts down,
    // since the application can be loaded dynamically and the worker must finish before its code is unmapped.
    ~Worker() {
        ::pthread_mutex_lock(&mutex);
        stopping = true;
        ::pthread_cond_signal(&ready);
        ::pthread_mutex_unlock(&mutex);
        if (started) ::pthread_join(thread, nullptr);
        ::pthread_cond_destroy(&ready);
        ::pthread_mutex_destroy(&mutex);
    }

    int launch() {
        sigset_t all, previous;
        sigfillset(&all); // Darwin defines sigfillset as a macro.
        int err = ::pthread_sigmask(SIG_SETMASK, &all, &previous);
        if (err == 0) {
            err = ::pthread_create(&thread, nullptr, run, this);
            ::pthread_sigmask(SIG_SETMASK, &previous, nullptr);
        }
        return err;
    }

    int start() {
        ::pthread_mutex_lock(&mutex);
        const int err = started ? 0 : launch();
        started = err == 0;
        ::pthread_mutex_unlock(&mutex);
        return err;
    }

    void enqueue(DeferredReap* item) noexcept {
        ::pthread_mutex_lock(&mutex);
        item->next = incoming;
        incoming = item;
        ::pthread_cond_signal(&ready);
        ::pthread_mutex_unlock(&mutex);
    }

    static void* run(void* context) noexcept {
        auto& worker = *static_cast<Worker*>(context);
        DeferredReap* pending = nullptr;
        for (;;) {
            ::pthread_mutex_lock(&worker.mutex);
            while (!worker.stopping && pending == nullptr && worker.incoming == nullptr)
                ::pthread_cond_wait(&worker.ready, &worker.mutex);
            auto* batch = std::exchange(worker.incoming, nullptr);
            const bool stopping = worker.stopping;
            ::pthread_mutex_unlock(&worker.mutex);

            while (batch != nullptr) {
                auto* item = batch;
                batch = item->next;
                item->next = pending;
                pending = item;
            }
            // A child that remains alive cannot delay reaping another. The queue lock is free during the scan.
            auto** cursor = &pending;
            while (*cursor != nullptr) {
                auto* item = *cursor;
                int raw = 0;
                const pid_t result = ::waitpid(item->pid, &raw, WNOHANG);
                const bool finished = (result > 0 && (WIFEXITED(raw) || WIFSIGNALED(raw))) ||
                                      (result < 0 && errno == ECHILD);
                if (finished || stopping) {
                    *cursor = item->next;
                    delete item;
                } else {
                    cursor = &item->next;
                }
            }
            if (stopping) return nullptr;
            if (pending != nullptr) {
                const struct timespec pause{0, 10000000};
                ::nanosleep(&pause, nullptr);
            }
        }
    }
};

Process::DeferredReap::Worker& Process::DeferredReap::worker() {
    static Worker worker;
    return worker;
}

Status Process::spawn(const SpawnOptions& options, Process& out) {
    const std::string call = "spawn " + (options.argv.empty() ? std::string("(nothing)") : options.argv[0]); if (options.argv.empty()) return refuse(Code::invalid, 0, call + ": no program");
    if (options.argv[0].empty() || options.argv[0][0] != '/') {
        return refuse(Code::invalid, 0, call + ": the program is not an absolute path");
    }
    for (const auto& a : options.argv)
        if (has_nul(a)) return refuse(Code::invalid, 0, call + ": a NUL in an argument");
    for (const auto& e : options.environment)
        if (has_nul(e) || e.find('=') == std::string::npos) return refuse(Code::invalid, 0, call + ": an environment entry is not NAME=value");
    if (has_nul(options.directory)) return refuse(Code::invalid, 0, call + ": a NUL in the directory");
    // With SIGCHLD ignored or SA_NOCLDWAIT the OS reaps the child behind our back, and its id could name a stranger
    // while this Process still thinks it ours (CoreReap's precondition): refused.
    struct sigaction chld;
    if (::sigaction(SIGCHLD, nullptr, &chld) != 0) return from_errno(call + ": read SIGCHLD's disposition");
    if (chld.sa_handler == SIG_IGN || (chld.sa_flags & SA_NOCLDWAIT) != 0) {
        return refuse(Code::invalid, 0, call + ": SIGCHLD is ignored or SA_NOCLDWAIT is set (an ignored SIGCHLD is also inherited from "
                                             "whatever started this program), so the OS would reap the child for us");
    }
    int max_target = 2;
    for (std::size_t i = 0; i < options.handles.size(); ++i) {
        int target = options.handles[i].first;
        if (target < 0) return refuse(Code::invalid, 0, call + ": a negative descriptor number");
        if (options.handles[i].second < 0 || ::fcntl(static_cast<int>(options.handles[i].second), F_GETFD) < 0) {
            return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " is given no open descriptor");
        }
        for (std::size_t j = 0; j < i; ++j)
            if (options.handles[j].first == target) return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " given twice");
        max_target = std::max(max_target, target);
    }

    std::unique_ptr<DeferredReap> deferred_reap;
    if (options.defer_reap) {
        deferred_reap.reset(new (std::nothrow) DeferredReap);
        if (!deferred_reap) return refuse(Code::os, ENOMEM, call + ": reserve deferred reap");
        if (const int err = DeferredReap::worker().start(); err != 0)
            return refuse(code_for(err), err, call + ": start deferred reaper");
    }

    // Everything the child needs is made before it exists. Each handle the child gets is first copied above every
    // number the child gets, so no copy onto one number overwrites the source of another.
    std::vector<char*> argv, envp;
    for (const auto& a : options.argv) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    if (!options.inherit_environment) {
        for (const auto& e : options.environment) envp.push_back(const_cast<char*>(e.c_str()));
        envp.push_back(nullptr);
    }
    char** env = options.inherit_environment ? process_environment() : envp.data();
    std::vector<Handle> sources;
    for (const auto& h : options.handles) {
        int copy = ::fcntl(static_cast<int>(h.second), F_DUPFD_CLOEXEC, max_target + 1);
        if (copy < 0) return from_errno(call + ": copy descriptor " + std::to_string(h.first));
        sources.emplace_back(copy);
    }

    const bool has_limits =
        options.limits.max_memory_bytes > 0 || options.limits.max_processes > 0 || options.limits.max_open_files > 0;
#if defined(__APPLE__)
#if !TARGET_OS_OSX
    if (has_limits) return refuse(Code::invalid, 0, call + ": resource limits are not available on this OS");
    if (options.terminal) return refuse(Code::invalid, 0, call + ": a terminal is not available on this OS");
    const bool use_posix_spawn = true;
#else
    // posix_spawn cannot give a child a controlling terminal: a terminal child is forked.
    const bool use_posix_spawn = options.limits.max_processes == 0 && options.limits.max_open_files == 0 && !options.terminal;
#endif
    if (use_posix_spawn) {
        // posix_spawn with POSIX_SPAWN_CLOEXEC_DEFAULT: the child gets exactly the descriptors the file actions name.
        posix_spawn_file_actions_t actions;
        posix_spawnattr_t attributes;
        int rc = posix_spawn_file_actions_init(&actions);
        if (rc != 0) return refuse(code_for(rc), rc, call + ": posix_spawn_file_actions_init");
        rc = posix_spawnattr_init(&attributes);
        if (rc != 0) {
            posix_spawn_file_actions_destroy(&actions);
            return refuse(code_for(rc), rc, call + ": posix_spawnattr_init");
        }
        auto fail_spawn = [&](int err, const char* step) {
            posix_spawn_file_actions_destroy(&actions);
            posix_spawnattr_destroy(&attributes);
            return refuse(code_for(err), err, call + ": " + step);
        };
        for (std::size_t i = 0; i < sources.size(); ++i) {
            rc = posix_spawn_file_actions_adddup2(&actions, static_cast<int>(sources[i].get()), options.handles[i].first);
            if (rc != 0) return fail_spawn(rc, "posix_spawn_file_actions_adddup2");
        }
#if defined(CORE_SPAWN_ADDCHDIR)
        if (!options.directory.empty()) {
            rc = CORE_SPAWN_ADDCHDIR(&actions, options.directory.c_str());
            if (rc != 0) return fail_spawn(rc, "posix_spawn chdir");
        }
#else
        if (!options.directory.empty()) return fail_spawn(ENOTSUP, "a working directory for the child is not available on this OS");
#endif
        sigset_t none, all;
        sigemptyset(&none);
        sigfillset(&all);
        if ((rc = posix_spawnattr_setsigmask(&attributes, &none)) != 0) return fail_spawn(rc, "setsigmask");
        if ((rc = posix_spawnattr_setsigdefault(&attributes, &all)) != 0) return fail_spawn(rc, "setsigdefault");
        if ((rc = posix_spawnattr_setpgroup(&attributes, 0)) != 0) return fail_spawn(rc, "setpgroup");
        if ((rc = posix_spawnattr_setflags(&attributes, static_cast<short>(POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT |
                                                                          POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF))) != 0) {
            return fail_spawn(rc, "setflags");
        }
        pid_t pid = 0;
        int err = posix_spawn(&pid, argv[0], &actions, &attributes, argv.data(), env);
        posix_spawn_file_actions_destroy(&actions);
        posix_spawnattr_destroy(&attributes);
        if (err != 0) return refuse(code_for(err), err, call);
        out = Process();
        out.pid_ = pid;
        out.deferred_reap_ = deferred_reap.release();
        return Status{};
    }
#endif
#if !defined(__APPLE__) || TARGET_OS_OSX
    // Compute clamped rlimits before fork so the child calls only async-signal-safe setrlimit().
    struct ClampedLimit {
        bool set = false;
        struct rlimit rl{};
    };
    auto clamp_lim = [&](int res, std::uint64_t val, ClampedLimit& dst) -> Status {
        if (val == 0) return Status{};
        struct rlimit cur{};
        if (::getrlimit(res, &cur) != 0) return from_errno(call + ": getrlimit");
        rlim_t want = static_cast<rlim_t>(val);
        if (static_cast<std::uint64_t>(want) != val) want = cur.rlim_max;
        if (cur.rlim_max != RLIM_INFINITY && want > cur.rlim_max) want = cur.rlim_max;
        dst.set = true;
        dst.rl.rlim_cur = want;
        dst.rl.rlim_max = want;
        return Status{};
    };
    ClampedLimit lim_mem, lim_proc, lim_nofile; (void)has_limits; (void)lim_mem;
#if !defined(__APPLE__) && defined(RLIMIT_AS)
    if (Status ls = clamp_lim(RLIMIT_AS, options.limits.max_memory_bytes, lim_mem); !ls.ok()) return ls;
#endif
#ifdef RLIMIT_NPROC
    if (Status ls = clamp_lim(RLIMIT_NPROC, options.limits.max_processes, lim_proc); !ls.ok()) return ls;
#endif
#ifdef RLIMIT_NOFILE
    if (Status ls = clamp_lim(RLIMIT_NOFILE, options.limits.max_open_files, lim_nofile); !ls.ok()) return ls;
#endif
    // fork and exec. The child reports a failure before exec (or exec's own) over a close-on-exec pipe.
    int report[2];
#if defined(__APPLE__)
    if (::pipe(report) != 0) return from_errno(call + ": pipe");
    if (set_cloexec(report[0]) < 0) {
        const int err = errno;
        ::close(report[0]);
        ::close(report[1]);
        return refuse(code_for(err), err, call + ": close-on-exec");
    }
#else
    if (::pipe2(report, O_CLOEXEC) != 0) return from_errno(call + ": pipe");
#endif
    Handle report_read(report[0]);
    int report_fd = ::fcntl(report[1], F_DUPFD_CLOEXEC, max_target + 1);
    int pipe_err = errno;
    ::close(report[1]);
    if (report_fd < 0) return refuse(code_for(pipe_err), pipe_err, call + ": pipe");
    Handle report_write(report_fd);
    // The gate the child waits at before exec while the parent alone sets its group (internal.h). A terminal child
    // makes its own session, and so its own group, and needs none.
    int gate[2] = {-1, -1};
    if (!options.terminal) {
#if defined(__APPLE__)
        if (::pipe(gate) != 0) return from_errno(call + ": gate pipe");
        if (set_cloexec(gate[0]) < 0 || set_cloexec(gate[1]) < 0) {
            const int err = errno;
            ::close(gate[0]);
            ::close(gate[1]);
            return refuse(code_for(err), err, call + ": gate close-on-exec");
        }
#else
        if (::pipe2(gate, O_CLOEXEC) != 0) return from_errno(call + ": gate pipe");
#endif
    }
    Handle gate_read(gate[0]), gate_write(gate[1]);
    struct rlimit limit;
    int open_max = ::getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY &&
                           limit.rlim_cur < static_cast<rlim_t>(INT_MAX) ? static_cast<int>(limit.rlim_cur) : 65536;
    open_max = std::max(open_max, 4096);
#if defined(F_MAXFD)
    int max_fd = ::fcntl(0, F_MAXFD);
    if (max_fd >= open_max && max_fd < INT_MAX) open_max = max_fd + 1;
#endif
    std::vector<int> targets, froms;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        targets.push_back(options.handles[i].first);
        froms.push_back(static_cast<int>(sources[i].get()));
    }
    const char* directory = options.directory.empty() ? nullptr : options.directory.c_str();
    const bool terminal = options.terminal;

    int last_signal = NSIG - 1;
#if defined(SIGRTMAX)
    last_signal = std::max(last_signal, static_cast<int>(SIGRTMAX));
#endif
    sigset_t all, before;
    sigfillset(&all);
    int mask_err = ::pthread_sigmask(SIG_SETMASK, &all, &before);
    if (mask_err != 0) return refuse(Code::os, mask_err, call + ": block signals");
    pid_t pid = ::fork();
    if (pid < 0) {
        int fork_err = errno;
        ::pthread_sigmask(SIG_SETMASK, &before, nullptr);
        return refuse(code_for(fork_err), fork_err, call + ": fork");
    }
    if (pid == 0) {
        if (!terminal) {
            // Wait, before anything else, for the parent to set this child's group; a shut gate ends it here.
            ::close(gate[1]);
            const bool go = internal::wait_for_gate(gate[0]);
            ::close(gate[0]);
            if (!go) ::_exit(127);
        } else if (::setsid() < 0) {
            child_fail(report_fd, errno);
        }
        for (std::size_t i = 0; i < targets.size(); ++i) while (::dup2(froms[i], targets[i]) < 0) if (errno != EINTR) child_fail(report_fd, errno);
        if (terminal && ::ioctl(0, TIOCSCTTY, 0) != 0) child_fail(report_fd, errno);
        for (int fd = 0; fd <= max_target; ++fd) if (std::find(targets.begin(), targets.end(), fd) == targets.end()) ::close(fd);
        close_span(max_target + 1, report_fd - 1, open_max); close_span(report_fd + 1, INT_MAX, open_max);
        if (directory != nullptr && ::chdir(directory) != 0) child_fail(report_fd, errno);
#if !defined(__APPLE__) && defined(RLIMIT_AS)
        if (lim_mem.set && ::setrlimit(RLIMIT_AS, &lim_mem.rl) != 0) child_fail(report_fd, errno);
#endif
#ifdef RLIMIT_NPROC
        if (lim_proc.set && ::setrlimit(RLIMIT_NPROC, &lim_proc.rl) != 0) child_fail(report_fd, errno);
#endif
#ifdef RLIMIT_NOFILE
        if (lim_nofile.set && ::setrlimit(RLIMIT_NOFILE, &lim_nofile.rl) != 0) child_fail(report_fd, errno);
#endif
        struct sigaction defaults{}; defaults.sa_handler = SIG_DFL; sigemptyset(&defaults.sa_mask);
        for (int sig = 1; sig <= last_signal; ++sig) ::sigaction(sig, &defaults, nullptr);
        sigset_t none; sigemptyset(&none); ::sigprocmask(SIG_SETMASK, &none, nullptr);
        ::execve(argv[0], argv.data(), env);
        child_fail(report_fd, errno);
    }
    // The parent alone sets the child's group, while the child waits at the gate with every signal still blocked (so
    // it holds the gate's reading end until it reads: only SIGKILL ends it sooner). This is before the mask is put
    // back. A terminal child made its own session, and so its own group.
    int group_err = 0;
    if (!terminal) {
        gate_read.reset();
        group_err = internal::group_then_open_gate(static_cast<int>(pid), set_group, static_cast<int>(gate_write.get()));
        gate_write.reset();
        // A refused child is ended now, not left at its gate: another thread's child forked meanwhile may hold this
        // gate's write end until its own exec, and two such spawns would each wait on the other's child below.
        if (group_err != 0) (void)::kill(pid, SIGKILL);
    }
    ::pthread_sigmask(SIG_SETMASK, &before, nullptr);
    report_write.reset();
    int child_err = 0; ssize_t n;
    while ((n = ::read(static_cast<int>(report_read.get()), &child_err, sizeof child_err)) < 0 && errno == EINTR) {}
    if (group_err != 0) {
        int raw; while (::waitpid(pid, &raw, 0) < 0 && errno == EINTR) {}
        return refuse(code_for(group_err), group_err, call + ": setpgid");
    }
    if (n > 0) { int raw; while (::waitpid(pid, &raw, 0) < 0 && errno == EINTR) {} return refuse(code_for(child_err), child_err, call); }
    out = Process();
    out.pid_ = pid;
    out.deferred_reap_ = deferred_reap.release();
    return Status{};
#else
    return refuse(Code::invalid, 0, call);
#endif
}

Process::Process(Process&& other) noexcept
    : pid_(std::exchange(other.pid_, 0)), reaped_(other.reaped_), deferred_reap_(std::exchange(other.deferred_reap_, nullptr)) {}

Process& Process::operator=(Process&& other) noexcept {
    if (this != &other) {
        drop();
        pid_ = std::exchange(other.pid_, 0);
        reaped_ = other.reaped_;
        deferred_reap_ = std::exchange(other.deferred_reap_, nullptr);
    }
    return *this;
}
Process::~Process() { drop(); }
void Process::abandon_unreaped() noexcept {
    if (running()) {
        assert(deferred_reap_ != nullptr);
        if (deferred_reap_ == nullptr) return;
        auto* job = std::exchange(deferred_reap_, nullptr);
        job->pid = static_cast<pid_t>(std::exchange(pid_, 0));
        DeferredReap::worker().enqueue(job);
    } else {
        delete std::exchange(deferred_reap_, nullptr);
        pid_ = 0;
        reaped_ = false;
    }
}
void Process::drop() {
    if (running()) {
        (void)kill_group();
        ExitStatus ignored{}; bool ended = false; const struct timespec ts{0, 1000000};
        for (int i = 0; i < 300 && running(); ++i) { if (!poll(ended, ignored).ok() || ended) break; ::nanosleep(&ts, nullptr); }
        if (running() && deferred_reap_ != nullptr) abandon_unreaped();
    }
    delete std::exchange(deferred_reap_, nullptr);
    pid_ = 0; reaped_ = false;
}
Status Process::soft_terminate() {
    if (!running()) return refuse(Code::closed, 0, "soft_terminate " + std::to_string(pid_) + ": not ours");
    (void)::kill(-static_cast<pid_t>(pid_), SIGTERM);
    if (::kill(static_cast<pid_t>(pid_), SIGTERM) != 0 && errno != ESRCH) return from_errno("soft_terminate " + std::to_string(pid_));
    return Status{};
}

Status Process::poll(bool& ended, ExitStatus& status) {
    ended = false;
    if (!running()) return refuse(Code::closed, 0, "poll process " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    int raw = 0; pid_t r;
    while ((r = ::waitpid(static_cast<pid_t>(pid_), &raw, WNOHANG)) < 0 && errno == EINTR) {}
    if (r < 0) {
        const int err = errno;
        if (err == ECHILD) {
            // Another waiter took the child. This PID is no longer safe to signal or enqueue.
            reaped_ = true;
            delete std::exchange(deferred_reap_, nullptr);
        }
        return refuse(code_for(err), err, "poll process " + std::to_string(pid_));
    }
    if (r == 0) return Status{};
    delete std::exchange(deferred_reap_, nullptr);
    reaped_ = ended = true; status = decode(raw); return Status{};
}

Status Process::wait(ExitStatus& status) {
    if (!running()) return refuse(Code::closed, 0, "wait process " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    int raw = 0; pid_t r;
    while ((r = ::waitpid(static_cast<pid_t>(pid_), &raw, 0)) < 0 && errno == EINTR) {}
    if (r < 0) {
        const int err = errno;
        if (err == ECHILD) {
            reaped_ = true;
            delete std::exchange(deferred_reap_, nullptr);
        }
        return refuse(code_for(err), err, "wait process " + std::to_string(pid_));
    }
    delete std::exchange(deferred_reap_, nullptr);
    reaped_ = true; status = decode(raw); return Status{};
}

Status Process::kill_group() {
    if (!running()) return refuse(Code::closed, 0, "kill group " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    if (::kill(static_cast<pid_t>(pid_), SIGKILL) != 0 && errno != ESRCH) return from_errno("kill process " + std::to_string(pid_));
#if defined(__APPLE__)
    const struct timespec pause = {0, 100000};
    for (int attempt = 0; attempt < 2000; ++attempt) {
        if (::kill(-static_cast<pid_t>(pid_), SIGKILL) == 0) { ::nanosleep(&pause, nullptr); continue; }
        int err = errno;
        if (err == ESRCH) return Status{};
        if (err != EPERM) return refuse(code_for(err), err, "kill group " + std::to_string(pid_));
        siginfo_t si = {};
        const int result = ::waitid(P_PID, static_cast<id_t>(pid_), &si, WEXITED | WNOHANG | WNOWAIT);
        if (result < 0 && errno == ECHILD) {
            reaped_ = true;
            delete std::exchange(deferred_reap_, nullptr);
            return refuse(Code::os, ECHILD, "kill group " + std::to_string(pid_));
        }
        if (result == 0 && si.si_pid == static_cast<pid_t>(pid_)) {
            if (::kill(-static_cast<pid_t>(pid_), SIGKILL) == 0) { ::nanosleep(&pause, nullptr); continue; }
            if (errno == ESRCH || errno == EPERM) return Status{};
            return from_errno("kill group " + std::to_string(pid_));
        }
        ::nanosleep(&pause, nullptr);
    }
    return refuse(Code::os, ETIMEDOUT, "kill group " + std::to_string(pid_) + ": group members remained alive");
#else
    if (::kill(-static_cast<pid_t>(pid_), SIGKILL) != 0 && errno != ESRCH) return from_errno("kill group " + std::to_string(pid_));
    ::kill(-static_cast<pid_t>(pid_), SIGKILL);
    return Status{};
#endif
}

Status self_path(std::string& out) {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(&path[0], &size) != 0) return refuse(Code::os, 0, "self_path: _NSGetExecutablePath");
    path.resize(std::strlen(path.c_str()));
    char resolved[PATH_MAX];
    if (::realpath(path.c_str(), resolved) == nullptr) return from_errno("self_path: realpath " + path);
    out = resolved;
    return Status{};
#elif defined(__FreeBSD__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    char path[PATH_MAX];
    std::size_t size = sizeof path;
    if (::sysctl(mib, 4, path, &size, nullptr, 0) != 0) return from_errno("self_path: sysctl");
    out = path;
    return Status{};
#else
    char path[PATH_MAX];
    ssize_t n = ::readlink("/proc/self/exe", path, sizeof path);
    if (n < 0) return from_errno("self_path: readlink /proc/self/exe");
    if (static_cast<std::size_t>(n) >= sizeof path) return refuse(Code::too_long, 0, "self_path: executable path truncated");
    std::string exe(path, static_cast<std::size_t>(n));
    static const std::string kDeleted = " (deleted)";
    if (exe.size() > kDeleted.size() && exe.compare(exe.size() - kDeleted.size(), kDeleted.size(), kDeleted) == 0) {
        return refuse(Code::not_found, 0, "self_path: executable was unlinked (" + exe + ")");
    }
    out = std::move(exe); return Status{};
#endif
}

native_handle standard_handle(int which) {
    return which >= 0 && which <= 2 && ::fcntl(which, F_GETFD) != -1 ? which : invalid_handle;
}

bool is_lifeline_handle(native_handle h) {
    struct stat st{};
    return h >= 0 && ::fstat(static_cast<int>(h), &st) == 0 && (S_ISSOCK(st.st_mode) || S_ISFIFO(st.st_mode));
}

bool environment_value(const std::string& name, std::string& value) {
    value.clear();
    if (name.empty() || has_nul(name) || name.find('=') != std::string::npos) return false;
    char** env = process_environment();
    if (env == nullptr) return false;
    const std::size_t n = name.size();
    for (char** p = env; *p != nullptr; ++p) {
        if (std::strncmp(*p, name.c_str(), n) == 0 && (*p)[n] == '=') { value = *p + n + 1; return true; }
    }
    return false;
}

std::vector<std::string> environment_entries() {
    std::vector<std::string> out;
    char** env = process_environment();
    if (env == nullptr) return out;
    for (char** p = env; *p != nullptr; ++p) {
        const char* eq = std::strchr(*p, '=');
        if (eq != nullptr && eq != *p) out.emplace_back(*p);
    }
    return out;
}

std::int64_t process_group_id() { return static_cast<std::int64_t>(::getpgrp()); }

// ---- Local connections ----

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int send_flags = MSG_NOSIGNAL;
#else
constexpr int send_flags = 0;
#endif

// A socket, close-on-exec, and on Apple one that never raises SIGPIPE (there is no MSG_NOSIGNAL there).
int make_socket(int type) {
#if defined(SOCK_CLOEXEC)
    int fd = ::socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
#else
    int fd = ::socket(AF_UNIX, type, 0);
    if (fd >= 0 && set_cloexec(fd) < 0) {
        const int err = errno;
        ::close(fd);
        errno = err;
        return -1;
    }
#endif
#if defined(SO_NOSIGPIPE)
    if (fd >= 0) { int one = 1; ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#endif
    return fd;
}

Status address(const std::string& call, const std::string& name, sockaddr_un& out) {
    if (name.empty() || has_nul(name)) return refuse(Code::invalid, 0, call + ": not a socket path");
    std::memset(&out, 0, sizeof out);
    if (name.size() >= sizeof out.sun_path) {
        return refuse(Code::too_long, 0,
                      call + ": path is " + std::to_string(name.size()) + " bytes, longer than the " +
                          std::to_string(sizeof out.sun_path - 1) + " bytes a socket path can hold");
    }
    out.sun_family = AF_UNIX;
    std::memcpy(out.sun_path, name.data(), name.size());
    return Status{};
}

}  // namespace

// The listener holds a Lock on `<name>.lock` for as long as it listens (the file stays, as every Lock's does). Holding
// it, any socket at the path was left by a listener that died, and is replaced; without it, two listeners deciding at
// once whether a socket is dead could each unlink the other's.
Status Listener::listen(const std::string& name, Listener& out) {
    const std::string call = "listen " + name;
    sockaddr_un addr;
    Status s = address(call, name, addr); if (!s.ok()) return s;
    Lock lock;
    s = Lock::try_acquire(name + ".lock", lock);
    if (s.code == Code::busy) return refuse(Code::busy, 0, call + ": a live listener has it (" + s.what + ")");
    if (!s.ok()) { s.what = call + ": " + s.what; return s; }
    Handle socket(make_socket(SOCK_STREAM));
    if (!socket.valid()) return from_errno(call + ": socket");
    int fd = static_cast<int>(socket.get());
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        if (errno != EADDRINUSE) return from_errno(call + ": bind");
        // Something is at the path: with the lock ours, a socket there is a dead listener's (replaced); a file that is
        // not a socket is refused (not ours to remove).
        struct stat st;
        if (::lstat(name.c_str(), &st) != 0) return from_errno(call + ": lstat");
        if (!S_ISSOCK(st.st_mode)) return refuse(Code::exists, 0, call + ": a file that is not a socket is there");
        if (::unlink(name.c_str()) != 0) return from_errno(call + ": unlink the dead listener's socket");
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) return from_errno(call + ": bind");
    }
    if (::chmod(name.c_str(), 0600) != 0 || ::listen(fd, 64) != 0) {
        Status r = from_errno(call + ": chmod and listen");
        ::unlink(name.c_str());
        return r;
    }
    out.close();
    out.handle_ = std::move(socket);
    out.name_ = name;
    out.lock_ = std::move(lock);
    return Status{};
}

Status Listener::accept(Handle& out) {
    if (!handle_.valid()) return refuse(Code::closed, 0, "accept: not listening");
    int fd;
    for (;;) {
#if defined(__linux__) || defined(__FreeBSD__)
        fd = ::accept4(static_cast<int>(handle_.get()), nullptr, nullptr, SOCK_CLOEXEC);
#else
        fd = ::accept(static_cast<int>(handle_.get()), nullptr, nullptr);
#endif
        if (fd >= 0 || errno != EINTR) break;
    }
    if (fd < 0) return from_errno("accept " + name_);
    Handle accepted(fd);
#if !defined(__linux__) && !defined(__FreeBSD__)
    if (set_cloexec(fd) < 0) return from_errno("accept " + name_ + ": close-on-exec");
#endif
    // The socket's mode keeps other users out; its peer is asked all the same, as v1.0.80's server asked.
    uid_t peer = 0;
#if defined(__linux__)
    struct ucred who {};
    socklen_t size = sizeof who;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) != 0) return from_errno("accept " + name_ + ": peer");
    peer = who.uid;
#else
    gid_t group = 0;
    if (::getpeereid(fd, &peer, &group) != 0) return from_errno("accept " + name_ + ": peer");
#endif
    if (peer != ::geteuid()) return refuse(Code::exists, 0, "accept " + name_ + ": a caller of another user");
#if defined(SO_NOSIGPIPE)
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    out = std::move(accepted);
    return Status{};
}

Status Listener::accept_ready(Handle& out, bool& got) {
    got = false;
    if (!handle_.valid()) {
        return refuse(Code::closed, 0, "accept: not listening");
    }
    struct pollfd p {};
    p.fd = static_cast<int>(handle_.get());
    p.events = POLLIN;
    int n;
    while ((n = ::poll(&p, 1, 0)) < 0 && errno == EINTR) {
    }
    if (n < 0) {
        return from_errno("accept " + name_);
    }
    if (n == 0 || (p.revents & POLLIN) == 0) {
        return Status{};
    }
    if (Status s = accept(out); !s.ok()) {
        if (s.code == Code::exists) return Status{};    // another user's: sent away, and nobody has come
        return s;
    }
    got = true;
    return Status{};
}

void Listener::close() {
    if (handle_.valid()) {
        handle_.reset();
        ::unlink(name_.c_str());  // under the lock still: released after
    }
    lock_.release();
    name_.clear();
}

Status connect_local_timeout(const std::string& name, int timeout_ms, Handle& out) {
    const std::string call = "connect " + name;
    sockaddr_un addr;
    if (Status s = address(call, name, addr); !s.ok()) return s;
    Handle socket(make_socket(SOCK_STREAM));
    if (!socket.valid()) return from_errno(call + ": socket");
    const int fd = static_cast<int>(socket.get());
    if (timeout_ms < 0) {
        int r;
        while ((r = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr)) != 0 && errno == EINTR) {
        }
        if (r != 0) {
            int err = errno;
            if (err == ECONNREFUSED || err == ENOENT) {
                return refuse(Code::not_found, err, call + ": nobody listens there");
            }
            return refuse(code_for(err), err, call);
        }
        out = std::move(socket);
        return Status{};
    }
    const int limit_ms = timeout_ms;
    const int orig_flags = ::fcntl(fd, F_GETFL, 0);
    if (orig_flags >= 0) (void)::fcntl(fd, F_SETFL, orig_flags | O_NONBLOCK);
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        int r = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr);
        if (r == 0) {
            if (orig_flags >= 0) (void)::fcntl(fd, F_SETFL, orig_flags);
            out = std::move(socket);
            return Status{};
        }
        int err = errno;
        if (err == EINTR) continue;
        if (err == ECONNREFUSED || err == ENOENT) {
            return refuse(Code::not_found, err, call + ": nobody listens there");
        }
        if (err != EINPROGRESS && err != EAGAIN && err != EWOULDBLOCK) {
            return refuse(code_for(err), err, call);
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        if (limit_ms == 0 || elapsed >= limit_ms) {
            return limit_ms == 0 ? Status{Code::busy, EAGAIN, "busy"}
                                 : refuse(Code::busy, EAGAIN, call + ": timed out");
        }
        const int rem = static_cast<int>(std::max<std::int64_t>(1, limit_ms - elapsed));
        if (err == EINPROGRESS) {
            struct pollfd pfd{fd, POLLOUT, 0};
            int pr = ::poll(&pfd, 1, rem);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return from_errno(call + ": poll");
            }
            if (pr == 0) return refuse(Code::busy, EAGAIN, call + ": timed out");
            int so_err = 0;
            socklen_t slen = sizeof so_err;
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) return from_errno(call + ": getsockopt");
            if (so_err == 0) {
                if (orig_flags >= 0) (void)::fcntl(fd, F_SETFL, orig_flags);
                out = std::move(socket);
                return Status{};
            }
            if (so_err == ECONNREFUSED || so_err == ENOENT) {
                return refuse(Code::not_found, so_err, call + ": nobody listens there");
            }
            if (so_err != EAGAIN && so_err != EWOULDBLOCK && so_err != EINPROGRESS) {
                return refuse(code_for(so_err), so_err, call);
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min(rem, 5)));
        }
    }
}

Status connect_local(const std::string& name, Handle& out) {
    return connect_local_timeout(name, -1, out);
}

Status local_pair(Handle& a, Handle& b) {
    int fds[2];
#if defined(SOCK_CLOEXEC)
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) return from_errno("local_pair: socketpair");
#else
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return from_errno("local_pair: socketpair");
#endif
    Handle first(fds[0]);
    Handle second(fds[1]);
#if !defined(SOCK_CLOEXEC)
    if (set_cloexec(fds[0]) < 0 || set_cloexec(fds[1]) < 0) {
        return from_errno("local_pair: close-on-exec");
    }
#endif
#if defined(SO_NOSIGPIPE)
    int one = 1;
    ::setsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    ::setsockopt(fds[1], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    // Room for a few frames of what passes: macOS gives 8 KiB, and a sender that does not wait would get no more than that
    // through in each turn of its loop. The system may give less.
    const int room = 1024 * 1024;
    for (const int fd : fds) {
        (void)::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &room, sizeof room);    // macOS: poll says there is room by this one too
    }
    a = std::move(first);
    b = std::move(second);
    return Status{};
}

namespace {
Status recv_with_cmsg(const char* op, int fd, void* data, std::size_t capacity, std::size_t& got,
                      Handle* first_handle, std::size_t& handle_count, bool& truncated, int extra_flags = 0) {
    got = 0; handle_count = 0; truncated = false;
    if (first_handle) first_handle->reset();
    iovec io{data, capacity};
    union { cmsghdr align; char bytes[CMSG_SPACE(sizeof(int) * 512)]; } control{};
    msghdr message{};
    message.msg_iov = &io; message.msg_iovlen = 1;
    message.msg_control = control.bytes;
#if defined(MSG_CMSG_CLOEXEC)
    const int flags = MSG_CMSG_CLOEXEC | extra_flags;
#else
    const int flags = extra_flags;
#endif
    for (;;) {
        std::memset(control.bytes, 0, sizeof(cmsghdr));
        message.msg_controllen = sizeof control.bytes; message.msg_flags = 0;
        ssize_t n = ::recvmsg(fd, &message, flags);
        if (n < 0 && errno == ENOTSOCK) {
            while ((n = ::read(fd, data, capacity)) < 0 && errno == EINTR) {}
            if (n < 0) {
                if ((extra_flags & MSG_DONTWAIT) != 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    return Status{Code::busy, errno, "busy"};
                }
                return errno == ECONNRESET ? Status{} : from_errno(op);
            }
            got = static_cast<std::size_t>(n); return Status{};
        }
        if (n >= 0) { got = static_cast<std::size_t>(n); break; }
        if (errno == ECONNRESET) return Status{};
        if ((extra_flags & MSG_DONTWAIT) != 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return Status{Code::busy, errno, "busy"};
        if (errno != EINTR) return from_errno(op);
    }
    truncated = (message.msg_flags & MSG_CTRUNC) != 0;
    const auto* ctrl_begin = reinterpret_cast<const unsigned char*>(message.msg_control);
    const auto* ctrl_end = ctrl_begin + static_cast<std::size_t>(message.msg_controllen);
    for (cmsghdr* h = CMSG_FIRSTHDR(&message); h != nullptr; h = CMSG_NXTHDR(&message, h)) {
        const auto* hdr_ptr = reinterpret_cast<const unsigned char*>(h);
        if (hdr_ptr < ctrl_begin || static_cast<std::size_t>(ctrl_end - hdr_ptr) < CMSG_LEN(0)) { truncated = true; break; }
        const bool overflows_buf = h->cmsg_len > static_cast<std::size_t>(ctrl_end - hdr_ptr);
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) {
            const auto* data_ptr = CMSG_DATA(h);
            if (h->cmsg_len < CMSG_LEN(0) || data_ptr > ctrl_end) { truncated = true; break; }
            const std::size_t avail = static_cast<std::size_t>(ctrl_end - data_ptr);
            const std::size_t claimed = static_cast<std::size_t>(h->cmsg_len) - CMSG_LEN(0);
            if (claimed > avail) truncated = true;
            for (std::size_t i = 0; i < std::min(avail, claimed) / sizeof(int); ++i) {
                int rfd = -1; std::memcpy(&rfd, data_ptr + i * sizeof(int), sizeof rfd);
                if (rfd >= 0) {
                    if (handle_count == 0 && first_handle != nullptr) first_handle->reset(rfd);
                    else Handle extra(rfd);
                    ++handle_count;
                }
            }
        }
        if (overflows_buf) { truncated = true; break; }
    }
#if !defined(MSG_CMSG_CLOEXEC)
    // Every other descriptor has been closed, including on malformed messages.
    if (first_handle != nullptr && first_handle->valid() &&
        set_cloexec(static_cast<int>(first_handle->get())) < 0) {
        Status s = from_errno(std::string(op) + ": close-on-exec");
        first_handle->reset();
        got = 0;
        return s;
    }
#endif
    return Status{};
}

void ensure_nosigpipe(int fd) {
#if defined(SO_NOSIGPIPE)
    int one = 1; ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)fd;
#endif
}
ssize_t write_no_sigpipe(int fd, const void* buf, std::size_t len) {
    struct sigaction act {};
    if (::sigaction(SIGPIPE, nullptr, &act) == 0 && act.sa_handler != SIG_DFL) return ::write(fd, buf, len);
    sigset_t pipe_set, old_mask, pending_before, pending_after;
    sigemptyset(&pipe_set); sigaddset(&pipe_set, SIGPIPE); ::sigpending(&pending_before);
    if (::pthread_sigmask(SIG_BLOCK, &pipe_set, &old_mask) != 0) return ::write(fd, buf, len);
    ssize_t n = ::write(fd, buf, len); int err = errno;
    if (n < 0 && err == EPIPE && !sigismember(&old_mask, SIGPIPE) && !sigismember(&pending_before, SIGPIPE) &&
        ::sigpending(&pending_after) == 0 && sigismember(&pending_after, SIGPIPE)) {
#if defined(__linux__) || defined(__FreeBSD__)
        const struct timespec zero = {0, 0};
        while (::sigtimedwait(&pipe_set, nullptr, &zero) < 0 && errno == EINTR) {}
#else
        int sig = 0; ::sigwait(&pipe_set, &sig);
#endif
    }
    ::pthread_sigmask(SIG_SETMASK, &old_mask, nullptr); errno = err; return n;
}
}  // namespace

Status write_all(const Handle& connection, const void* data, std::size_t size) {
    if (!connection.valid()) return refuse(Code::closed, 0, "write: closed");
    if (size > 0 && data == nullptr) return refuse(Code::invalid, 0, "write: null data");
    const int fd = static_cast<int>(connection.get());
    ensure_nosigpipe(fd);
    const char* bytes = static_cast<const char*>(data);
    std::size_t done = 0;
    while (done < size) {
        const std::size_t chunk = std::min<std::size_t>(size - done, 1u << 30);
        ssize_t n = ::send(fd, bytes + done, chunk, send_flags);
        if (n < 0 && errno == ENOTSOCK) n = write_no_sigpipe(fd, bytes + done, chunk);
        if (n < 0) { if (errno == EINTR) continue; return from_errno("write"); }
        if (n == 0) return refuse(Code::closed, 0, "write: zero bytes written");
        done += static_cast<std::size_t>(n);
    }
    return Status{};
}

Status read_some(const Handle& connection, void* data, std::size_t capacity, std::size_t& got) {
    got = 0;
    if (!connection.valid()) return refuse(Code::closed, 0, "read: closed");
    if (capacity == 0 || data == nullptr) return refuse(Code::invalid, 0, "read: invalid buffer");
    const std::size_t cap = std::min<std::size_t>(capacity, 1u << 30);
    std::size_t unexpected = 0;
    bool truncated = false;
    Status s = recv_with_cmsg("read", static_cast<int>(connection.get()), data, cap, got, nullptr, unexpected, truncated); if (!s.ok()) return s;
    if (unexpected > 0 || truncated) { got = 0; return refuse(Code::invalid, 0, "read: unexpected ancillary descriptors (closed)"); }
    return Status{};
}

static Status poll_fd_ready(int fd, short events, std::chrono::steady_clock::time_point start, int timeout_ms,
                            const char* op, short& revents, std::int64_t& elapsed) {
    for (;;) {
        elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        const int rem = timeout_ms == 0 ? 0 : static_cast<int>(std::max<std::int64_t>(0, timeout_ms - elapsed));
        struct pollfd pfd{fd, events, 0};
        int pr = ::poll(&pfd, 1, rem);
        if (pr < 0) { if (errno == EINTR) continue; return from_errno(std::string(op) + ": poll"); }
        if (pr == 0) return timeout_ms == 0 ? Status{Code::busy, EAGAIN, "busy"} : refuse(Code::busy, EAGAIN, std::string(op) + ": timed out");
        revents = pfd.revents;
        return Status{};
    }
}

// How much one write may take, just after poll said that the connection can be written, and never wait.
// macOS does not heed MSG_DONTWAIT in send() (its manual has no such flag; core/tests/write_wait_test.cpp measures it). A
// socket is writable there once SO_SNDLOWAT bytes fit, so no more than that is written at a time. The system's own value is
// kept: poll goes by the reading end's buffer too, and with a mark above that it would never say writable. O_NONBLOCK would
// do too, but it belongs to the open socket: a thread that reads from this end, or another holder of it, would find it changed.
// What is no socket is no matter here: send() refuses it at once, and write_all_timeout has its own way for a pipe.
static std::size_t fits_now(int fd, std::size_t most) {
#if defined(__APPLE__)
    int low = 0;
    socklen_t size = sizeof low;
    if (::getsockopt(fd, SOL_SOCKET, SO_SNDLOWAT, &low, &size) != 0) return errno == ENOTSOCK ? most : 1;
    if (low < 1) low = 1;
    return std::min(most, static_cast<std::size_t>(low));
#else
    (void)fd;
    return most;
#endif
}

// Whether a write of fits_now() bytes may be tried at this moment. Elsewhere than on macOS the write itself says so, by the
// flag; Linux's poll would say no while three quarters of the room are still there.
static bool writable_now(int fd) {
#if defined(__APPLE__)
    struct pollfd p{fd, POLLOUT, 0};
    int n;
    while ((n = ::poll(&p, 1, 0)) < 0 && errno == EINTR) {}
    return n > 0;       // an error or a hangup too: the write then says which
#else
    (void)fd;
    return true;
#endif
}

Status write_all_timeout(const Handle& connection, const void* data, std::size_t size, int timeout_ms) {
    if (!connection.valid()) return refuse(Code::os, EBADF, "write: invalid handle");
    if (size > 0 && data == nullptr) return refuse(Code::invalid, 0, "write: null data");
    if (timeout_ms < 0) return write_all(connection, data, size);
    const int fd = static_cast<int>(connection.get());
    ensure_nosigpipe(fd);
    const char* bytes = static_cast<const char*>(data);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t done = 0; done < size;) {
        short rev = 0; std::int64_t elapsed = 0;
        if (Status ps = poll_fd_ready(fd, POLLOUT, start, timeout_ms, "write", rev, elapsed); !ps.ok()) return ps;
        if ((rev & (POLLERR | POLLNVAL)) != 0 && (rev & POLLOUT) == 0) return refuse(Code::closed, EPIPE, "write: connection error");
        const std::size_t chunk = fits_now(fd, std::min<std::size_t>(size - done, 4096u));
        ssize_t n = ::send(fd, bytes + done, chunk, send_flags | MSG_DONTWAIT);
        int err = n < 0 ? errno : 0;
        if (n < 0 && err == ENOTSOCK) {
            const int fl = ::fcntl(fd, F_GETFL, 0);
            if (fl >= 0 && (fl & O_NONBLOCK) == 0) (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            n = write_no_sigpipe(fd, bytes + done, chunk);
            err = n < 0 ? errno : 0;
            if (fl >= 0 && (fl & O_NONBLOCK) == 0) (void)::fcntl(fd, F_SETFL, fl);
        }
        if (n < 0) {
            if (err == EINTR) continue;
            if (err == EAGAIN || err == EWOULDBLOCK) {
                if (timeout_ms == 0) return Status{Code::busy, err, "busy"};
                if (elapsed >= timeout_ms) return refuse(Code::busy, err, "write: timed out");
                continue;
            }
            return refuse(code_for(err), err, "write");
        }
        if (n == 0) return refuse(Code::closed, 0, "write: zero progress");
        done += static_cast<std::size_t>(n);
    }
    return Status{};
}

Status write_some_now(const Handle& connection, const void* data, std::size_t size, std::size_t& wrote) {
    wrote = 0;
    const char* bytes = static_cast<const char*>(data);
    while (wrote < size) {
        // A write of one piece is taken whole or in part, never waited for: the piece after says which it was.
        const int fd = static_cast<int>(connection.get());
        if (!connection.valid()) return refuse(Code::os, EBADF, "write: invalid handle");
        ensure_nosigpipe(fd);
        if (!writable_now(fd)) return wrote > 0 ? Status{} : Status{Code::busy, EAGAIN, "busy"};
        const std::size_t piece = fits_now(fd, std::min<std::size_t>(size - wrote, 64u * 1024u));
        const ssize_t n = ::send(fd, bytes + wrote, piece, send_flags | MSG_DONTWAIT);
        if (n > 0) { wrote += static_cast<std::size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS)) return wrote > 0 ? Status{} : Status{Code::busy, EAGAIN, "busy"};
        return n < 0 ? from_errno("write") : refuse(Code::closed, 0, "write: zero progress");
    }
    return Status{};
}

void wait_ready(const Handle& connection, bool or_written, int timeout_ms) {
    struct pollfd p{static_cast<int>(connection.get()), static_cast<short>(or_written ? POLLIN | POLLOUT : POLLIN), 0};
    (void)::poll(&p, 1, timeout_ms);
}

Status read_some_timeout(const Handle& connection, void* data, std::size_t capacity, int timeout_ms, std::size_t& got) {
    if (timeout_ms < 0) return read_some(connection, data, capacity, got);
    got = 0;
    if (!connection.valid()) return refuse(Code::closed, 0, "read: closed");
    if (capacity == 0 || data == nullptr) return refuse(Code::invalid, 0, "read: invalid buffer");
    const std::size_t cap = std::min<std::size_t>(capacity, 1u << 30);
    const int fd = static_cast<int>(connection.get());
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        short rev = 0; std::int64_t elapsed = 0;
        if (Status ps = poll_fd_ready(fd, POLLIN, start, timeout_ms, "read", rev, elapsed); !ps.ok()) return ps;
        std::size_t unexpected = 0; bool truncated = false;
        Status s = recv_with_cmsg("read", fd, data, cap, got, nullptr, unexpected, truncated, MSG_DONTWAIT);
        if (s.code == Code::busy) {
            if (timeout_ms == 0) return Status{Code::busy, s.os_error, "busy"};
            if (elapsed >= timeout_ms) return refuse(Code::busy, s.os_error, "read: timed out");
            continue;
        }
        if (!s.ok()) return s;
        if (unexpected > 0 || truncated) { got = 0; return refuse(Code::invalid, 0, "read: unexpected ancillary descriptors (closed)"); }
        return Status{};
    }
}

// One byte of data carries one descriptor in an SCM_RIGHTS message.
Status send_handle(const Handle& connection, native_handle handle) { return send_handle_timeout(connection, handle, -1); }

Status send_handle_timeout(const Handle& connection, native_handle handle, int timeout_ms) {
    if (!connection.valid()) return refuse(Code::closed, 0, "send_handle: closed");
    if (handle < 0 || handle > INT_MAX || ::fcntl(static_cast<int>(handle), F_GETFD) < 0) return refuse(Code::invalid, 0, "send_handle: not an open descriptor");
    char byte = 'H'; iovec io{&byte, 1};
    union { cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } control{};
    msghdr message{}; message.msg_iov = &io; message.msg_iovlen = 1;
    message.msg_control = control.bytes; message.msg_controllen = sizeof control.bytes;
    cmsghdr* header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET; header->cmsg_type = SCM_RIGHTS; header->cmsg_len = CMSG_LEN(sizeof(int));
    int fd = static_cast<int>(handle); std::memcpy(CMSG_DATA(header), &fd, sizeof fd);
    ensure_nosigpipe(static_cast<int>(connection.get()));
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        ssize_t n = -1;
        // One byte and a descriptor are less than SO_SNDLOWAT: where poll says there is room, they fit.
        if (timeout_ms < 0 || writable_now(static_cast<int>(connection.get()))) {
            n = ::sendmsg(static_cast<int>(connection.get()), &message, send_flags | (timeout_ms < 0 ? 0 : MSG_DONTWAIT));
        } else {
            errno = EAGAIN;
        }
        if (n == 1) return Status{};
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && timeout_ms >= 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS)) {
            const auto left = timeout_ms - std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            if (timeout_ms == 0) return Status{Code::busy, EAGAIN, "busy"};
            if (left <= 0) return refuse(Code::busy, EAGAIN, "send_handle: timed out");
            // Room for a byte may still be too little for a descriptor (macOS): look again soon, never in a tight loop.
            struct pollfd p{static_cast<int>(connection.get()), POLLOUT, 0};
            if (::poll(&p, 1, static_cast<int>(left)) > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        return n < 0 ? from_errno("send_handle") : refuse(Code::os, 0, "send_handle: nothing sent");
    }
}

Status recv_handle_timeout(const Handle& connection, Handle& out, int timeout_ms) {
    out.reset();
    if (!connection.valid()) return refuse(Code::closed, 0, "recv_handle: closed");
    const int fd = static_cast<int>(connection.get());
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        std::int64_t elapsed = 0;
        if (timeout_ms >= 0) {
            short rev = 0;
            if (Status ps = poll_fd_ready(fd, POLLIN, start, timeout_ms, "recv_handle", rev, elapsed); !ps.ok()) return ps;
        }
        char byte = 0; std::size_t n = 0, received_count = 0; Handle received; bool truncated = false;
        Status s = recv_with_cmsg("recv_handle", fd, &byte, 1, n, &received, received_count, truncated, timeout_ms >= 0 ? MSG_DONTWAIT : 0);
        if (timeout_ms >= 0 && s.code == Code::busy) {
            if (timeout_ms == 0) return Status{Code::busy, s.os_error, "busy"};
            if (elapsed >= timeout_ms) return refuse(Code::busy, s.os_error, "recv_handle: timed out");
            continue;
        }
        if (!s.ok()) return s;
        if (n == 0 && received_count == 0) return refuse(Code::closed, 0, "recv_handle: the other end closed");
        if (truncated || received_count != 1 || byte != 'H')
            return refuse(Code::invalid, 0, "recv_handle: the message carried " + std::to_string(received_count) + " descriptors, not one (every one closed)");
        out = std::move(received); return Status{};
    }
}
Status recv_handle(const Handle& connection, Handle& out) { return recv_handle_timeout(connection, out, -1); }

Status open_terminal(Handle& controller, Handle& terminal, std::uint16_t cols, std::uint16_t rows) {
#if defined(__APPLE__) && !TARGET_OS_OSX
    (void)controller;
    (void)terminal;
    (void)cols;
    (void)rows;
    return refuse(Code::invalid, 0, "open_terminal: no terminal on this OS");
#else
    const int m = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0) {
        return from_errno("open_terminal: posix_openpt");
    }
    Handle ctl(m);
    if (set_cloexec(m) < 0) return from_errno("open_terminal: close-on-exec");
    if (::grantpt(m) != 0 || ::unlockpt(m) != 0) {
        return from_errno("open_terminal: grantpt");
    }
    const char* name = ::ptsname(m);
    if (name == nullptr) {
        return from_errno("open_terminal: ptsname");
    }
    const int t = open_eintr(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (t < 0) {
        return from_errno(std::string("open_terminal: open ") + name);
    }
    Handle term(t);
    if (Status s = resize_terminal(ctl, cols, rows); !s.ok()) {
        return s;
    }
    if (::fcntl(m, F_SETFL, ::fcntl(m, F_GETFL) | O_NONBLOCK) != 0) {
        return from_errno("open_terminal: nonblocking");
    }
    controller = std::move(ctl);
    terminal = std::move(term);
    return Status{};
#endif
}

Status resize_terminal(const Handle& controller, std::uint16_t cols, std::uint16_t rows) {
    struct winsize ws {};
    ws.ws_col = cols;
    ws.ws_row = rows;
    if (::ioctl(static_cast<int>(controller.get()), TIOCSWINSZ, &ws) != 0) {
        return from_errno("resize_terminal");
    }
    return Status{};
}

Status read_terminal(const Handle& controller, void* data, std::size_t capacity, std::size_t& got) {
    got = 0;
    if (!controller.valid()) {
        return refuse(Code::closed, 0, "read_terminal: closed");
    }
    for (;;) {
        const ssize_t n = ::read(static_cast<int>(controller.get()), data, capacity);
        if (n >= 0) {
            got = static_cast<std::size_t>(n);
            return Status{};
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return refuse(Code::busy, errno, "read_terminal: nothing yet");
        }
        if (errno == EIO) {
            return Status{};  // Linux: every program end of the terminal is closed
        }
        return from_errno("read_terminal");
    }
}

Status DynamicLibrary::open(const std::string& path, DynamicLibrary& out) {
    if (bad_file_path(path)) return refuse(Code::invalid, 0, "DynamicLibrary::open: invalid path");
    void* h = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (h == nullptr) { const char* e = ::dlerror(); return refuse(Code::os, 0, std::string("dlopen ") + path + ": " + (e ? e : "failed")); }
    out.close(); out.h_ = h; return Status{};
}
Status DynamicLibrary::symbol(const char* name, void*& out) const {
    if (h_ == nullptr || name == nullptr || name[0] == '\0') return refuse(Code::invalid, 0, "DynamicLibrary::symbol: invalid");
    (void)::dlerror(); void* sym = ::dlsym(h_, name); const char* e = ::dlerror();
    if (sym == nullptr) return refuse(Code::not_found, 0, std::string("dlsym ") + name + ": " + (e ? e : "missing"));
    out = sym; return Status{};
}
void DynamicLibrary::close() noexcept { if (h_ != nullptr) { (void)::dlclose(h_); h_ = nullptr; } }

}  // namespace nexus::core::platform
