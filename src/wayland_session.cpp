#include "wayland_session.h"

namespace nexus {

std::string waylandMissing(const char* waylandSocket, const char* waylandDisplay, const char* runtimeDir,
                           const std::function<bool(const std::string&)>& socketThere) {
    if (waylandSocket != nullptr && *waylandSocket != '\0') return {};
    const bool named = waylandDisplay != nullptr && *waylandDisplay != '\0';
    const std::string name = named ? waylandDisplay : "wayland-0";
    const std::string todo = ": the window runs in a Wayland desktop session, so start it from a terminal there (or "
                             "log in to one, whose login item starts it); a machine with no desktop runs the server "
                             "only (docs/setup.md, Linux)";
    std::string path;
    if (name.front() == '/') {
        path = name;
    } else if (runtimeDir == nullptr || *runtimeDir == '\0') {
        return std::string("no Wayland session here (") + (named ? "" : "WAYLAND_DISPLAY and ") +
               "XDG_RUNTIME_DIR " + (named ? "is" : "are") + " not set)" + todo;
    } else {
        path = std::string(runtimeDir) + "/" + name;
    }
    if (socketThere(path)) return {};
    const std::string display = named ? "WAYLAND_DISPLAY is " + name : std::string("WAYLAND_DISPLAY is not set");
    return "no Wayland session here (" + display + ", and no socket is at " + path + ")" + todo;
}

} // namespace nexus
