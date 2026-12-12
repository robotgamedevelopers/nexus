// Size-bounded append for the server, its inherited log relay and managed services.
#pragma once

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>

namespace nexus::server::logstamp {

inline constexpr std::size_t kGenerationBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kFollowOnly = std::numeric_limits<std::size_t>::max();

inline bool sameLog(const struct stat& st, const std::string& path) {
    struct stat named{};
    return S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1 &&
           ::lstat(path.c_str(), &named) == 0 && S_ISREG(named.st_mode) &&
           named.st_dev == st.st_dev && named.st_ino == st.st_ino;
}

inline bool appendBytes(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

inline bool rotateLog(const std::string& path) {
    const std::string previous = path + ".1";
    struct stat old{};
    if (::lstat(previous.c_str(), &old) == 0) {
        if (!S_ISREG(old.st_mode) || old.st_nlink != 1 || old.st_uid != ::geteuid()) return false;
    } else if (errno != ENOENT) return false;
    return ::rename(path.c_str(), previous.c_str()) == 0;
}

// Each writer locks its own open description and checks the name under the lock.
// A writer that waited across a rename retries on the new inode. A refused rotation
// must never silence a writable log. Each writer reports once until rotation recovers.
inline bool tryAppendLog(const std::string& path, std::string_view bytes, std::size_t limit, std::size_t stampSize) {
    if (limit == 0) return false;
    static std::atomic_flag reported;
    int stale = 0;
    while (!bytes.empty()) {
        const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
        if (fd < 0) return false;
        struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
        struct stat st{};
        if (::flock(fd, LOCK_EX) != 0 || ::fstat(fd, &st) != 0) return false;
        if (!sameLog(st, path)) {
            if (++stale == 8) return false;
            continue;
        }
        const auto size = static_cast<std::size_t>(st.st_size);
        if (size && (size >= limit || bytes.size() > limit - size)) {
            if (rotateLog(path)) {
                reported.clear();
                if (++stale == 8) return false;
                continue;
            }
            if (!reported.test_and_set())
                (void)appendBytes(fd, std::string(bytes.substr(0, stampSize)) +
                    "nexus-server: cannot rotate log, continuing past size limit\n");
            return appendBytes(fd, bytes);
        }
        if (!appendBytes(fd, bytes.substr(0, limit))) return false;
        bytes.remove_prefix(std::min(bytes.size(), limit));
        stale = 0;
    }
    return true;
}

// Reporting through stderr could feed a broken relay back into itself. Use the
// system log once per outage, without the path or any of the failed input.
inline void systemLogFailure() {
    ::syslog(LOG_ERR, "nexus-server: log append failed, output is being lost. Check log permissions and free space.");
}

inline bool reportAppend(bool ok, void (*report)() = systemLogFailure) {
    static std::atomic_flag failed;
    if (ok) failed.clear();
    else if (!failed.test_and_set()) report();
    return ok;
}

inline bool appendLog(const std::string& path, std::string_view bytes, std::size_t limit = kGenerationBytes,
                      std::size_t stampSize = 0, void (*report)() = systemLogFailure) {
    if (bytes.empty()) return true;
    return reportAppend(tryAppendLog(path, bytes, limit, stampSize), report);
}

} // namespace nexus::server::logstamp
