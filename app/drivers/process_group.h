#pragma once

// The parent's half of a POSIX driver spawn's process-group handshake (process_posix.cpp).
//
// The forked child calls setpgid(0, 0) before exec and the parent calls setpgid(pid, pid), so the
// child leads a group of its own whichever runs first, and a group signal reaches it at once. The
// parent's call answers:
//   0       the parent did it, or the child already had;
//   EACCES  the child already exec'd (after its own setpgid);
//   ESRCH   (macOS, FreeBSD) the child has also exited;
//   EINTR   try again;
//   EPERM   (macOS) for a moment while the child's own setpgid(0, 0) is changing its group in the
//           kernel: on macOS 27.3 about 1 in 1,500 spawns under load, never when only the parent
//           calls setpgid; asked again, it answers 0, and the child does lead its own group.
// Anything else, or EPERM that stays while the child is still not its own group's leader, is a
// child this spawn could not put in its own group.

#if !defined(_WIN32)
#include <cerrno>
#include <sched.h>
#include <sys/types.h>

namespace nexus::app::drivers {

using SetGroupFn = int (*)(pid_t pid, pid_t pgid);  // ::setpgid, or a test's stand-in
using GroupOfFn = pid_t (*)(pid_t pid);             // ::getpgid, or a test's stand-in

// How many times an EPERM is asked again. The moment it covers is the child's own setpgid system
// call, which does not wait on anything: a few asks see it through (one did, every time measured).
inline constexpr int kChildGroupEpermAsks = 64;

// 0 once the child leads its own group (or did before it exec'd or exited), else the errno that
// says why not. Never sleeps; between EPERM asks it yields the CPU to the child.
inline int establish_child_group(pid_t pid, SetGroupFn set_group, GroupOfFn group_of) {
    int eperm_asks = 0;
    for (;;) {
        if (set_group(pid, pid) == 0) return 0;
        const int err = errno;
        if (err == EINTR) continue;
        if (err == EACCES || err == ESRCH) return 0;
        if (err != EPERM) return err;
        if (group_of(pid) == pid) return 0;
        if (++eperm_asks >= kChildGroupEpermAsks) return EPERM;
        (void)::sched_yield();
    }
}

} // namespace nexus::app::drivers
#endif
