// One bus listener per AI (src/server/bus_listener_seat.h; models/BusListenerSeat.tla): which start holds the AI's
// listener, which idle drivers are ended so that it follows the continuing session, and the start command each gets.
// Pure: no OS, no clock.

#include <cstdio>
#include <string>
#include <vector>

#include "server/bus_listener_seat.h"

namespace {

using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using Ids = std::vector<nexus::sync::SessionId>;

void takes() {
    // The continuing session's start holds it; any other's does not.
    CHECK(takesListener(1, 1, {}));
    CHECK(!takesListener(2, 1, {}));
    CHECK(!takesListener(2, 1, {SeatDriver{1, true, true}}));
    // Not while another driver of the AI still holds it (one ending after a close, or an old holder after a move).
    CHECK(!takesListener(2, 2, {SeatDriver{1, true, false}}));
    CHECK(takesListener(2, 2, {SeatDriver{1, false, true}, SeatDriver{3, false, true}}));
    // No continuing session, no holder.
    CHECK(!takesListener(0, 0, {}));
    CHECK(!takesListener(1, 0, {}));
}

void retires() {
    // In place: nothing to end.
    CHECK(listenerRetires(1, {SeatDriver{1, true, true}, SeatDriver{2, false, true}}, true).empty());
    // The holder closed: the continuing session's driver, started without it, is ended once idle.
    CHECK(listenerRetires(2, {SeatDriver{2, false, true}, SeatDriver{3, false, true}}, true) == Ids{2});
    CHECK(listenerRetires(2, {SeatDriver{2, false, false}}, true).empty());
    // While the old holder still runs, the continuing one waits; the old holder, idle, is ended first.
    CHECK(listenerRetires(2, {SeatDriver{1, true, false}, SeatDriver{2, false, true}}, true).empty());
    CHECK(listenerRetires(2, {SeatDriver{1, true, true}, SeatDriver{2, false, true}}, true) == Ids{1});
    // An AI whose drivers take no listener: nothing is ever ended for it.
    CHECK(listenerRetires(2, {SeatDriver{1, true, true}, SeatDriver{2, false, true}}, false).empty());
}

void argv() {
    const std::vector<std::string> direct{"/fake/driver", "--account", "a", "--bus-listener", "ada@127.0.0.1:6379",
                                          "--cwd", "/w"};
    CHECK(listenerArgv(direct, true) == direct);
    CHECK((listenerArgv(direct, false) == std::vector<std::string>{"/fake/driver", "--account", "a", "--cwd", "/w"}));
    const std::vector<std::string> policy{"/usr/bin/with-push-guard", "/venv/bin/python", "-I", "-m", "nexus_policy",
                                          "ai-driver", "/profile", "ada", "claude", "/usr/bin/node", "/d/main.js",
                                          "--account", "a"};
    CHECK(policyLauncherAt(policy) == 1);
    CHECK(listenerArgv(policy, true) == policy);
    std::vector<std::string> without = policy;
    without.push_back("--no-bus-listener");
    CHECK(listenerArgv(policy, false) == without);
    // The old name of the policy's command is one too; a launch of something else is not.
    std::vector<std::string> old = policy;
    old[5] = "friend-driver";
    CHECK(policyLauncherAt(old) == 1);
    std::vector<std::string> other = policy;
    other[4] = "something_else";
    CHECK(policyLauncherAt(other) == std::string::npos);
    CHECK(policyLauncherAt(direct) == std::string::npos);
    CHECK(policyLauncherAt({}) == std::string::npos);
}

} // namespace

int main() {
    takes();
    retires();
    argv();
    if (failures != 0) {
        std::fprintf(stderr, "bus_listener_seat_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("bus_listener_seat_test: one listener per AI, on its continuing session, and it follows a close\n");
    return 0;
}
