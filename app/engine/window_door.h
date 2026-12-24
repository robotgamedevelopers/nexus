// The server's door for windows on other machines (roadmap row 4.9; port piece R): what `nexus-server new` and the
// server's half of the link are in v1.0.80 (src/server/server.cpp, src/link/mosh_link.h).
//
// A window reaches its server over ssh once: ssh runs `core link` there (core/supervisor/cli.cpp), which asks this door
// for a session on the socket in the server's own directory and prints the one line it answers, NEXUS CONNECT with a
// port and a key. The window then speaks UDP to that port, and ssh is not used again.
//
//   - Who may ask: the person's own login on this machine, which is who ssh made the window (platform::Listener takes no
//     other user). The wall of an AI that is not the admin lets it reach no socket in this directory (app/wall/policy.cpp);
//     the admin AI runs as the person, without one, and can do here what the person can. A session carries no
//     name of a person or an AI and no grant: what it may do is what core's own window may.
//   - A session is one window's: a key of its own, made here, held in memory alone and said once on that line; a port
//     of its own, bound on the one address the window will send to, never on every interface.
//   - It ends when its window ends it, when the same window asks for another, or when its window has been silent for
//     kWindowSilentMs: a window that comes back after that asks for a new one.
//
// Nothing here waits: pump() takes what has come, on the server's one loop.
#pragma once

#include "app/engine/ssp_sync_bridge.h"
#include "core/link/link.h"
#include "core/platform/platform.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::engine {

class UnifiedServerEngine;

// v1.0.80 src/link/mosh_link.h kServerSilentMs.
inline constexpr std::int64_t kWindowSilentMs = 30'000;

// The door's place in the server's directory.
std::string window_door_path(const std::string& state_dir);
// A window's name for itself, one a launch: 1 to 64 letters, digits and hyphens (v1's validClientId).
bool window_client_ok(const std::string& client);

class WindowDoor {
public:
    explicit WindowDoor(UnifiedServerEngine& engine, core::link::Clock& clock = core::link::system_clock());
    ~WindowDoor();
    WindowDoor(const WindowDoor&) = delete;
    WindowDoor& operator=(const WindowDoor&) = delete;

    core::platform::Status open(const std::string& state_dir);
    void pump();
    // Tells each window its session is over, so that it asks the next server at once, and closes the door.
    void close();

    std::size_t windows() const noexcept { return linked_.size(); }
    // What a wait of the server's loop is woken by, and how long it may be while a window is linked.
    std::vector<std::intptr_t> sockets() const;
    int wait_ms(int most) const;

private:
    struct Caller;
    struct Linked;
    // The answer to one request line, a CONNECT line or an ERROR one.
    std::string answer(const std::string& line);
    core::platform::Status link(const std::string& address, const std::string& client, std::string& connect);
    void drop(std::size_t index);
    static void say_goodbye(Linked& window);

    UnifiedServerEngine& engine_;
    core::link::Clock& clock_;
    core::platform::Listener listener_;
    bool open_ = false;
    std::vector<std::unique_ptr<Caller>> callers_;
    std::vector<std::unique_ptr<Linked>> linked_;
};

}  // namespace nexus::app::engine
