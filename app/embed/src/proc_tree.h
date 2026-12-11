#pragma once

// Spawning a session's CLI so that every process it starts can be found and killed at stop, including one that
// leaves the process group (setsid, double fork).
//
// ---- Threat model (Linux): how one process can reach another of the same uid, and what closes each route ----
//
// The tree (the CLI and everything it starts, the seccomp filter below on every one of them) must not be able to end,
// stop, slow, starve or get the OOM killer to pick the reaper, nor reach the host's memory. Every route below was
// read in the Linux 7.0 sources; "same uid" is the kernel's whole check unless another is named.
//
//   Signals by pid (kernel/signal.c kill_ok_by_cred: same uid)
//     kill(pid)                         filter: EPERM for the reaper, -reaper (its group) and -1
//     kill(0), setpgid                  the CLI is in a session of its own (setsid), so no process of the tree shares
//                                       or can join the reaper's group (setpgid across sessions: EPERM; the filter
//                                       also refuses setpgid into it)
//     tkill, tgkill, rt_sigqueueinfo,   filter: EPERM aimed at the reaper (tgkill and rt_tgsigqueueinfo with a tgid
//     rt_tgsigqueueinfo                 of 0 or less are EINVAL in the kernel)
//     pidfd_open, pidfd_send_signal     filter: ENOSYS (a /proc/<pid> directory is a pidfd to pidfd_send_signal, so it
//                                       cannot be filtered by target); clone3's pidfds name only the caller's children
//     timer_create SIGEV_THREAD_ID      kernel: good_sigevent takes only a thread of the caller's own process
//     mq_notify, F_NOTIFY, F_SETLEASE   kernel: the owner is the caller itself
//     exit_signal, PR_SET_PDEATHSIG     kernel: to the parent / to the caller; CLONE_PARENT cannot choose the signal,
//                                       reparenting resets it to SIGCHLD, which the reaper ignores
//   Signals by file owner (fs/fcntl.c send_sigio, sigio_perm: same uid; the owner may be a pid or a group)
//     fcntl F_SETOWN, F_SETOWN_EX,      filter: EPERM whatever the target (F_SETOWN_EX and the ioctls pass the target
//     F_SETSIG, F_SETFL|O_ASYNC;        by pointer, which seccomp cannot read). With no owner and no O_ASYNC there is
//     ioctl FIOSETOWN, SIOCSPGRP,       no SIGIO and no SIGURG; a terminal's fasync would take the foreground group as
//     FIOASYNC                          owner, and needs O_ASYNC too
//   Terminal (drivers/tty: tiocspgrp needs the caller's controlling tty and a group of its session)
//     TIOCSPGRP, TIOCSTI                filter: EPERM; and the tree has no controlling tty (setsid). TIOCSCTTY takes
//                                       only a tty with no session (or CAP_SYS_ADMIN): its own, in its own session
//   Slowing and starving (kernel/sys.c set_one_prio_perm, sched check_same_owner, block/blk-ioc.c: same uid)
//     setpriority, ioprio_set           filter: only who 0 with PRIO_PROCESS/PRIO_PGRP (IOPRIO_WHO_PROCESS/_PGRP): the
//                                       caller or its own group; PRIO_USER and IOPRIO_WHO_USER refused
//     sched_setscheduler, _setparam,    filter: only pid 0, the caller (a thread's own tid is refused too: seccomp
//     _setattr, _setaffinity            cannot tell it; claude 2.1.330 and codex 0.153.4 run under it)
//     prlimit64                         filter: only pid 0
//     raising its own priority          kernel: needs CAP_SYS_NICE, or RLIMIT_NICE / RLIMIT_RTPRIO, which the CLI
//                                       starts with at 0
//     /proc/<pid>/autogroup,            the reaper's /proc files are root's (it is not dumpable); timerslack_ns of
//     timerslack_ns, oom_score_adj      another process also needs CAP_SYS_NICE
//     cgroup.procs, cgroup.freeze,      not a call the filter can see (open and write). Under a user-delegated cgroup
//     cgroup.kill, cpu.max              (cgroup_procs_write_permission: write access to the common ancestor) the tree
//                                       could move the reaper to a frozen or starved cgroup: the wall's (part B; the
//                                       tree writes only its session directory). See the roadmap row
//                                       v2-embed-reaper-ns
//     exhausting pids, files, memory    the reaper never gives up: a pass that cannot read /proc is tried again, with
//                                       backoff; limits on the tree are the wall's (part B)
//   The OOM killer (mm/oom_kill.c oom_badness: resident pages, swap and page tables, plus oom_score_adj)
//     the reaper is a small program of its own (src/reaper/reaper.c, run from a memfd), not a fork of the host, and
//     the CLI starts at oom_score_adj 1000, which the tree cannot lower (CAP_SYS_RESOURCE), so the tree goes first
//   Memory and tracing
//     ptrace                            filter: EPERM, every target
//     process_vm_readv/writev           filter: EPERM, every target (the host's memory too)
//     /proc/<pid>/mem, pidfd_getfd,     kernel: ptrace access, refused for the reaper (not dumpable) whatever Yama
//     process_madvise, move_pages       says; for the host, by Yama ptrace_scope 1 or more, or a non-dumpable host
//                                       (nexus_host.h's requirements)
//     perf_event_open, io_uring_*       filter: ENOSYS (perf's sigtrap signals another task; io_uring runs calls the
//                                       filter never sees)
//   The host
//     kill(host) and the like           not refused: the host's death ends the tree (the reaper watches its parent). A
//                                       denial of service, not an escape; the wall may deny it
//   Outside the fork tree
//     spawners reached by IPC           systemd-run --user over D-Bus, at, cron, ssh to localhost: a process they start
//                                       was never the reaper's. The wall's (part B: no user bus, no ssh)
//
// All of it holds only against a tree without CAP_SYS_PTRACE, CAP_KILL or CAP_SYS_NICE: the host must not run as root.
// A denylist is closed only route by route; a PID namespace or a delegated cgroup v2 closes these classes whole, and is
// the roadmap's (v2-embed-reaper-ns).
//
// ---- How it works ----
//
// Linux: the CLI runs under nexus-reaper (src/reaper/reaper.c), a small program libnexus carries and runs from a
// sealed memfd. It marks itself PR_SET_CHILD_SUBREAPER and not dumpable, keeps no host descriptor (fds 0 to 2 become
// /dev/null; the CLI gets stdin, stdout, the host's stderr and the descriptors the launch keeps, nothing else), and
// starts the CLI in a session of its own, at oom_score_adj 1000, under the filter. Every orphan in the tree reparents
// to the reaper instead of init. When the CLI exits, the reaper gets SIGTERM or the host dies, it kills every
// descendant it has, each pass the whole tree from one /proc snapshot (by parent), each process through a pidfd checked
// against the start time the snapshot saw, until none is left, with no bound on passes (backoff from 1 ms to 100 ms),
// then exits with the CLI's status.
//
// macOS (no subreaper, no PID namespace): the walk finds the root's descendants by parent, every process it has seen
// during the session (track(), with its start time), the root's process group while the root is alive with its
// recorded start time, and every process whose exec-time environment carries the session's mark. Each pid is
// signalled only while its start time is the one the walk saw (stopped, re-checked, then killed), so a reused pid is
// never killed; one reused between the first check and the stop is stopped and let go again (SIGCONT). What escapes
// on macOS, for every harness: a process that double-forks between two walks, leaves the group and re-execs with its
// environment wiped. This library applies no wall and denies no fork itself; closing that gap is the host's wall's job
// (launch_wrap, part B), by denying process-fork to the CLI. Claude 2.1.341 and codex 0.153.4 start and pass the
// game-only check under (deny process-fork) (test_real_clis wraps them so), so the game-only profile can deny it for
// both; until a wall that does is applied, the residual above holds for them too.
//
// Both: kill_all() kills in passes until a pass finds nothing alive, or a bounded number of passes (on Linux each
// process through a start-checked pidfd, the reaper last; on macOS stopped, re-checked, then killed). No process of
// the fork tree outlives the stop by a route above; processes started over IPC are outside it (see above).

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
