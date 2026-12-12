// Size-bounded append for the server, its inherited log relay and managed services.
#pragma once

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <string>
#include <string_view>

namespace nexus::server::logstamp {

inline constexpr std::size_t kGenerationBytes = 16 * 1024 * 1024;

inline bool sameLog(const struct stat& st, const std::string& path) {
    struct stat named{};
    return S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && st.st_nlink == 1 &&
           ::lstat(path.c_str(), &named) == 0 && S_ISREG(named.st_mode) &&
           named.st_dev == st.st_dev && named.st_ino == st.st_ino;
}

// Each writer takes its own open description and locks the inode before deciding where to append.
// A writer that waited across a rename retries on the new inode. An inherited stdout, a service
// lease and the long-lived relay need no descriptor changes when a peer rotates the file.
inline bool appendLog(const std::string& path, std::string_view bytes, std::size_t limit = kGenerationBytes) {
    if (limit == 0) return false;
    for (int attempts = 0; !bytes.empty() && attempts < 8; ++attempts) {
        const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
        if (fd < 0) return false;
        struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
        struct stat st{};
        if (::flock(fd, LOCK_EX) != 0 || ::fstat(fd, &st) != 0) return false;
        if (!sameLog(st, path)) continue;
        const auto size = static_cast<std::size_t>(st.st_size);
        if (size && (size >= limit || bytes.size() > limit - size)) {
            const std::string previous = path + ".1";
            struct stat old{};
            if (::lstat(previous.c_str(), &old) == 0) {
                if (!S_ISREG(old.st_mode) || old.st_nlink != 1 || old.st_uid != ::geteuid()) return false;
            } else if (errno != ENOENT) return false;
            if (::rename(path.c_str(), previous.c_str()) != 0) return false;
            continue;
        }
        auto part = bytes.substr(0, limit);
        bytes.remove_prefix(part.size());
        while (!part.empty()) {
            const ssize_t n = ::write(fd, part.data(), part.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            part.remove_prefix(static_cast<std::size_t>(n));
        }
    }
    return bytes.empty();
}

} // namespace nexus::server::logstamp
