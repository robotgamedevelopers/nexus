// Tests of the overlay's hotkey through the GlobalShortcuts portal (src/hotkey_portal.h).
//
// unit: the request path a Response comes on, and the desktops the portal is asked on (pure; no bus).
// functional: a private dbus-daemon in a directory of its own under /tmp, with no service files (nothing is activated),
// and a fake portal on it, in this process, over the same sd-bus table the window uses (src/dbus_linux.h). The window's
// end creates a session, binds `toggle` with Alt-backtick preferred, and counts each Activated of its own shortcut and
// session, and nothing else; with no portal on the bus it counts nothing and stops cleanly.
//
// Usage: hotkey_portal_test unit | functional DBUS_DAEMON

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dbus_linux.h"
#include "hotkey_portal.h"
#include "linux_hotkey.h"

extern char** environ;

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

int unit() {
    CHECK(portalRequestPath(":1.42", "nexus_7_create") ==
          "/org/freedesktop/portal/desktop/request/1_42/nexus_7_create");
    CHECK(portalRequestPath(":12.3.4", "t") == "/org/freedesktop/portal/desktop/request/12_3_4/t");
    CHECK(hotkeyDesktop(hotkeySession(nullptr, "instance", nullptr)) == HotkeyDesktop::Hyprland);
    CHECK(hotkeyDesktop(hotkeySession("", "", "socket")) == HotkeyDesktop::Sway);
    CHECK(hotkeyDesktop(hotkeySession("KDE", "instance", "socket")) == HotkeyDesktop::Kde);
    CHECK(hotkeyDesktop(hotkeySession(nullptr, nullptr, nullptr)) == HotkeyDesktop::Unset);
    CHECK(portalHotkeyWanted(nullptr));
    CHECK(!portalHotkeyWanted("ubuntu:gnome"));
    CHECK(!portalHotkeyWanted("kDe"));
    CHECK(portalHotkeyWanted("Hyprland:GNOME"));
    CHECK(portalHotkeyWanted("sway:KDE"));
    CHECK(!portalHotkeyWanted("GNOME:Hyprland"));
    CHECK(!portalHotkeyWanted("KDE"));
    CHECK(!portalHotkeyWanted("KDE:plasma"));
    CHECK(portalHotkeyWanted("KDE-like"));
    CHECK(portalHotkeyWanted("Hyprland"));
    CHECK(portalHotkeyWanted("sway:wlroots"));
    CHECK(!portalHotkeyWanted("GNOME"));
    CHECK(!portalHotkeyWanted("ubuntu:GNOME"));
    CHECK(!portalHotkeyWanted("GNOME:GNOME-Classic"));
    CHECK(portalHotkeyWanted("GNOME-Flashback-like"));
    return failures == 0 ? 0 : 1;
}

constexpr char kPath[] = "/org/freedesktop/portal/desktop";

// The fake portal: answers version, Register, CreateSession and BindShortcuts as xdg-desktop-portal does, and then
// sends Activated: twice for `toggle` on the session, once for another shortcut, once for another session.
struct Fake {
    const SdBusApi* b = nullptr;
    SdBus* bus = nullptr;
    std::string session;
    std::string trigger;     // the preferred trigger the window asked for
    std::atomic<bool> bound{false};
    std::atomic<bool> stop{false};

    static std::string token(const SdBusApi* b, SdBusMessage* m, const char* want) {
        std::string out;
        if (b->enterContainer(m, 'a', "{sv}") < 0) return out;
        const char* key = nullptr;
        while (b->enterContainer(m, 'e', "sv") > 0) {
            const char* value = nullptr;
            if (b->read(m, "s", &key) >= 0 && key && std::strcmp(key, want) == 0 && b->read(m, "v", "s", &value) >= 0)
                out = value ? value : "";
            else
                b->skip(m, "v");
            b->exitContainer(m);
        }
        b->exitContainer(m);
        return out;
    }

