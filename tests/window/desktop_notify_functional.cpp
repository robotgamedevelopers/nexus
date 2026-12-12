// Functional test of the Linux window's notifications (src/desktop_notify.h) on a real bus: a private dbus-daemon,
// listening in this test's own directory, and a stand-in notification server on it that owns
// org.freedesktop.Notifications as GNOME's or mako's does. The daemon checks every message nexus sends (a malformed one
// ends nexus's connection, and the stand-in then hears nothing), and routes the server's replies and signals back.
// Checked: a post reaches the server with its title, body and default action; a click (ActionInvoked "default") comes
// back as that session's click and wakes the window; a second post replaces the first; a withdraw closes it; a launch
// error is a notice with no action. The daemon is the one this test started, stopped by its PID.
//
// Usage: desktop_notify_functional (in its own working directory; dbus-daemon on PATH, else it fails and says so)

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "desktop_notify.h"

extern char** environ;

using namespace nexus;
using nexus::dbus::BusMessage;
using nexus::dbus::MessageType;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using Clock = std::chrono::steady_clock;
constexpr auto kWait = std::chrono::seconds(3);  // every wait, so that a failing run ends inside its 30 s

// The stand-in notification server: a raw connection to the bus, read and written with nexus's own codec.
class Server {
public:
    bool open(const std::string& path) {
        sockaddr_un where{};
        where.sun_family = AF_UNIX;
        std::snprintf(where.sun_path, sizeof where.sun_path, "%s", path.c_str());
        // bind creates the pathname before listen accepts connections. Use the real client connection
        // as the readiness check. A failed connect needs a fresh descriptor for the next attempt.
        const auto until = Clock::now() + kWait;
        for (;;) {
            fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd_ < 0) return false;
            if (::connect(fd_, reinterpret_cast<sockaddr*>(&where), sizeof where) == 0) break;
            const int error = errno;
            ::close(fd_);
            fd_ = -1;
            if (error != ENOENT && error != ECONNREFUSED && error != EINTR) {
                std::fprintf(stderr, "desktop_notify_functional: connect to %s failed: %s\n",
                             path.c_str(), std::strerror(error));
                return false;
            }
            if (Clock::now() >= until) {
                std::fprintf(stderr, "desktop_notify_functional: no listener appeared within %lld s at %s: %s\n",
                             static_cast<long long>(kWait.count()), path.c_str(), std::strerror(error));
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const std::string auth = dbus::authLine(static_cast<unsigned long>(::getuid()));
        if (::write(fd_, auth.data(), auth.size()) != static_cast<ssize_t>(auth.size())) return false;
        std::string line;
        while (line.find("\r\n") == std::string::npos) {
            char c = 0;
            if (::read(fd_, &c, 1) != 1) return false;
            line.push_back(c);
        }
        if (line.compare(0, 3, "OK ") != 0) return false;
        if (::write(fd_, "BEGIN\r\n", 7) != 7) return false;
        BusMessage hello = toBus("Hello", "", "");
        if (!reply(send(hello))) return false;
        dbus::BodyWriter w;
        w.string("org.freedesktop.Notifications");
        w.u32(4);  // DO_NOT_QUEUE
        BusMessage name = toBus("RequestName", "su", w.bytes());
        const auto owned = reply(send(name));
        if (!owned) return false;
        std::uint32_t result = 0;
        // BodyReader borrows the message bytes. A conditional with a temporary string copies even a present body.
        dbus::BodyReader r(owned->body);
        return r.u32(result) && result == 1;  // PRIMARY_OWNER
    }

    // The next message that is not the bus's own (NameAcquired and the like), or none by the deadline.
    std::optional<BusMessage> next() {
        const auto until = Clock::now() + kWait;
        for (;;) {
            if (auto m = take()) {
                if (m->interface == "org.freedesktop.DBus" || m->sender == "org.freedesktop.DBus") continue;
                return m;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
            if (left <= 0) return std::nullopt;
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(left)) <= 0) return std::nullopt;
            char chunk[4096];
            const ssize_t n = ::read(fd_, chunk, sizeof chunk);
            if (n <= 0) return std::nullopt;
            buffer_.append(chunk, static_cast<std::size_t>(n));
        }
    }

