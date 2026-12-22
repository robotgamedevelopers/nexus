// The production window carries no stand-in authenticator (audit 01, the low finding on AutoUnlockAuth).
//
// The desktop client asks for no separate nexus unlock (AGENTS.md, "Access to the client"), so the window's client
// lock is off. The authenticator behind it is the platform's, which answers Unavailable until a native prompt is
// attached: if anything ever turned the lock on, an unlock would be refused, never granted by itself. A stand-in that
// grants every request belongs to the test fixtures only.
//
// No real time: every lock call takes its time as an argument. No sockets, no files: the window engine is only
// constructed, never opened.
#include "engine/engine.h"

#include <cstdio>
#include <cstdlib>

namespace {

int g_failed = 0;
int g_checks = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

void test_lock_off_by_default() {
    nexus::app::engine::UnifiedWindowEngine window{nexus::app::engine::EngineConfig{}};
    const auto& lock = window.shell().client_lock();
    check(!lock.enabled(), "the client lock is off, as the owner's rule says");
    check(lock.draws_content(), "with the lock off the window draws its content");
}

void test_enabled_lock_is_never_granted_by_itself() {
    using nexus::app::window::ClientLock;
    using nexus::app::window::LockReason;
    using nexus::app::window::LockState;
    nexus::app::engine::UnifiedWindowEngine window{nexus::app::engine::EngineConfig{}};
    auto& shell = window.shell();
    shell.client_lock() = ClientLock(60.0, true);
    check(shell.client_lock().state() == LockState::Locked, "an enabled lock starts locked");
    const auto attempt = shell.request_unlock(10.0);
    check(attempt != 0u, "an unlock attempt is made");
    check(shell.client_lock().state() == LockState::Locked, "no authenticator in the window grants an unlock by itself");
    check(!shell.client_lock().draws_content(), "the content stays hidden");
    check(shell.client_lock().reason() == LockReason::Unavailable,
          "the platform authenticator answers Unavailable with no native prompt attached");
}

}  // namespace

int main() {
    test_lock_off_by_default();
    test_enabled_lock_is_never_granted_by_itself();
    std::printf("engine_window_lock_default: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
