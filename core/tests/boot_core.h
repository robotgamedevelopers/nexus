// What a core test program does when the launcher starts it as a build: `<program> run ROOT ID` (boot.h). The
// launch test and the boot walk place copies of themselves as builds, so they need no other program. What it does
// in its first start is the plan in ROOT/plan; a start after its first (its `good` mark there) ends at once:
//   good    writes its `good` mark (boot::mark_good) and exits 0
//   crash   exits 3 without its mark
//   hang    reads its input until it ends (the launcher's lifeline) or its group is killed
//   hold    takes the lock ROOT/held.lock, then as hang (the lifeline test watches the lock)
//   deaf    as hang, then stays up past its input's end until its group is killed (at most 60 s), so a graceful stop
//           waits its whole time (the launch test's stop waits)
#pragma once

#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

#include "boot/boot.h"
#include "children.h"

namespace boot_core {

// Returns the build's exit code, or -1 when the program was not started as a build.
inline int run(int argc, char** argv) {
    if (argc != 4 || std::strcmp(argv[1], "run") != 0) return -1;
    const std::string root = argv[2], id = argv[3];
    if (std::filesystem::exists(root + "/cores/" + id + "/good")) return 0;
    std::string plan;
    if (!nexus::core::platform::read_file(root + "/plan", 64, plan).ok()) plan.clear();
    if (plan == "good") {
        // When driven by boot_walk.cpp, wait until Recorder has recorded Step::spawnfirst before writing `good`.
        if (std::filesystem::exists(root + "/walk_gate")) {
            nexus::core::platform::Lock gate;
            while (!nexus::core::platform::Lock::try_acquire(root + "/walk_gate.lock", gate).ok()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return nexus::core::boot::mark_good(root, id).ok() ? 0 : 9;
    }
    if (plan == "crash") return 3;
    nexus::core::platform::Lock held;
    // The test probes the lock by taking it for a moment, so the build tries again until it holds it.
    while (plan == "hold" && !nexus::core::platform::Lock::try_acquire(root + "/held.lock", held).ok()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    children::drain_input();
    for (int waited = 0; plan == "deaf" && waited < 60000; waited += 10) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

// A copy of the running program with `salt` after its bytes (a new build id; the loader never reads past the
// program's own end), at `path`, executable.
inline bool copy_of_self(const std::string& path, const std::string& salt) {
    std::string self, bytes;
    if (!nexus::core::platform::self_path(self).ok()) return false;
    if (!nexus::core::platform::read_file(self, std::size_t(256) << 20, bytes).ok()) return false;
    bytes += "\nnexus-core-test-build " + salt + "\n";
    return nexus::core::platform::durable_replace(path, bytes.data(), bytes.size(), true).ok();
}

inline bool set_plan(const std::string& root, const std::string& plan) {
    return nexus::core::platform::durable_replace(root + "/plan", plan.data(), plan.size()).ok();
}

}  // namespace boot_core
