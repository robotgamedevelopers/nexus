// Size-bounded append for the server, its inherited log relay and managed services.
#pragma once

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <syslog.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

namespace nexus::server::logstamp {

inline constexpr std::size_t kGenerationBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kFollowOnly = std::numeric_limits<std::size_t>::max();
inline constexpr std::time_t kLegacyAge = 7 * 24 * 60 * 60;

inline bool ownedLog(const struct stat& st) {
    return S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1;
}

inline bool sameLog(const struct stat& st, const std::string& path) {
    struct stat named{};
    return ownedLog(st) && ::lstat(path.c_str(), &named) == 0 && ownedLog(named) &&
           named.st_dev == st.st_dev && named.st_ino == st.st_ino;
}

inline std::string serverLogError(int error) {
    if (error == EMLINK) return "cannot open server.log: the file has multiple hard links";
    return std::string("cannot open server.log: ") + std::strerror(error);
}

inline void systemLogFallback() {
    ::syslog(LOG_WARNING, "nexus-server: active log unavailable, writing to an inherited descriptor. "
                         "Check the previous log and the active log path.");
}

inline void systemLogFailure() {
    ::syslog(LOG_ERR, "nexus-server: log append failed. Check log permissions and free space.");
}

struct LogWriter {
    int inherited = -1; // an already trusted file, never stderr by default
    bool server = false;
    std::time_t (*now)() = [] { return std::time(nullptr); };
    ssize_t (*write)(int, const void*, std::size_t) = ::write;
};

// The stamped streams can flush during atexit, after ordinary statics are gone.
struct Outages {
    std::mutex lock;
    std::set<std::string> active;

