// Functional test of the overlay's toggle (src/overlay_toggle.h): a real Unix socket in a directory of its own under
// /tmp (or a CI runner's own short TMPDIR: nexus::socketTempRoot). A request reaches the listener once, wakes it and is answered; the count is taken once; several requests count
// each; anything but the word counts nothing and is not answered; with no listener the request says that no window
// runs; a socket file left by a window that ended is replaced; the file goes with the listener.
//
// Usage: overlay_toggle_test

#include "socket_temp.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "overlay_toggle.h"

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

// Sends `text` to the socket at `path` and returns what comes back before the listener closes.
std::string raw(const std::string& path, const std::string& text) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.data(), path.size());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        if (fd >= 0) ::close(fd);
        return "(no connection)";
    }
    (void)!::write(fd, text.data(), text.size());
    ::shutdown(fd, SHUT_WR);
    std::string out;
    char buffer[64];
    for (;;) {
        const long n = ::read(fd, buffer, sizeof buffer);
        if (n <= 0) break;
        out.append(buffer, std::size_t(n));
    }
    ::close(fd);
    return out;
}

} // namespace

int main() {
    std::string dir = nexus::socketTempRoot() + "/nexus-toggle-XXXXXX";
    if (::mkdtemp(dir.data()) == nullptr) {
        std::fprintf(stderr, "overlay_toggle_test: cannot make a directory under %s: %s\n", nexus::socketTempRoot().c_str(),
                     std::strerror(errno));
        return 1;
    }
    const std::string path = overlayTogglePath(dir);
    CHECK(path == dir + "/toggle.sock");
    std::string why;

    // No window: the request says so, and how to start one.
    CHECK(!requestOverlayToggle(path, &why));
    CHECK(has(why, "no nexus window is running"));

    {
        std::atomic<int> wakes{0};
        auto listener = OverlayToggle::start(path, [&wakes] { ++wakes; }, &why);
        CHECK(listener != nullptr);
        if (!listener) {
            std::fprintf(stderr, "%s\n", why.c_str());
            return 1;
        }
        // Only the person's own programs reach it.
        struct stat st{};
        CHECK(::stat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 0077) == 0);
        CHECK(listener->take() == 0);

        // One request: answered, counted once, the window woken; the count is taken once.
        CHECK(requestOverlayToggle(path, &why));
        CHECK(wakes == 1);
        CHECK(listener->take() == 1);
        CHECK(listener->take() == 0);

        // Three before a take: three.
        for (int i = 0; i < 3; ++i) CHECK(requestOverlayToggle(path, &why));
        CHECK(wakes == 4 && listener->take() == 3);

        // Not the word: nothing counted, nothing answered, and the listener goes on.
        CHECK(raw(path, "show\n").empty());
        CHECK(raw(path, "").empty());
        CHECK(raw(path, "toggle").empty());        // cut short
        CHECK(wakes == 4 && listener->take() == 0);
        CHECK(raw(path, "toggle\n") == "ok\n");
        CHECK(listener->take() == 1);
    }
    // The listener gone: its file with it, and a request finds no window again.
    struct stat gone{};
    CHECK(::stat(path.c_str(), &gone) != 0);
    CHECK(!requestOverlayToggle(path, &why) && has(why, "no nexus window is running"));

    // A file left by a window that ended without removing it (a kill) is replaced.
    {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::memcpy(address.sun_path, path.data(), path.size());
        const int stale = ::socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK(::bind(stale, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0);
        ::close(stale);     // the file stays, and nothing listens
        CHECK(!requestOverlayToggle(path, &why) && has(why, "no nexus window is running"));
        std::atomic<int> wakes{0};
        auto listener = OverlayToggle::start(path, [&wakes] { ++wakes; }, &why);
        CHECK(listener != nullptr);
        CHECK(listener && requestOverlayToggle(path, &why) && listener->take() == 1);
    }

    // A path a socket's address cannot hold is refused with why, on both ends.
    const std::string deep = dir + "/" + std::string(120, 'd') + "/toggle.sock";
    CHECK(OverlayToggle::start(deep, [] {}, &why) == nullptr && has(why, "too long"));
    CHECK(!requestOverlayToggle(deep, &why) && has(why, "too long"));

    ::rmdir(dir.c_str());
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
