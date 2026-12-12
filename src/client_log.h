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

// Open the diagnostic destination before claiming the client home, but keep a second launch, a screenshot or a
// window that gave up the claim from rotating anything. The owner checks on launch, then on the store writer.
class ClientLog {
public:
    std::string path;

    using Open = bool (*)(const std::string&);
    std::string check(bool claimed, Open reopen = appendStderrTo) {
        if (!claimed || path.empty()) return {};
        const std::string problem = maintain(reopen);
        if (problem == reported_) return {};  // e.g. a Windows reader holding the file without delete sharing
        reported_ = problem;
        return problem;
    }

private:
    std::string reported_;

    std::string maintain(Open reopen) const {
        namespace fs = std::filesystem;
        std::uintmax_t size = 0;
        if (!clientLogSize(path, &size) && (!reopen(path) || !clientLogSize(path, &size)))
            return "cannot reopen the current client log. Check its type and permissions";
        if (size < kClientLogBytes) return {};
        const fs::path log(std::u8string(path.begin(), path.end()));
        auto previous = log;
        previous += ".1";
        std::error_code error;
        fs::rename(log, previous, error);
        if (error) return "cannot keep the previous client log: " + error.message() + ". Check permissions and open readers";
        if (reopen(path)) return {};

        // The descriptor still writes to the previous file. Put its name back if no replacement has appeared.
        if (fs::symlink_status(log, error).type() == fs::file_type::not_found) {
            fs::rename(previous, log, error);
            if (error) return "cannot restore the client log after rotation: " + error.message();
        }
        return "cannot reopen the client log after rotation. Check the client directory permissions";
    }
};
#endif

} // namespace nexus