    void answer(const BusMessage& call, const std::string& signature, const std::string& body) {
        BusMessage m;
        m.type = MessageType::Return;
        m.serial = ++serial_;
        m.replySerial = call.serial;
        m.destination = call.sender;
        m.signature = signature;
        m.body = body;
        write(m);
    }

    void signal(const std::string& member, const std::string& signature, const std::string& body) {
        BusMessage m;
        m.type = MessageType::Signal;
        m.serial = ++serial_;
        m.path = "/org/freedesktop/Notifications";
        m.interface = "org.freedesktop.Notifications";
        m.member = member;
        m.signature = signature;
        m.body = body;
        write(m);
    }

    ~Server() {
        if (fd_ >= 0) ::close(fd_);
    }

private:
    BusMessage toBus(const std::string& member, const std::string& signature, const std::string& body) {
        BusMessage m;
        m.type = MessageType::Call;
        m.destination = "org.freedesktop.DBus";
        m.path = "/org/freedesktop/DBus";
        m.interface = "org.freedesktop.DBus";
        m.member = member;
        m.signature = signature;
        m.body = body;
        return m;
    }
    std::uint32_t send(BusMessage m) {
        m.serial = ++serial_;
        write(m);
        return m.serial;
    }
    void write(const BusMessage& m) {
        const std::string bytes = dbus::encodeMessage(m);
        CHECK(::write(fd_, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
    }
    std::optional<BusMessage> take() {
        const auto length = dbus::messageLength(buffer_);
        if (!length || *length == 0 || buffer_.size() < *length) return std::nullopt;
        auto m = dbus::decodeMessage(std::string_view(buffer_).substr(0, *length));
        buffer_.erase(0, *length);
        return m;
    }
    // The bus's reply to call `serial`.
    std::optional<BusMessage> reply(std::uint32_t serial) {
        const auto until = Clock::now() + kWait;
        while (Clock::now() < until) {
            while (auto m = take()) {
                if ((m->type == MessageType::Return || m->type == MessageType::Error) && m->replySerial == serial)
                    return m->type == MessageType::Return ? m : std::nullopt;
            }
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, 1000) <= 0) continue;
            char chunk[4096];
            const ssize_t n = ::read(fd_, chunk, sizeof chunk);
            if (n <= 0) return std::nullopt;
            buffer_.append(chunk, static_cast<std::size_t>(n));
        }
        return std::nullopt;
    }

    int fd_ = -1;
    std::uint32_t serial_ = 0;
    std::string buffer_;
};

struct Notify {
    std::string summary, body;
    std::uint32_t replaces = 0;
    std::vector<std::string> actions;
    bool ok = false;
};

Notify readNotify(const std::optional<BusMessage>& m) {
    Notify n;
    if (!m || m->type != MessageType::Call || m->member != "Notify" || m->signature != "susssasa{sv}i") return n;
    dbus::BodyReader r(m->body);
    std::string app, icon;
    n.ok = r.string(app) && r.u32(n.replaces) && r.string(icon) && r.string(n.summary) && r.string(n.body) &&
        r.strings(n.actions) && app == "nexus";
    return n;
}

std::string idBody(std::uint32_t id) {
    dbus::BodyWriter w;
    w.u32(id);
    return w.bytes();
}

std::string actionBody(std::uint32_t id, const std::string& key) {
    dbus::BodyWriter w;
    w.u32(id);
    w.string(key);
    return w.bytes();
}

