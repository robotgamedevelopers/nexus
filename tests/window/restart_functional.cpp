// Functional test of /restart's handshake (src/client_restart.h) with a real, built window: this program plays the old
// window, in a home of its own (HOME is the work directory's), and restarts the real client into it.
//
//   nexus_restart_functional <nexus> <work-dir>
//
// It claims the client home as a window does, leaves restart.txt there, and starts <nexus> --windowed --demo through
// RestartChild, the old window's own spawn: the new window must wait while the lock is held, say nothing, take the
// lock once it is let go, read and remove restart.txt, open its window and say "R". Then the old side ends (its socket
// closes) and the new window is stopped. A program that ends at once (/usr/bin/false) must be seen as gone, never
// ready. It opens a real window, so it runs only where tests/window/display_guard.h allows (never on a person's
// screen); there a window that cannot open fails it, as a test is never skipped.

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include "client_home.h"
#include "display_guard.h"
#include "client_restart.h"
#include "tab_order.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

RestartSignal waitFor(RestartChild& child, double seconds) {
    const double until = now() + seconds;
    RestartSignal s = RestartSignal::None;
    while ((s = child.poll()) == RestartSignal::None && now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return s;
}

std::string slurp(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// Runs `f` with stderr going to `log`, so that what the child writes lands there.
template <typename F>
auto withStderr(const std::filesystem::path& log, F f) {
    std::fflush(stderr);
    const int saved = dup(2);
    const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(fd, 2);
    close(fd);
    auto result = f();
    std::fflush(stderr);
    dup2(saved, 2);
    close(saved);
    return result;
}

void gone(const std::filesystem::path& work) {
    RestartChild child;
    std::string why;
    CHECK(child.start("/usr/bin/false", {}, &why));
    CHECK(waitFor(child, 10) == RestartSignal::Gone);
    const double until = now() + 5;
    while (!child.ended() && now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(child.ended());
    RestartChild missing;
    CHECK(!missing.start((work / "no-such-program").string(), {}, &why) && !why.empty());
}

int handshake(const std::string& nexus, const std::filesystem::path& work) {
    const auto home = work / "home";
    std::filesystem::remove_all(home);
    std::filesystem::create_directories(home);
    setenv("HOME", home.c_str(), 1);
    std::string dir, why;
    CHECK(clientHome(&dir, &why) && makeClientHome(dir, &why));
    CHECK(claimClientHome(dir, &why));
    RestartState state;
    state.havePosition = true;
    state.display = 0;
    state.x = 40;
    state.y = 60;
    state.width = 900;
    state.height = 700;
    state.drafts = {{"alex", "carried across the restart"}};
    const auto statePath = std::filesystem::path(dir) / kRestartStateFile;
    CHECK(fileTabOrderStore(statePath.string()).write(formatRestartState(state), &why));

    const auto log = work / "new-window.log";
    RestartChild child;
    const bool started = withStderr(log, [&] {
        return child.start(nexus, restartArguments({"--windowed", "--demo", "--tab", "1"}), &why);
    });
    CHECK(started);
    if (!started) return 1;
    // While the old window holds the lock, the new one waits: no "R", and it has not ended.
    CHECK(waitFor(child, 1.5) == RestartSignal::None);
    CHECK(std::filesystem::exists(statePath));
    releaseClientHome();
    const auto signal = waitFor(child, kRestartReadySeconds);
    const std::string output = slurp(log);
    if (signal == RestartSignal::Gone && (output.find("could not open") != std::string::npos ||
            output.find("no GPU") != std::string::npos || output.find("could not be created") != std::string::npos)) {
        std::fprintf(stderr, "failed: no window can open here, where NEXUS_TEST_DISPLAY=1 says one can\n%s",
            output.c_str());
        return 1;
    }
    CHECK(signal == RestartSignal::Ready);
    if (signal != RestartSignal::Ready) std::fprintf(stderr, "new window's output:\n%s", output.c_str());
    // The new window holds the home now, and has read and removed restart.txt.
    std::string claimWhy;
    CHECK(!claimClientHome(dir, &claimWhy) && claimWhy.empty());
    CHECK(!std::filesystem::exists(statePath));
    // The new window was started with --windowed --demo only: --tab does not cross a restart.
    CHECK(output.find("restart.txt could not be restored") == std::string::npos);
    // The old window ends; the new one stays up until stopped.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!child.ended());
    child.stop(false);
    const double until = now() + 10;
    while (!child.ended() && now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!child.ended()) child.stop(true);
    CHECK(child.ended() || (std::this_thread::sleep_for(std::chrono::seconds(1)), child.ended()));
    // Once it has ended the lock is free again: the old window could take it back.
    CHECK(claimClientHome(dir, &claimWhy));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: nexus_restart_functional <nexus> <work-dir>\n");
        return 2;
    }
    if (const int refused = nexus_test::refuseWithoutTestDisplay("nexus_restart_functional")) return refused;
    signal(SIGPIPE, SIG_IGN);
    const std::filesystem::path work = std::filesystem::absolute(argv[2]);
    std::filesystem::create_directories(work);
    gone(work);
    const int code = handshake(argv[1], work);
    if (failures != 0 || code != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("client restart functional test passed\n");
    return 0;
}
