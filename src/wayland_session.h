// Whether the Linux window has a Wayland session to open in, asked before it starts: with none, Prax's Wayland backend
// cannot connect and the run ends NotSupported, which the window would word as "no GPU device to render with" (the
// first thing a person met running `nexus` over ssh or on a machine with no desktop, t-linux-papercuts 2026-12-12).
// Read as libwayland's wl_display_connect(NULL) reads it: WAYLAND_SOCKET (a connection already made) wins; else
// WAYLAND_DISPLAY names the socket, an absolute path or a name in XDG_RUNTIME_DIR, and with it unset, "wayland-0" there.

#pragma once

#include <functional>
#include <string>

namespace nexus {

// Empty when there is a Wayland socket to try; else why there is none, in words for the person, ending with what to
// do. `socketThere` says whether a path is a socket (a stat, in the window; a fake in the test). Null strings are unset.
std::string waylandMissing(const char* waylandSocket, const char* waylandDisplay, const char* runtimeDir,
                           const std::function<bool(const std::string&)>& socketThere);

} // namespace nexus
