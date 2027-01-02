// The server's test seams: what a functional test may set in a test server's environment to reach a path the real
// world gives only by chance or after minutes. Each one steers the server past a check or into a fault, so the shipped
// program has none of them (audit OTH-4): `nexus_server` links test_seams_off.cpp, where every seam is inert and no
// seam's name is in the program, and only `nexus-server-seams` (a test's alone, never shipped: CMakeLists.txt) links
// test_seams_on.cpp, which reads them. cmake/no_test_seams.cmake checks the shipped program for the names, and
// tests/server/test_seams_test.cpp checks that each seam is inert in the shipped build and read in the test build.
//
//   NEXUS_TEST_FLUSH_GATE    a gate in front of each flush of the store's kept-open files (server/flush_gate.h), which
//                            can hold a batch unflushed, or cut the journal back and end the server by SIGKILL:
//                            tests/link/link_e2e.cpp's flush run and tests/server/bus_chat_functional.py.
//   NEXUS_TEST_HELD_WAIT_MS  the start's wait for a store lock held by a writer that does not answer (server/
//                            start_order.h kHeldWaitMs, 10 s): tests/link/server_lock.cpp.
//   NEXUS_TEST_HOUSE_HOLD_MS a housekeeping run's hold before it looks at anything (server/housekeeping_posix.h
//                            runMain), so a run is going while a test stops its server or its parent:
//                            tests/server/house_run_bound.cpp.
//   NEXUS_TEST_LOOK_HOLD     a file: while it exists, each health check's look at an AI's directory is held, as macOS
//                            holds one while a privacy dialog waits: tests/server/look_held_functional.py.
//   NEXUS_DRAIN_MS           a draining server's deadline (server/drain.h kDrainMs, 10 minutes): tests/link/link_e2e.cpp's
//                            install runs (and the fake build of tests/server/handover_functional.cpp, its own).

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "store/fs.h"

namespace nexus::server::seams {

// The store's filesystem as the server uses it: `fs` itself in the shipped program; in the test build, `fs` behind the
// flush gate when NEXUS_TEST_FLUSH_GATE names one.
std::unique_ptr<store::Fs> storeFs(std::unique_ptr<store::Fs> fs);

// The start's wait for a held store lock, in milliseconds: `shipped` in the shipped program; in the test build,
// NEXUS_TEST_HELD_WAIT_MS when set.
std::uint64_t heldWaitMs(std::uint64_t shipped);

// A draining server's deadline in milliseconds, when a test gave one (NEXUS_DRAIN_MS, a whole number, in the test
// build); none in the shipped program, which keeps its own.
std::optional<std::uint64_t> drainMs();

// A housekeeping run's hold in milliseconds before it looks at anything: 0 in the shipped program; in the test build,
// NEXUS_TEST_HOUSE_HOLD_MS when set.
std::uint64_t houseHoldMs();

// The file that holds the health check's looks while it exists: empty in the shipped program; in the test build,
// NEXUS_TEST_LOOK_HOLD.
std::string lookHold();

} // namespace nexus::server::seams
