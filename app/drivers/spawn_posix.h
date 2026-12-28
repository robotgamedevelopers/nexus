#pragma once

#include "core/platform/platform.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace nexus::app::drivers::posix_spawn_detail {

inline bool move_above_stdio(core::platform::Handle& source) {
    if (source.get() > STDERR_FILENO) return true;
    const int copy = ::fcntl(static_cast<int>(source.get()), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (copy < 0) return false;
    source.reset(copy);
    return true;
}

inline bool make_pipe(core::platform::Handle& read_end, core::platform::Handle& write_end) {
    int ends[2];
#if defined(__linux__)
    if (::pipe2(ends, O_CLOEXEC) != 0) return false;
#else
    if (::pipe(ends) != 0) return false;
#endif
    read_end.reset(ends[0]);
    write_end.reset(ends[1]);
#if !defined(__linux__)
    if (::fcntl(ends[0], F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(ends[1], F_SETFD, FD_CLOEXEC) < 0) return false;
#endif
    return move_above_stdio(read_end) && move_above_stdio(write_end);
}

inline int open_fd_limit() {
    struct rlimit limit;
    if (::getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_max != RLIM_INFINITY && limit.rlim_max < INT_MAX) {
        return static_cast<int>(limit.rlim_max);
    }
    const long maximum = ::sysconf(_SC_OPEN_MAX);
    return maximum > 65536 && maximum < INT_MAX ? static_cast<int>(maximum) : 65536;
}

// The child uses only async-signal-safe calls. Linux can close the whole range even if its
// limit was lowered after a high descriptor was opened, as in core/platform/posix.cpp.
inline void close_span(int first, int last, int limit) {
    if (last < first) return;
#if defined(__linux__) && defined(SYS_close_range)
    if (::syscall(SYS_close_range, static_cast<unsigned>(first), static_cast<unsigned>(last), 0u) == 0) return;
#endif
    const int end = std::min(last, limit - 1);
    for (int fd = first; fd <= end; ++fd) ::close(fd);
}

inline void close_unlisted(const int* kept, std::size_t count, int limit) {
#if defined(F_MAXFD)
    const int highest = ::fcntl(STDIN_FILENO, F_MAXFD);
    if (highest >= STDERR_FILENO && highest < INT_MAX) limit = highest + 1;
#endif
    int first = STDERR_FILENO + 1;
    for (std::size_t i = 0; i < count; ++i) {
        close_span(first, kept[i] - 1, limit);
        first = kept[i] + 1;
    }
    close_span(first, INT_MAX, limit);
}

}  // namespace nexus::app::drivers::posix_spawn_detail
