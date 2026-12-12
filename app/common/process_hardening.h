#pragma once
// A process that holds secrets in memory for its whole life (the engine: every seat's vault secrets and seat private
// keys, as the shared redactor's needles; the broker host: the server's broker HMAC key) must not write them to disk
// in a core file when it crashes, and on Linux no other process of the same user may read its memory through
// /proc/<pid>/mem, /proc/<pid>/environ or ptrace. harden_secret_holding_process() closes both:
//  - the soft RLIMIT_CORE goes to 0 (only the soft limit, so a child, an AI's build, may raise its own again);
//  - Linux: PR_SET_DUMPABLE 0, which also stops a piped core_pattern (apport, systemd-coredump) that ignores the
//    rlimit, and makes /proc/<pid>/{mem,environ,maps} and ptrace refuse every non-root process. execve resets it,
//    so the children the engine starts are not affected.
// tools/secrets does the same for its exec (RLIMIT_CORE 0 before execve).
#include <string>

#if !defined(_WIN32)
#include <cerrno>
#include <sys/resource.h>
#endif
#if defined(__linux__)
#include <sys/prctl.h>
#endif

namespace nexus::app::common {

inline bool harden_secret_holding_process(std::string* why = nullptr) {
#if defined(_WIN32)
    (void)why;
    return true;
#else
    struct rlimit lim{};
    if (::getrlimit(RLIMIT_CORE, &lim) != 0) {
        if (why != nullptr) *why = "getrlimit(RLIMIT_CORE) failed: errno " + std::to_string(errno);
        return false;
    }
    if (lim.rlim_cur != 0) {
        lim.rlim_cur = 0;
        if (::setrlimit(RLIMIT_CORE, &lim) != 0) {
            if (why != nullptr) *why = "setrlimit(RLIMIT_CORE, 0) failed: errno " + std::to_string(errno);
            return false;
        }
    }
#if defined(__linux__)
    if (::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) {
        if (why != nullptr) *why = "prctl(PR_SET_DUMPABLE, 0) failed: errno " + std::to_string(errno);
        return false;
    }
#endif
    return true;
#endif
}

}  // namespace nexus::app::common
