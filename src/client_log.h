// Client diagnostics go to stderr. Only a destination we opened is maintained, never a caller's redirection.
#pragma once

#include "platform.h"
#include "remote.h"

#include <cstdio>
#include <filesystem>
#include <string>

namespace nexus {

inline void logMachineList(const MachineList& machines) {
    if (!machines.calm.empty())
        std::fprintf(stderr, "nexus: %s\n", machines.calm.c_str());
    else if (machines.error.empty())
        std::fprintf(stderr, "nexus: %zu machines from nova-config\n", machines.machines.size());
    else
        std::fprintf(stderr, "nexus: %s\n", machines.error.c_str());
}

#if NEXUS_MACOS || defined(_WIN32)
// A rotation threshold, not a write quota. Checked on claiming the home, then by the store writer off the frame
// thread. Keep stderr open throughout: concurrent diagnostics land in the old or the new generation.
inline constexpr std::uintmax_t kClientLogBytes = 4 * 1024 * 1024;

inline bool rotateClientLog(const std::string& path, std::string* why) {
    if (path.empty()) return true;
    namespace fs = std::filesystem;
    const fs::path log(std::u8string(path.begin(), path.end()));
    std::error_code error;
    const auto size = fs::file_size(log, error);
    if (error) {
        *why = "cannot check the client log size: " + error.message();
        return false;
    }
    if (size < kClientLogBytes) return true;
    auto previous = log;
    previous += ".1";
    fs::rename(log, previous, error);
    if (error) {
        *why = "cannot keep the previous client log: " + error.message();
        return false;
    }
    if (appendStderrTo(path)) return true;
    // The original descriptor still writes to the old file. Restore its name so the next check can try again.
    fs::rename(previous, log, error);
    *why = "cannot reopen the client log. Check the client directory permissions";
    if (error) *why += ". Cannot restore its name: " + error.message();
    return false;
}
#endif

} // namespace nexus