    static int handle(SdBusMessage* m, void* self, SdBusError*) {
        Fake& f = *static_cast<Fake*>(self);
        const SdBusApi* b = f.b;
        if (b->isMethodCall(m, "org.freedesktop.DBus.Properties", "Get"))
            return b->replyMethodReturn(m, "v", "u", 1u), 1;
        if (b->isMethodCall(m, "org.freedesktop.host.portal.Registry", "Register"))
            return b->replyMethodReturn(m, ""), 1;
        if (b->isMethodCall(m, "org.freedesktop.portal.GlobalShortcuts", "CreateSession")) {
            // The request's path holds the caller's unique name, as the portal makes it.
            const char* caller = b->getSender(m);
            f.window = caller ? caller : "";
            const std::string handle = token(b, m, "handle_token");
            b->replyMethodReturn(m, "o", portalRequestPath(f.window, handle).c_str());
            f.session = std::string(kPath) + "/session/x/fake";
            f.pendingCreate = handle;
            return 1;
        }
        if (b->isMethodCall(m, "org.freedesktop.portal.GlobalShortcuts", "BindShortcuts")) {
            const char* session = nullptr;
            b->read(m, "o", &session);
            // shortcuts a(sa{sv}): the one id, and its preferred_trigger.
            if (b->enterContainer(m, 'a', "(sa{sv})") >= 0) {
                while (b->enterContainer(m, 'r', "sa{sv}") > 0) {
                    const char* id = nullptr;
                    b->read(m, "s", &id);
                    f.trigger = token(b, m, "preferred_trigger");
                    b->exitContainer(m);
                }
                b->exitContainer(m);
            }
            b->skip(m, "s");
            const std::string handle = token(b, m, "handle_token");
            b->replyMethodReturn(m, "o", portalRequestPath(f.window, handle).c_str());
            f.pendingBind = handle;
            return 1;
        }
        return 0;
    }

    std::string unique, pendingCreate, pendingBind;

    void run() {
        SdBusSlot* slot = nullptr;
        if (b->openUser(&bus) < 0 || b->requestName(bus, "org.freedesktop.portal.Desktop", 0) < 0 ||
            b->addObject(bus, &slot, kPath, &Fake::handle, this) < 0) {
            std::fprintf(stderr, "the fake portal could not start\n");
            ++failures;
            return;
        }
        ready.store(true);
        while (!stop.load()) {
            while (b->process(bus, nullptr) > 0) {
            }
            // The Responses go after the replies, on the paths the window predicted from its unique name.
            if (!pendingCreate.empty()) {
                b->emitSignal(bus, requestPath(pendingCreate).c_str(), "org.freedesktop.portal.Request", "Response",
                    "ua{sv}", 0u, 1, "session_handle", "s", session.c_str());
                pendingCreate.clear();
            }
            if (!pendingBind.empty()) {
                b->emitSignal(bus, requestPath(pendingBind).c_str(), "org.freedesktop.portal.Request", "Response",
                    "ua{sv}", 0u, 1, "shortcuts", "a(sa{sv})", 1, "toggle", 1, "trigger_description", "s", "Alt+`");
                pendingBind.clear();
                const char* iface = "org.freedesktop.portal.GlobalShortcuts";
                b->emitSignal(bus, kPath, iface, "Activated", "osta{sv}", session.c_str(), "toggle", 1ull, 0);
                b->emitSignal(bus, kPath, iface, "Activated", "osta{sv}", session.c_str(), "other", 2ull, 0);
                b->emitSignal(bus, kPath, iface, "Activated", "osta{sv}", (std::string(kPath) + "/session/x/no").c_str(),
                    "toggle", 3ull, 0);
                b->emitSignal(bus, kPath, iface, "Activated", "osta{sv}", session.c_str(), "toggle", 4ull, 0);
                bound.store(true);
            }
            b->flush(bus);
            pollfd p{b->getFd(bus), short(b->getEvents(bus)), 0};
            ::poll(&p, 1, 50);
        }
        b->slotUnref(slot);
        b->flushCloseUnref(bus);
    }

