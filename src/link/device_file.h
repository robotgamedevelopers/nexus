// Whole-file replacement for the in-app link on iOS and Android.
#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace nexus::link {

inline int syncDeviceFile(int fd) {
#ifdef F_FULLFSYNC
    // Same durability and fallback as store/posix_fs.cpp.
    if (::fcntl(fd, F_FULLFSYNC) == 0) return 0;
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) return -1;
#endif
    return ::fsync(fd);
}

// Hold the directory for both the replacement and the final sync. A failed
// directory sync reports uncertain durability, never removes the published file.
inline bool writeFile(const std::string& path, const std::string& text, mode_t mode, std::string* why,
                      ssize_t (*put)(int, const void*, std::size_t) = ::write,
                      int (*syncFd)(int) = syncDeviceFile) {
    const auto slash = path.rfind('/');
    const auto dir = slash == std::string::npos ? "." : path.substr(0, slash == 0 ? 1 : slash);
    const auto leaf = slash == std::string::npos ? path : path.substr(slash + 1);
    const auto fail = [&](const char* operation, int error) {
        *why = std::string("cannot ") + operation + " " + path + ": " + std::strerror(error) +
               " (check storage space and directory permissions)";
        return false;
    };

    const int parent = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0) return fail("open directory for", errno);

    // Never truncate an old temporary. A crash can leave one behind.
    std::string tmp;
    int fd = -1;
    for (int i = 0; i < 32; ++i) {
        tmp = leaf + ".new." + std::to_string(::getpid()) + "." + std::to_string(i);
        fd = ::openat(parent, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) {
        const int error = errno;
        ::close(parent);
        return fail("create temporary for", error);
    }

    const auto discard = [&](const char* operation, int error) {
        if (fd >= 0) ::close(fd);
        ::unlinkat(parent, tmp.c_str(), 0);
        ::close(parent);
        return fail(operation, error);
    };
    if (::fchmod(fd, mode) != 0) return discard("set permissions on", errno);
    std::size_t offset = 0;
    while (offset < text.size()) {
        const ssize_t count = put(fd, text.data() + offset, text.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return discard("write", count == 0 ? EIO : errno);
        offset += static_cast<std::size_t>(count);
    }
    if (syncFd(fd) != 0) return discard("sync", errno);
    const int closed = ::close(fd);
    fd = -1;
    if (closed != 0) return discard("close", errno);
    if (::renameat(parent, tmp.c_str(), parent, leaf.c_str()) != 0) return discard("replace", errno);
    const int synced = syncFd(parent);
    const int error = errno;
    ::close(parent);
    return synced == 0 || fail("sync directory for", error);
}

} // namespace nexus::link
