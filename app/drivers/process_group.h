#pragma once

// Both halves of a POSIX driver spawn's process-group handshake (process_posix.cpp).
//
// The forked child calls setpgid on itself before exec and the parent calls setpgid(pid, pid), so the
// child leads a group of its own whichever runs first, and a group signal reaches it at once. A call
// answers:
//   0       done, or the other side had already done it;
//   EACCES  (the parent's call) the child already exec'd, after its own setpgid;
//   ESRCH   (the parent's call; macOS, FreeBSD) the child has also exited;
//   EINTR   ask again;
//   EPERM   (macOS) for a moment while the other side's setpgid is changing the child's group in the
//           kernel. Measured on macOS 27.3 under load: the parent's call 1 in 1,400 to 1 in 2,900
//           spawns, the child's 1 in 4,300; never when only the parent calls setpgid. Asked again it
//           answers 0, and the child does lead its own group.
// Anything else, or an EPERM that stays while the child is still not its own group's leader, is a
// child this spawn could not put in its own group.

#if !defined(_WIN32)
#include <cerrno>
#include <sys/types.h>

namespace nexus::app::drivers {

using SetGroupFn = int (*)(pid_t pid, pid_t pgid);  // ::setpgid, or a test's stand-in
using GroupOfFn = pid_t (*)(pid_t pid);             // the group pid leads: ::getpgid, or a stand-in
using BetweenAsksFn = void (*)();                   // run between EPERM asks, or nullptr for none

// How many times an EPERM is asked again. The moment it covers is the other side's own setpgid system
// call, which waits on nothing: one more ask saw it through every time it was measured.
inline constexpr int kChildGroupEpermAsks = 64;

// 0 once the child pid leads its own group (or did before it exec'd or exited), else the errno that
// says why not. Called by the parent with the child's pid, and by the child itself (between fork and
// exec) with its own: it makes only the calls it is given, so it is async-signal-safe when they are.
// The parent passes a yield as between_asks, so its asks cannot all pass in microseconds while the
// child is descheduled inside its own call; the child passes none (sched_yield is not on POSIX's
// async-signal-safe list).
inline int establish_child_group(pid_t pid, SetGroupFn set_group, GroupOfFn group_of,
                                 BetweenAsksFn between_asks = nullptr) {
    int eperm_asks = 0;
    for (;;) {
        if (set_group(pid, pid) == 0) return 0;
        const int err = errno;
        if (err == EINTR) continue;
        if (err == EACCES || err == ESRCH) return 0;
        if (err != EPERM) return err;
        if (group_of(pid) == pid) return 0;
        if (++eperm_asks >= kChildGroupEpermAsks) return EPERM;
        if (between_asks) between_asks();
    }
}

// What a look at a child that collects nothing says of it.
enum class ChildLook { Running, Exited, NotOurs };

// One step towards collecting a driver's exit, true once it is collected (or is no child of ours, and so was before). In
// this order alone: only a child a look found exited has its group killed, while it is a zombie and the group's number
// can be no other program's, and only then is collected. One that exits just after a look that found it running waits
// for the next: collected at once, its group would never be signalled, and what it left there would run on.
template <typename Look, typename KillGroup, typename Collect>
bool collect_exited_leader(Look look, KillGroup kill_group, Collect collect) {
    switch (look()) {
        case ChildLook::Running: return false;
        case ChildLook::NotOurs: return true;
        case ChildLook::Exited: break;
    }
    kill_group();
    return collect();
}

// For tests: every signal process_posix.cpp sends to a driver or its group (`target` negative) goes to `stand_in` in
// place of ::kill, until it is set back to nullptr.
void set_kill_for_test(int (*stand_in)(pid_t target, int sig));

} // namespace nexus::app::drivers
#endif