    std::string requestPath(const std::string& handle) const { return portalRequestPath(window, handle); }
    std::string window;  // the window's unique name, from its CreateSession
    std::atomic<bool> ready{false};
};

// Starts dbus-daemon on a private socket in `dir`, from a config of its own with no service directories.
pid_t startBus(const std::string& daemon, const std::string& dir) {
    const std::string config = dir + "/session.conf";
    std::ofstream(config) << "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
        "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n<busconfig><type>session</type><listen>"
        "unix:path=" << dir << "/bus</listen><auth>EXTERNAL</auth><policy context=\"default\"><allow send_destination="
        "\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n";
    std::string arg = "--config-file=" + config;
    char* argv[] = {const_cast<char*>(daemon.c_str()), const_cast<char*>(arg.c_str()), const_cast<char*>("--nofork"),
        nullptr};
    pid_t pid = -1;
    if (::posix_spawn(&pid, daemon.c_str(), nullptr, nullptr, argv, environ) != 0) return -1;
    for (int i = 0; i < 100 && ::access((dir + "/bus").c_str(), F_OK) != 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return pid;
}

struct Counter {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned wakes = 0;
    void wake() {
        std::lock_guard<std::mutex> lock(mutex);
        ++wakes;
        changed.notify_all();
    }
    bool waitFor(unsigned n) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(10), [&] { return wakes >= n; });
    }
};

int functional(const std::string& daemon) {
    const char* root = std::getenv("TMPDIR"); // a runner's own job temp; /tmp is unwritable in its sandbox
    std::string dirTemplate = std::string(root != nullptr && root[0] == '/' ? root : "/tmp") + "/nexus-portal-XXXXXX";
    const char* dir = ::mkdtemp(dirTemplate.data());
    if (!dir) return std::fprintf(stderr, "mkdtemp failed\n"), 1;
    const pid_t bus = startBus(daemon, dir);
    CHECK(bus > 0);
    ::setenv("DBUS_SESSION_BUS_ADDRESS", (std::string("unix:path=") + dir + "/bus").c_str(), 1);
    std::string why;
    const SdBusApi* b = sdBus(&why);
    if (!b) {
        std::fprintf(stderr, "no sd-bus: %s\n", why.c_str());
        return 1;
    }

    // No portal on the bus: nothing is counted, and the object stops at once.
    {
        Counter counter;
        auto none = PortalHotkey::start([&] { counter.wake(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(none->take() == 0);
    }

    Fake fake;
    fake.b = b;
    std::thread portal([&] { fake.run(); });
    while (!fake.ready.load()) std::this_thread::sleep_for(std::chrono::milliseconds(10));

    Counter counter;
    auto hotkey = PortalHotkey::start([&] { counter.wake(); });
    CHECK(counter.waitFor(2));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));   // nothing more arrives
    CHECK(fake.bound.load());
    CHECK(fake.trigger == "ALT+grave");
    CHECK(hotkey->take() == 2);
    CHECK(hotkey->take() == 0);
    hotkey.reset();

    fake.stop.store(true);
    portal.join();
    ::kill(bus, SIGTERM);
    ::waitpid(bus, nullptr, 0);
    ::unlink((std::string(dir) + "/bus").c_str());
    ::unlink((std::string(dir) + "/session.conf").c_str());
    ::rmdir(dir);
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "unit") == 0) return unit();
    if (argc == 3 && std::strcmp(argv[1], "functional") == 0) {
        const int r = functional(argv[2]);
        if (r == 0) std::printf("hotkey_portal_test functional: ok\n");
        return r;
    }
    std::fprintf(stderr, "usage: hotkey_portal_test unit | functional DBUS_DAEMON\n");
    return 2;
}
