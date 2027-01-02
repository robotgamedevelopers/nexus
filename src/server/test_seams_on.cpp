// The test build's seams (server/test_seams.h): read from the environment. Linked only into nexus-server-seams and
// the seams' own test, never into the shipped program (CMakeLists.txt; cmake/no_test_seams.cmake).

#include "server/test_seams.h"

#include <cstdlib>

#include "server/drain.h"
#include "server/flush_gate.h"

namespace nexus::server::seams {

namespace {

// Set only by tests/link/server_lock.cpp: the start's wait for a lock held by a writer that does not answer, so that a
// test sees it run out without waiting 10 s.
constexpr const char* kHeldWaitVariable = "NEXUS_TEST_HELD_WAIT_MS";
// Set only by tests/server/house_run_bound.cpp: a housekeeping run holds this long before it looks at anything.
constexpr const char* kHouseHoldVariable = "NEXUS_TEST_HOUSE_HOLD_MS";
// Set only by tests/server/look_held_functional.py: the health check's looks are held while this file exists.
constexpr const char* kLookHoldVariable = "NEXUS_TEST_LOOK_HOLD";

} // namespace

std::unique_ptr<store::Fs> storeFs(std::unique_ptr<store::Fs> fs) {
    if (const char* gate = std::getenv(kFlushGateVariable)) {
        return withFlushGate(std::move(fs), gate);
    }
    return fs;
}

std::uint64_t heldWaitMs(std::uint64_t shipped) {
    if (const char* wait = std::getenv(kHeldWaitVariable)) {
        return std::strtoull(wait, nullptr, 10);
    }
    return shipped;
}

std::optional<std::uint64_t> drainMs() {
    const char* drain = std::getenv(kDrainLimitVariable);
    if (drain == nullptr) return std::nullopt;
    char* end = nullptr;
    const unsigned long long ms = std::strtoull(drain, &end, 10);
    if (end == drain || *end != 0) return std::nullopt;
    return static_cast<std::uint64_t>(ms);
}

std::uint64_t houseHoldMs() {
    if (const char* hold = std::getenv(kHouseHoldVariable)) return std::strtoull(hold, nullptr, 10);
    return 0;
}

std::string lookHold() {
    const char* hold = std::getenv(kLookHoldVariable);
    return hold != nullptr ? hold : "";
}

} // namespace nexus::server::seams