bool waitFor(const std::atomic<int>& count, int want) {
    const auto until = Clock::now() + kWait;
    while (count.load() < want && Clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return count.load() >= want;
}

pid_t startDaemon(const std::string& dir, const std::string& socket) {
    const std::string config = dir + "/bus.conf";
    std::FILE* f = std::fopen(config.c_str(), "w");
    if (!f) return -1;
    std::fprintf(f,
        "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
        "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
        "<busconfig><type>session</type><listen>unix:path=%s</listen><auth>EXTERNAL</auth>"
        "<policy context=\"default\"><allow send_destination=\"*\"/><allow receive_sender=\"*\"/>"
        "<allow own=\"*\"/></policy></busconfig>\n",
        socket.c_str());
    std::fclose(f);
    const std::string arg = "--config-file=" + config;
    char* argv[] = {const_cast<char*>("dbus-daemon"), const_cast<char*>(arg.c_str()), const_cast<char*>("--nofork"),
        const_cast<char*>("--nopidfile"), nullptr};
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    const int status = posix_spawnp(&pid, "dbus-daemon", &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (status != 0) {
        std::fprintf(stderr, "desktop_notify_functional: dbus-daemon could not be started (%s): this test needs it on "
            "PATH (Debian and Ubuntu: the dbus-daemon package)\n", std::strerror(status));
        return -1;
    }
    return pid;
}

} // namespace

int main() {
    // Relative to the working directory, which the daemon inherits: a socket's path has room for about 100 bytes, and
    // a build directory's absolute path can be longer.
    const std::string dir = "bus";
    ::mkdir(dir.c_str(), 0700);
    const std::string socket = dir + "/bus";
    ::unlink(socket.c_str());
    const pid_t daemon = startDaemon(dir, socket);
    if (daemon < 0) return 1;

    {
        Server server;
        if (!server.open(socket)) {
            std::fprintf(stderr, "desktop_notify_functional: could not open the notification server\n");
            ::kill(daemon, SIGTERM);
            ::waitpid(daemon, nullptr, 0);
            ::unlink(socket.c_str());
            return 1;
        }

        std::atomic<int> wakes{0};
        SessionBusNotices notices("unix:path=" + socket, "", [&wakes] { ++wakes; });

        // A post: the title, the body and the default action reach the server.
        notices.post(7, "Ada needs you", "Which branch?");
        auto call = server.next();
        Notify n = readNotify(call);
        CHECK(n.ok && n.replaces == 0 && n.summary == "Ada needs you" && n.body == "Which branch?");
        CHECK((n.actions == std::vector<std::string>{"default", "Show"}));
        if (call) server.answer(*call, "u", idBody(41));

        // The click: that session, and a wake.
        server.signal("ActionInvoked", "us", actionBody(41, "default"));
        CHECK(waitFor(wakes, 1));
        CHECK((notices.takeClicks() == std::vector<std::uint64_t>{7}));

        // A second post replaces the first (the click above was read after the answer, so the id is known).
        notices.post(7, "Ada finished", "Done.");
        call = server.next();
        n = readNotify(call);
        CHECK(n.ok && n.replaces == 41 && n.summary == "Ada finished");
        if (call) server.answer(*call, "u", idBody(41));
        server.signal("ActionInvoked", "us", actionBody(41, "default"));
        CHECK(waitFor(wakes, 2));
        CHECK((notices.takeClicks() == std::vector<std::uint64_t>{7}));

        // Withdrawn: the server is asked to close it.
        notices.withdraw(7);
        call = server.next();
        std::uint32_t closed = 0;
        CHECK(call && call->member == "CloseNotification" && dbus::BodyReader(call->body).u32(closed) && closed == 41);
        if (call) server.answer(*call, "", "");

        // A launch error: a notice with no action.
        notices.post(0, "nexus", "nexus: the overlay hotkey did not register");
        call = server.next();
        n = readNotify(call);
        CHECK(n.ok && n.actions.empty() && n.summary == "nexus");
    }

    ::kill(daemon, SIGTERM);
    int status = 0;
    ::waitpid(daemon, &status, 0);
    ::unlink(socket.c_str());
    if (failures != 0) {
        std::fprintf(stderr, "desktop_notify_functional: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("desktop_notify_functional: ok\n");
    return 0;
}
