// No core file of the v2 server holds a secret: it holds the vault's seat-key wrapping key, the unwrapped seat keys
// and every secret the redactor knows for its whole life (t-sp-later-vault). As in v1.0.80 (src/no_core.h, called
// first in nexus-server's and the window's main), each nexus-engine process turns core files off before it opens
// anything: RLIMIT_CORE 0, soft and hard, so no child raises it again; on Linux also PR_SET_DUMPABLE 0, which keeps
// other processes of the same user from reading its memory through ptrace or /proc. A program the engine starts
// gets dumpable back at its exec (the kernel resets it), so walled AIs are not affected. Windows has no core files.
#pragma once

#if !defined(_WIN32)
#include <sys/resource.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#endif

namespace nexus::app::engine {

// False when the system refused (the caller says so and goes on, as v1 does: a refusal leaves the process as it was).
inline bool no_core_dumps() noexcept {
#if defined(_WIN32)
    return true;
#else
    bool ok = true;
    struct rlimit none {};
    if (::setrlimit(RLIMIT_CORE, &none) != 0) ok = false;
#if defined(__linux__)
    if (::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) ok = false;
#endif
    return ok;
#endif
}

}  // namespace nexus::app::engine
