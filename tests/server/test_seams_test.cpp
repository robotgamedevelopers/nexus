// The server's test seams (src/server/test_seams.h), each set in this process's environment as a test sets it. Built
// twice: against test_seams_off.cpp, the shipped program's (server_unit_seams_shipped: every seam ignored), and
// against test_seams_on.cpp, the test build's (server_unit_seams_test_build: every seam read). NEXUS_SEAMS_ON says
// which. No real time, no sockets: the store's filesystem is made and never used.

#include "server/test_seams.h"

#include <cstdio>
#include <cstdlib>

#include "store/fs.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

using namespace nexus;

constexpr std::uint64_t kShippedHeldWaitMs = 10'000;

void unset() {
    ::unsetenv("NEXUS_TEST_FLUSH_GATE");
    ::unsetenv("NEXUS_TEST_HELD_WAIT_MS");
    ::unsetenv("NEXUS_DRAIN_MS");
    ::unsetenv("NEXUS_TEST_HOUSE_HOLD_MS");
    ::unsetenv("NEXUS_TEST_LOOK_HOLD");
}

void set() {
    ::setenv("NEXUS_TEST_FLUSH_GATE", "/nonexistent/nexus-flush-gate", 1);
    ::setenv("NEXUS_TEST_HELD_WAIT_MS", "300", 1);
    ::setenv("NEXUS_DRAIN_MS", "150", 1);
    ::setenv("NEXUS_TEST_HOUSE_HOLD_MS", "250", 1);
    ::setenv("NEXUS_TEST_LOOK_HOLD", "/nonexistent/hold", 1);
}

// Whether the store's filesystem came back as it went in (no gate in front of it).
bool fsUnchanged() {
    std::unique_ptr<store::Fs> fs = store::make_posix_fs();
    const store::Fs* before = fs.get();
    fs = server::seams::storeFs(std::move(fs));
    return fs.get() == before;
}

} // namespace

int main() {
    // Unset, every seam keeps the server as it ships, in either build.
    unset();
    CHECK(fsUnchanged());
    CHECK(server::seams::heldWaitMs(kShippedHeldWaitMs) == kShippedHeldWaitMs);
    CHECK(!server::seams::drainMs());
    CHECK(server::seams::houseHoldMs() == 0);
    CHECK(server::seams::lookHold().empty());

    set();
#if NEXUS_SEAMS_ON
    // The test build reads each one.
    CHECK(!fsUnchanged());
    CHECK(server::seams::heldWaitMs(kShippedHeldWaitMs) == 300);
    CHECK(server::seams::drainMs() == std::optional<std::uint64_t>(150));
    CHECK(server::seams::houseHoldMs() == 250);
    CHECK(server::seams::lookHold() == "/nonexistent/hold");
    ::setenv("NEXUS_DRAIN_MS", "15x", 1);
    CHECK(!server::seams::drainMs());
#else
    // The shipped program ignores each one: no gate, the full wait, its own drain.
    CHECK(fsUnchanged());
    CHECK(server::seams::heldWaitMs(kShippedHeldWaitMs) == kShippedHeldWaitMs);
    CHECK(!server::seams::drainMs());
    CHECK(server::seams::houseHoldMs() == 0);
    CHECK(server::seams::lookHold().empty());
#endif
    unset();

    if (failures != 0) {
        std::fprintf(stderr, "test_seams: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_seams: ok\n");
    return 0;
}
