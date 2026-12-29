// Whether a provider's sign-in host can be reached (reach.h).
#include "app/outbound/reach.h"

#include <algorithm>
#include <chrono>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::outbound {

#if defined(_WIN32)
// app/'s server is not run on Windows: the refusal stands as it is.
std::string unreachable_cause(const std::string&, std::uint16_t, std::uint64_t, const std::atomic<bool>&) { return {}; }
std::string recent_log_text(const std::string&, std::uint64_t) { return {}; }
#else

namespace {

constexpr std::size_t kLogBytes = 16384;  // reach.py LOG_BYTES
constexpr int kSliceMs = 100;             // how soon a cancel is seen

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string cause_of(int err) {
    if (err == ECONNREFUSED) return "connection refused";
    if (err == ETIMEDOUT) return "the connection timed out";
    return "the network is unreachable";
}

// 0 when the socket connected, else the error; ETIMEDOUT at `end` or on a cancel.
int finish_connect(int fd, std::uint64_t end, const std::atomic<bool>& cancel) {
    for (;;) {
        const std::uint64_t now = steady_ms();
        if (now >= end || cancel.load(std::memory_order_acquire)) return ETIMEDOUT;
        pollfd p{fd, POLLOUT, 0};
        const int n = ::poll(&p, 1, static_cast<int>(std::min<std::uint64_t>(end - now, kSliceMs)));
        if (n < 0 && errno != EINTR) return errno;
        if (n <= 0) continue;
        int err = 0;
        socklen_t len = sizeof err;
        return ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 ? err : errno;
    }
}

}  // namespace

std::string unreachable_cause(const std::string& host, std::uint16_t port, std::uint64_t budget_ms,
                              const std::atomic<bool>& cancel) {
    const std::uint64_t end = steady_ms() + budget_ms;
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) return "no DNS answer";
    int err = ENETUNREACH;
    for (const addrinfo* a = found; a != nullptr && err != 0; a = a->ai_next) {
        const int fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        (void)::fcntl(fd, F_SETFL, O_NONBLOCK);
        if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0) err = 0;
        else err = errno == EINPROGRESS ? finish_connect(fd, end, cancel) : errno;
        ::close(fd);
    }
    ::freeaddrinfo(found);
    return err == 0 ? std::string() : cause_of(err);
}

std::string recent_log_text(const std::string& dir, std::uint64_t since_ms) {
    std::string out;
    const int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR* listing = d >= 0 ? ::fdopendir(d) : nullptr;
    if (listing == nullptr) {
        if (d >= 0) ::close(d);
        return out;
    }
    std::vector<std::string> names;
    while (const dirent* e = ::readdir(listing)) names.emplace_back(e->d_name);
    std::sort(names.begin(), names.end());
    for (const std::string& name : names) {
        const int fd = ::openat(::dirfd(listing), name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st{};
        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
            static_cast<std::uint64_t>(st.st_mtime) + 1 > since_ms / 1000) {
            const off_t from = st.st_size > static_cast<off_t>(kLogBytes) ? st.st_size - static_cast<off_t>(kLogBytes) : 0;
            std::string end(kLogBytes, '\0');
            const ssize_t n = ::pread(fd, end.data(), end.size(), from);
            if (n > 0) out.append(end.data(), static_cast<std::size_t>(n)).push_back('\n');
        }
        ::close(fd);
    }
    ::closedir(listing);
    return out;
}
#endif

}  // namespace nexus::app::outbound
