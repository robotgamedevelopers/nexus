// The overlay's hotkey where the system gives a program none: Linux on Wayland, where no client can take a key globally
// and Prax's backend registers no hotkey (prAppHotkeyRegister answers NotSupported). There the key belongs to the
// desktop: its own shortcut (Alt-backtick, which `nexus server setup` binds on GNOME) runs `nexus --toggle`, and that
// asks the running window to do what the hotkey does. The GlobalShortcuts portal, where a desktop has it, is a second
// way to the same request (docs/roadmap.sexp).
//
// The request crosses on a socket in the window's home, `toggle.sock` (mode 0600, in a 0700 directory: only the person's
// own programs reach it). It carries nothing but the word: the window decides what a toggle does (overlay.h
// OverlayRules::hotkey), exactly as for a hotkey press, so there is no state here beyond the count of requests not yet
// taken. One window owns a client home (client_home.h claimClientHome), so one window owns the socket.

#pragma once

#include <functional>
#include <memory>
#include <string>

namespace nexus {

// <home>/toggle.sock.
std::string overlayTogglePath(const std::string& clientHome);

// The window's end. Listens on `path` from start() until destroyed, on a thread of its own; each request counts one
// toggle and calls `wake` (from that thread), and the window's thread takes the count.
class OverlayToggle {
public:
    // Null, with why, when the socket cannot be made. A socket file left by a window that ended is replaced.
    static std::unique_ptr<OverlayToggle> start(const std::string& path, std::function<void()> wake, std::string* why);
    virtual ~OverlayToggle() = default;
    // The requests since the last take.
    virtual unsigned take() = 0;
};

// `nexus --toggle`'s end: asks the window that listens on `path`, and waits for its answer. False with why (no window
// listens, or it did not answer within two seconds).
bool requestOverlayToggle(const std::string& path, std::string* why);

} // namespace nexus
