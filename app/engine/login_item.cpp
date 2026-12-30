#include "app/engine/login_item.h"

#include "app/engine/walled_runner.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <string>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

Asked ask_launchd(const std::string& launchctl, int ask_ms) {
#if defined(_WIN32)
    (void)launchctl;
    (void)ask_ms;
    return Asked::refused;
#else
    // The walled runner's own way of running a program, with no wall, as shell_setup.cpp's.
    WalledPreparedSpawn run;
    run.unwalled = true;
    run.argv = {launchctl, "kickstart", "gui/" + std::to_string(::getuid()) + "/" + kLoginItem};
    run.base_environment = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin"};
    run.working_directory = "/";
    const auto start = std::chrono::steady_clock::now();
    WalledBackendCallbacks with;
    with.now_ms = [start] {
        return 1ULL + static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start).count());
    };
    const std::atomic<bool> never{false};
    WalledBackendOutcome out;
    const auto status = make_os_walled_process_backend()->execute(run, {}, static_cast<std::uint64_t>(ask_ms), never, with, out);
    if (!status.ok() || !out.launched) return Asked::refused;
    if (out.timed_out || out.signaled) return Asked::silent;
    return out.exit_code == 0 ? Asked::opened : Asked::refused;
#endif
}

HandOver hand_over(const std::function<Asked()>& ask) {
    auto said = ask();
    if (said == Asked::silent) said = ask();
    if (said == Asked::opened) return {true, {}};
    const std::string why = said == Asked::refused ? "macOS did not start nexus as its login item, so nexus will not be opened again"
                                                   : "macOS did not answer, so nexus may not be opened again";
    return {false, why + " by itself after a crash. To put that right: allow nexus in System Settings, General, Login Items, "
                         "log out and in again, and open nexus"};
}

Ended holder_ended(const std::string& socket, const volatile std::sig_atomic_t& asked) {
#if defined(_WIN32)
    (void)socket;
    (void)asked;
    return Ended::unknown;
#else
    const int fd = ::open((socket + ".lock").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return Ended::unknown;
    // From here on the signal ends the process, whether the wait has begun or not; until here it set `asked`.
    struct sigaction end{}, before{};
    end.sa_handler = [](int) { ::_exit(0); };
    sigemptyset(&end.sa_mask);     // a macro on the Mac
    if (::sigaction(SIGTERM, &end, &before) != 0 || asked != 0) {
        (void)::sigaction(SIGTERM, &before, nullptr);
        ::close(fd);
        return Ended::unknown;
    }
    int taken = 0;
    while ((taken = ::flock(fd, LOCK_EX)) != 0 && errno == EINTR) {}
    char number = 0;
    ssize_t got = -1;
    struct stat there{};
    bool listens = false, looked = false;
    if (taken == 0) {       // both under the lock: nobody else comes or goes meanwhile
        while ((got = ::pread(fd, &number, 1, 0)) < 0 && errno == EINTR) {}
        listens = ::lstat(socket.c_str(), &there) == 0;
        looked = listens || errno == ENOENT;
    }
    ::close(fd);
    (void)::sigaction(SIGTERM, &before, nullptr);
    if (got < 0 || !looked || (got > 0) != listens) return Ended::unknown;
    return listens ? Ended::crashed : Ended::in_order;
#endif
}

}  // namespace nexus::app::engine
