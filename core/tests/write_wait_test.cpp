// A write that is given a time waits no longer, however full the connection is and whoever does not read (core/platform:
// write_some_now, write_all_timeout, send_handle_timeout). Each case is a process of its own with an alarm, for a write that
// waits would never come back to say so.
//
// First, the reason: a bare MSG_DONTWAIT on a blocking socket is heeded by Linux and not by macOS, whose manual of send()
// does not have it. Checked, so that a pass says so; should macOS ever heed it, this says that posix.cpp fits_now can go.
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

#include "check.h"
#include "platform/platform.h"

using namespace nexus::core::platform;

namespace {

using Clock = std::chrono::steady_clock;

std::int64_t ms_since(Clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
}

// 0 what `body` answers; otherwise it is said: 100 it waited for more than five seconds, 101 it ended some other way.
int in_a_process(const std::function<int()>& body) {
    std::fflush(stdout);
    const pid_t child = ::fork();
    if (child == 0) {
        ::alarm(5);
        const int code = body();
        std::fflush(stdout);
        ::_exit(code);
    }
    int status = 0;
    if (child < 0 || ::waitpid(child, &status, 0) != child) return 101;
    if (WIFSIGNALED(status)) return WTERMSIG(status) == SIGALRM ? 100 : 101;
    return WEXITSTATUS(status);
}

int bare_flag() {
    Handle a, b;
    if (!local_pair(a, b).ok()) return 2;
    const std::vector<char> piece(64 * 1024, 'x');
    std::size_t all = 0;
    for (;;) {
        const auto n = ::send(static_cast<int>(a.get()), piece.data(), piece.size(), MSG_DONTWAIT);
        if (n < 0) break;
        all += static_cast<std::size_t>(n);
    }
    std::printf("   it came back after %zu bytes, errno %d\n", all, errno);
    return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : 2;
}

// Writes until the connection takes no more. The number is how much that was.
std::size_t fill(const Handle& to, std::size_t piece) {
    const std::vector<char> bytes(piece, 'x');
    std::size_t all = 0;
    for (;;) {
        std::size_t wrote = 0;
        const Status st = write_some_now(to, bytes.data(), bytes.size(), wrote);
        all += wrote;
        if (st.code == Code::busy) return all;
        if (!st.ok()) return 0;
    }
}

int never_waits(std::size_t piece) {
    Handle a, b;
    if (!local_pair(a, b).ok()) return 2;
    const auto began = Clock::now();
    const std::size_t all = fill(a, piece);
    std::printf("   %zu bytes went in pieces of %zu, in %lld ms\n", all, piece, static_cast<long long>(ms_since(began)));
    if (all < 64 * 1024 || ms_since(began) > 2000) return 3;
    // Full: each write that is given a time takes that time, and no more.
    const auto full = Clock::now();
    const std::vector<char> more(1024 * 1024, 'y');
    if (write_all_timeout(a, more.data(), more.size(), 0).code != Code::busy) return 4;
    if (send_handle_timeout(a, b.get(), 0).code != Code::busy) return 5;
    if (ms_since(full) > 500) return 6;
    if (write_all_timeout(a, more.data(), more.size(), 200).code != Code::busy) return 7;
    if (send_handle_timeout(a, b.get(), 200).code != Code::busy) return 8;
    if (ms_since(full) < 400 || ms_since(full) > 2000) return 9;
    // Somebody reads again: what was written is all there, in order, and the connection takes more, a descriptor too.
    std::vector<char> got(64 * 1024);
    for (std::size_t left = all; left > 0;) {
        std::size_t n = 0;
        if (!read_some(b, got.data(), std::min(left, got.size()), n).ok() || n == 0) return 10;
        for (std::size_t i = 0; i < n; ++i) if (got[i] != 'x') return 11;
        left -= n;
    }
    for (std::size_t n = 0;;) {     // what the timed writes got in before they gave up
        if (read_some_timeout(b, got.data(), got.size(), 0, n).code == Code::busy) break;
        for (std::size_t i = 0; i < n; ++i) if (got[i] != 'y') return 12;
    }
    if (!send_handle_timeout(a, b.get(), 0).ok()) return 13;
    Handle there;
    if (!recv_handle(b, there).ok() || !there.valid()) return 14;
    // Nobody finds the socket changed: it is a blocking one still.
    return (::fcntl(static_cast<int>(a.get()), F_GETFL) & O_NONBLOCK) == 0 ? 0 : 15;
}

}  // namespace

int main() {
    std::printf("-- this system, a bare send() with MSG_DONTWAIT on a full blocking socket\n");
    const int bare = in_a_process(bare_flag);
    std::printf("   MSG_DONTWAIT %s (%d)\n", bare == 0 ? "is heeded" : bare == 100 ? "is NOT heeded: it waited until it was ended" : "failed", bare);
#if defined(__APPLE__)
    CHECK(bare == 100);
#elif defined(__linux__)
    CHECK(bare == 0);
#endif
    for (const std::size_t piece : {std::size_t{1000}, std::size_t{64 * 1024}, std::size_t{4 * 1024 * 1024}}) {
        std::printf("-- ours, in pieces of %zu\n", piece);
        const int code = in_a_process([&] { return never_waits(piece); });
        if (code != 0) std::printf("   step %d did not hold\n", code);
        CHECK(code == 0);
    }
    return check::finish("write_wait_test");
}