    bool first(const std::string& target, bool ok) {
        std::lock_guard guard(lock);
        if (!ok) return active.insert(target).second;
        active.erase(target);
        return false;
    }
};

inline bool reportAppend(bool ok, const std::string& target, void (*report)() = systemLogFailure) {
    static auto* failures = new Outages;
    if (failures->first(target, ok)) report();
    return ok;
}

// Consume only bytes the kernel accepted, even on a short write followed by an error.
inline bool consume(int fd, std::string_view& bytes, std::size_t count, const LogWriter& writer) {
    while (count) {
        const ssize_t n = writer.write(fd, bytes.data(), count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        const auto written = static_cast<std::size_t>(n);
        bytes.remove_prefix(written);
        count -= written;
    }
    return true;
}

inline bool appendBytes(int fd, std::string_view bytes) {
    return consume(fd, bytes, bytes.size(), {});
}

// A legacy relay may still append to an unmarked inode after a fresh serve.
// Only mark an inode we created. An unsupported xattr is conservatively unmarked.
inline constexpr char kMarker[] = "user.nexus.rotation";
inline void markNewLog(int fd) {
#if defined(__APPLE__)
    (void)::fsetxattr(fd, kMarker, "1", 1, 0, 0);
#else
    (void)::fsetxattr(fd, kMarker, "1", 1, 0);
#endif
}

inline bool markedLog(int fd) {
    char marker = 0;
#if defined(__APPLE__)
    return ::fgetxattr(fd, kMarker, &marker, 1, 0, 0) == 1 && marker == '1';
#else
    return ::fgetxattr(fd, kMarker, &marker, 1) == 1 && marker == '1';
#endif
}

inline bool rotateLog(int fd, const std::string& path, const LogWriter& writer, bool& recent) {
    const bool legacy = writer.server && !markedLog(fd);
    const std::string previous = path + (legacy ? ".legacy" : ".1");
    struct stat old{};
    if (::lstat(previous.c_str(), &old) == 0) {
        if (!ownedLog(old)) return false;
        if (legacy && std::difftime(writer.now(), old.st_mtime) <= kLegacyAge) {
            recent = true;
            return false;
        }
    } else if (errno != ENOENT) return false;
    return ::rename(path.c_str(), previous.c_str()) == 0;
}

// Never reopen a known hard link. A caller may still hold its trusted descriptor.
// Check ownership and identity again under the lock before writing.
inline int openLog(const std::string& path, bool server) {
    constexpr int flags = O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
    struct stat named{};
    if (::lstat(path.c_str(), &named) == 0) {
        if (!ownedLog(named)) {
            errno = S_ISREG(named.st_mode) && named.st_nlink > 1 ? EMLINK : EACCES;
            return -1;
        }
        return ::open(path.c_str(), flags);
    }
    if (errno != ENOENT) return -1;
    const int fd = ::open(path.c_str(), flags | O_CREAT | O_EXCL, 0600);
    if (fd >= 0 && server) markNewLog(fd);
    return fd;
}

// Open before spawning so a newly created server log gets the same marker
// as a file created by the relay, and validate the descriptor before inheritance.
inline int openServerLog(const std::string& path) {
    for (int attempt = 0; attempt < 8; ++attempt) {
        const int fd = openLog(path, true);
        if (fd < 0) {
            if (errno == EEXIST || errno == ENOENT) continue;
            return -1;
        }
        struct stat st{};
        if (::fstat(fd, &st) == 0 && sameLog(st, path)) {
            if (fd >= 3) return fd;
            const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
            ::close(fd);
            return copy;
        }
        ::close(fd);
    }
    errno = EAGAIN;
    return -1;
}

// Each writer locks its own open description and checks the name under the lock.
// A writer that waited across a rename retries on the new inode. A refused rotation
// must never silence a writable log. Each writer reports once until rotation recovers.
inline bool tryAppendLog(const std::string& path, std::string_view& bytes, std::size_t limit,
                         std::size_t stampSize, const LogWriter& writer) {
    if (limit == 0) return false;
    static auto* rotations = new Outages;
    int stale = 0;
    while (!bytes.empty()) {
        const int fd = openLog(path, writer.server);
        if (fd < 0) {
            if ((errno == EEXIST || errno == ENOENT) && ++stale < 8) continue;
            return false;
        }
        struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
        struct stat st{};
        if (::flock(fd, LOCK_EX) != 0 || ::fstat(fd, &st) != 0) return false;
        if (!sameLog(st, path)) {
            if (++stale == 8) return false;
            continue;
        }
        const auto size = static_cast<std::size_t>(st.st_size);
        if (size && (size >= limit || bytes.size() > limit - size)) {
            bool recent = false;
            if (rotateLog(fd, path, writer, recent)) {
                rotations->first(path, true);
                if (++stale == 8) return false;
                continue;
            }
            if (rotations->first(path, false)) {
                const auto prefix = stampSize ? std::string(bytes.substr(0, stampSize)) : "\n";
                const char* notice = recent
                    ? "nexus-server: server.log.legacy has recent activity, continuing past size limit\n"
                    : "nexus-server: cannot rotate log, continuing past size limit\n";
                (void)appendBytes(fd, prefix + notice);
            }
            return consume(fd, bytes, bytes.size(), writer);
        }
        if (!consume(fd, bytes, std::min(bytes.size(), limit), writer)) return false;
        stale = 0;
    }
    return true;
}

// The descriptor may still name an archive. Do not reopen it by path, follow
// a pipe back into the relay, or send output to an unlinked or foreign inode.
inline bool appendInherited(int fd, std::string_view bytes) {
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_uid != ::geteuid() || !st.st_nlink) return false;
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || !(flags & O_APPEND)) return false;
    return appendBytes(fd, bytes) && ::fstat(fd, &st) == 0 && st.st_nlink && st.st_uid == ::geteuid();
}

inline bool appendLog(const std::string& path, std::string_view bytes, std::size_t limit = kGenerationBytes,
                      std::size_t stampSize = 0, void (*report)() = systemLogFailure, LogWriter writer = {}) {
    if (bytes.empty()) return true;
    const bool ok = tryAppendLog(path, bytes, limit, stampSize, writer);
    // Only a successful write by name ends this target's outage. A successful
    // fallback still needs a warning because the output may be in an archive.
    if (ok) return reportAppend(true, path, report);
    const bool saved = appendInherited(writer.inherited, bytes);
    reportAppend(false, path, saved && report == systemLogFailure ? systemLogFallback : report);
    return saved;
}

} // namespace nexus::server::logstamp
