#include "app/engine/login_item.h"

#include "app/engine/walled_runner.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::engine {

bool login_item_opened() {
#if defined(_WIN32)
    return false;
#else
    constexpr int kAskMs = 10000;
    // The walled runner's own way of running a program, with no wall, as shell_setup.cpp's.
    WalledPreparedSpawn run;
    run.unwalled = true;
    run.argv = {"/bin/launchctl", "kickstart", "gui/" + std::to_string(::getuid()) + "/" + kLoginItem};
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
    const auto status = make_os_walled_process_backend()->execute(run, {}, kAskMs, never, with, out);
    return status.ok() && out.launched && !out.timed_out && !out.signaled && out.exit_code == 0;
#endif
}

}  // namespace nexus::app::engine
