// Unit test of the Linux window's check for a Wayland session (src/wayland_session.h): the environment as strings and
// the sockets as a set of paths. No socket, no compositor, no clock.
//
// Usage: wayland_session_test

#include <cstdio>
#include <set>
#include <string>

#include "wayland_session.h"

using namespace nexus;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

} // namespace

int main() {
    std::set<std::string> sockets;
    std::set<std::string> asked;
    const auto there = [&](const std::string& path) {
        asked.insert(path);
        return sockets.count(path) != 0;
    };

    // A desktop session: WAYLAND_DISPLAY names a socket in the runtime directory.
    sockets = {"/run/user/1000/wayland-0"};
    CHECK(waylandMissing(nullptr, "wayland-0", "/run/user/1000", there).empty());
    // Unset, libwayland tries wayland-0 there.
    CHECK(waylandMissing(nullptr, nullptr, "/run/user/1000", there).empty());
    CHECK(waylandMissing("", "", "/run/user/1000", there).empty());
    // An absolute WAYLAND_DISPLAY needs no runtime directory.
    sockets = {"/tmp/sway/wayland-1"};
    CHECK(waylandMissing(nullptr, "/tmp/sway/wayland-1", nullptr, there).empty());
    // A connection handed over in WAYLAND_SOCKET: nothing to look for.
    asked.clear();
    CHECK(waylandMissing("5", nullptr, nullptr, there).empty());
    CHECK(asked.empty());

    // ssh into a machine with no desktop (amd-1, 2026-12-12): runtime directory there, no socket in it.
    sockets.clear();
    const std::string ssh = waylandMissing(nullptr, nullptr, "/run/user/1001", there);
    CHECK(has(ssh, "no Wayland session here") && has(ssh, "WAYLAND_DISPLAY is not set") &&
          has(ssh, "/run/user/1001/wayland-0") && has(ssh, "docs/setup.md"));
    CHECK(!has(ssh, "GPU"));
    // su: neither is set.
    const std::string su = waylandMissing(nullptr, nullptr, nullptr, there);
    CHECK(has(su, "WAYLAND_DISPLAY and XDG_RUNTIME_DIR are not set"));
    // A name with no runtime directory.
    CHECK(has(waylandMissing(nullptr, "wayland-1", "", there), "(XDG_RUNTIME_DIR is not set)"));
    // A name whose socket is gone (the compositor ended).
    const std::string gone = waylandMissing(nullptr, "wayland-1", "/run/user/1000", there);
    CHECK(has(gone, "WAYLAND_DISPLAY is wayland-1, and no socket is at /run/user/1000/wayland-1"));

    if (failures == 0) std::printf("wayland_session_test: all passed\n");
    return failures == 0 ? 0 : 1;
}
