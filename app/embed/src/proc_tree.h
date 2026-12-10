#pragma once

// Spawning a session's CLI so that every process it starts can be found and killed at stop, including one that
// leaves the process group (setsid, double fork).
//
// Linux: the CLI runs under a reaper, a fork of the launcher that marks itself PR_SET_CHILD_SUBREAPER. Every orphan in
// the tree reparents to the reaper instead of init, so the reaper's children are the whole tree. When the CLI exits
// or the reaper gets SIGTERM, it kills its children until none is left (reaping each), then exits with the CLI's
// status. When the launcher dies the reaper sees its parent change and ends the tree the same way.
//
// macOS (no subreaper): the CLI is spawned directly in a new process group, and the session is found by a tree walk:
// the CLI's descendants (proc_listallpids, by parent), every process the walk has seen during the session (track(),
// called while it runs, with its start time so a reused pid is never killed), the process group, and every process
// whose environment carries the session's mark (NEXUS_EMBED_SESSION=<tag>). An orphan reparented to launchd keeps the
// mark unless it rewrites its own environment: that residual is the wall's (part B forbids fork on macOS).
//
// Both: kill_all() stops then kills in passes until a pass finds nothing alive, or a bounded number of passes.

#include "process.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <sys/types.h>

namespace nexus::embed {

using app::drivers::HarnessLaunchSpec;
using app::drivers::ProcessHandle;
using app::drivers::Status;

inline constexpr const char* kSessionMarkVar = "NEXUS_EMBED_SESSION";

class TreeProcessHost final : public app::drivers::ProcessHost {
public:
    explicit TreeProcessHost(std::string tag) : tag_(std::move(tag)) {}

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override;

    // Notes the session's current descendants (macOS; a no-op where the reaper holds the tree).
    void track();
    // Kills every process of the session; returns how many were still alive after the last pass (0: all gone).
    std::size_t kill_all(int max_passes = 50);
    // The session's processes still alive (not zombies), for tests and the stop's report.
    std::vector<pid_t> alive();

    const std::string& tag() const { return tag_; }
    pid_t root() const { return root_; }

private:
    std::vector<pid_t> members(); // the session's live processes now, by every means the platform has

    std::string tag_;
    pid_t root_ = -1;
    pid_t root_pgid_ = -1;
    std::mutex mu_;
    std::map<pid_t, std::uint64_t> known_; // pid -> start time (macOS)
};

} // namespace nexus::embed
