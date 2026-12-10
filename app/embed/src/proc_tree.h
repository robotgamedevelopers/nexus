#pragma once

// Spawning a session's CLI so that every process it starts can be found and killed at stop, including one that
// leaves the process group (setsid, double fork).
//
// Linux: the CLI runs under a reaper, a fork of the host that marks itself PR_SET_CHILD_SUBREAPER. Every orphan in
// the tree reparents to the reaper instead of init, so the reaper's children are the whole tree. When the CLI exits,
// the reaper gets SIGTERM or the host dies, it kills its children until none is left (reaping each), then exits with
// the CLI's status. The tree cannot end the reaper first: the CLI runs in its own process group under a seccomp
// filter (inherited, irrevocable) that refuses kill/tkill/tgkill/rt_*sigqueueinfo to the reaper, kill to its group or
// to -1, and ptrace, and answers ENOSYS to pidfd_open and pidfd_send_signal. Nothing of the tree outlives the stop.
//
// macOS (no subreaper, no PID namespace): the walk finds the root's descendants by parent, every process it has seen
// during the session (track(), with its start time), the root's process group while the root is alive with its
// recorded start time, and every process whose exec-time environment carries the session's mark. Each pid is
// signalled only while its start time is the one the walk saw (stopped, re-checked, then killed), so a reused pid is
// never hit. For claude and codex the wall denies process-fork (part B's profile; both CLIs start and pass the
// game-only check with fork denied), so the tree is the CLI alone and nothing can leave it. What still escapes on
// macOS, for a harness the wall lets fork (agy, which cannot start a session yet): a process that double-forks
// between two walks, leaves the group and re-execs with its environment wiped.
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
    struct Member {
        pid_t pid;
        std::uint64_t start; // as the walk saw it: a pid is signalled only while its start time is still this
    };
    std::vector<Member> members(); // the session's live processes now, by every means the platform has

    std::string tag_;
    pid_t root_ = -1;
    pid_t root_pgid_ = -1;
    std::uint64_t root_start_ = 0;
    std::mutex mu_;
    std::map<pid_t, std::uint64_t> known_; // pid -> start time (macOS)
};

} // namespace nexus::embed
