#pragma once

// Spawning a session's CLI so that every process it starts can be found and killed at stop, including one that
// leaves the process group (setsid, double fork).
//
// Linux: the CLI runs under a reaper, a fork of the host that marks itself PR_SET_CHILD_SUBREAPER. Every orphan in
// the tree reparents to the reaper instead of init, so the reaper's children are the whole tree. When the CLI exits,
// the reaper gets SIGTERM or the host dies, it kills its children until none is left (reaping each), then exits with
// the CLI's status. The tree cannot end the reaper first: the CLI runs in its own process group (checked before exec:
// the CLI is never started in the reaper's) under a seccomp filter (inherited, irrevocable) that refuses
// kill/tkill/tgkill/rt_*sigqueueinfo to the reaper, kill to its group or to -1, process_vm_readv/writev and prlimit64
// on the reaper, setpgid into the reaper's group and ptrace, and answers ENOSYS to pidfd_open and pidfd_send_signal.
// kill(0, ...) needs no rule: no process of the tree can be in the reaper's group. The reaper is not dumpable, so the
// kernel refuses its memory (/proc/<reaper>/mem, which no syscall filter can see by path) to the tree whatever Yama's
// ptrace_scope; that holds against a tree without CAP_SYS_PTRACE, which is why the host must not run as root. Nothing
// of the tree outlives the stop.
//
// macOS (no subreaper, no PID namespace): the walk finds the root's descendants by parent, every process it has seen
// during the session (track(), with its start time), the root's process group while the root is alive with its
// recorded start time, and every process whose exec-time environment carries the session's mark. Each pid is
// signalled only while its start time is the one the walk saw (stopped, re-checked, then killed), so a reused pid is
// never hit. What escapes on macOS, for every harness: a process that double-forks between two walks, leaves the
// group and re-execs with its environment wiped. This library applies no wall and denies no fork itself; closing that
// gap is the host's wall's job (launch_wrap, part B), by denying process-fork to the CLI. Claude 2.1.341 and codex
// 0.153.4 start and pass the game-only check under (deny process-fork) (test_real_clis wraps them so), so the game-only
// profile can deny it for both; until a wall that does is applied, the residual above holds for them too.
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
