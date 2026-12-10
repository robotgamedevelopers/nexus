#include "hotkey_portal.h"

#include "dbus_linux.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace nexus {

namespace {

constexpr char kDestination[] = "org.freedesktop.portal.Desktop";
constexpr char kPath[] = "/org/freedesktop/portal/desktop";
constexpr char kInterface[] = "org.freedesktop.portal.GlobalShortcuts";
constexpr char kRequest[] = "org.freedesktop.portal.Request";
constexpr char kShortcut[] = "toggle";
constexpr char kDescription[] = "Show or hide nexus";
// The XDG shortcuts specification's form: modifiers, then the key's xkb keysym name.
constexpr char kTrigger[] = "ALT+grave";
// How long a call to the portal may take: the first one starts xdg-desktop-portal if it is not running yet.
constexpr std::uint64_t kCallMicroseconds = 25'000'000;

void note(const std::string& line) { std::fprintf(stderr, "nexus: the GlobalShortcuts portal: %s\n", line.c_str()); }

std::string errorText(const SdBusError& e, int r) {
    if (e.message) return e.message;
    if (e.name) return e.name;
    return std::strerror(r < 0 ? -r : r);
}

class Portal final : public PortalHotkey {
public:
    explicit Portal(std::function<void()> wake) : wake_(std::move(wake)) {
        if (::pipe2(stop_, O_CLOEXEC) != 0) stop_[0] = stop_[1] = -1;
        thread_ = std::thread([this] { run(); });
    }

    ~Portal() override {
        if (stop_[1] >= 0) {
            const char byte = 0;
            (void)!::write(stop_[1], &byte, 1);
        }
        thread_.join();
        if (stop_[0] >= 0) ::close(stop_[0]);
        if (stop_[1] >= 0) ::close(stop_[1]);
    }

    unsigned take() override { return pending_.exchange(0); }

private:
    // The bus's own: from here on, only this thread touches it.
    void run() {
        std::string why;
        b_ = sdBus(&why);
        if (b_ == nullptr) return note(why + "; the hotkey is the desktop shortcut's (nexus --toggle)");
        if (stop_[0] < 0) return note("no pipe to stop on; the hotkey is the desktop shortcut's (nexus --toggle)");
        int r = b_->openUser(&bus_);
        if (r < 0) return note(std::string("no session bus (") + std::strerror(-r) + "); the hotkey is the desktop shortcut's");
        if (begin()) loop();
        for (SdBusSlot* slot : {activated_, created_, bound_})
            if (slot) b_->slotUnref(slot);
        b_->flushCloseUnref(bus_);
    }

    bool begin() {
        SdBusError e;
        std::uint32_t version = 0;
        int r = b_->getPropertyTrivial(bus_, kDestination, kPath, kInterface, "version", &e, 'u', &version);
        if (r < 0) {
            note("this desktop's portal has none (" + errorText(e, r) + "); the hotkey is the desktop shortcut's "
                "(nexus --toggle)");
            b_->errorFree(&e);
            return false;
        }
        // A program outside a sandbox names itself to the portal, so that the desktop can say whose shortcut it binds
        // (xdg-desktop-portal 1.19 and later). An older portal has no registry, and goes on without the name.
        SdBusMessage* m = nullptr;
        if (b_->newMethodCall(bus_, &m, kDestination, kPath, "org.freedesktop.host.portal.Registry", "Register") >= 0 &&
            b_->append(m, "sa{sv}", "nexus", 0) >= 0) {
            SdBusError ignored;
            b_->call(bus_, m, kCallMicroseconds, &ignored, nullptr);
            b_->errorFree(&ignored);
        }
        if (m) b_->messageUnref(m);
        const char* unique = nullptr;
        if (b_->getUniqueName(bus_, &unique) < 0 || unique == nullptr) {
            note("the session bus gave no name; the hotkey is the desktop shortcut's");
            return false;
        }
        unique_ = unique;
        const std::string pid = std::to_string(::getpid());
        sessionToken_ = "nexus_" + pid;
        createToken_ = "nexus_" + pid + "_create";
        bindToken_ = "nexus_" + pid + "_bind";
        r = b_->matchSignal(bus_, &activated_, kDestination, kPath, kInterface, "Activated", &Portal::onActivated, this);
        if (r < 0) return note(std::string("could not watch Activated: ") + std::strerror(-r)), false;
        // The Response comes on the request's path, which is watched before the call so that none is missed.
        r = b_->matchSignal(bus_, &created_, kDestination, portalRequestPath(unique_, createToken_).c_str(), kRequest,
            "Response", &Portal::onCreated, this);
        if (r < 0) return note(std::string("could not watch its answer: ") + std::strerror(-r)), false;
        m = nullptr;
        r = b_->newMethodCall(bus_, &m, kDestination, kPath, kInterface, "CreateSession");
        if (r >= 0)
            r = b_->append(m, "a{sv}", 2, "handle_token", "s", createToken_.c_str(), "session_handle_token", "s",
                sessionToken_.c_str());
        if (r >= 0) r = b_->call(bus_, m, kCallMicroseconds, &e, nullptr);
        if (m) b_->messageUnref(m);
        if (r < 0) {
            note("CreateSession failed (" + errorText(e, r) + "); the hotkey is the desktop shortcut's");
            b_->errorFree(&e);
            return false;
        }
        return true;
    }

    void bind() {
        SdBusError e;
        int r = b_->matchSignal(bus_, &bound_, kDestination, portalRequestPath(unique_, bindToken_).c_str(), kRequest,
            "Response", &Portal::onBound, this);
        SdBusMessage* m = nullptr;
        if (r >= 0) r = b_->newMethodCall(bus_, &m, kDestination, kPath, kInterface, "BindShortcuts");
        if (r >= 0)
            r = b_->append(m, "oa(sa{sv})sa{sv}", session_.c_str(), 1, kShortcut, 2, "description", "s", kDescription,
                "preferred_trigger", "s", kTrigger, "", 1, "handle_token", "s", bindToken_.c_str());
        if (r >= 0) r = b_->call(bus_, m, kCallMicroseconds, &e, nullptr);
        if (m) b_->messageUnref(m);
        if (r < 0) note("BindShortcuts failed (" + errorText(e, r) + "); the hotkey is the desktop shortcut's");
        b_->errorFree(&e);
    }

    void loop() {
        for (;;) {
            int r;
            while ((r = b_->process(bus_, nullptr)) > 0) {
            }
            if (r < 0) return note(std::string("the session bus went (") + std::strerror(-r) + ")");
            if (bindDue_) {
                bindDue_ = false;
                bind();
                continue;
            }
            b_->flush(bus_);
            pollfd fds[2] = {{b_->getFd(bus_), short(b_->getEvents(bus_)), 0}, {stop_[0], POLLIN, 0}};
            int wait = -1;
            std::uint64_t until = 0;
            if (b_->getTimeout(bus_, &until) >= 0 && until != UINT64_MAX) {
                timespec now{};
                ::clock_gettime(CLOCK_MONOTONIC, &now);
                const std::uint64_t at = std::uint64_t(now.tv_sec) * 1'000'000 + std::uint64_t(now.tv_nsec) / 1000;
                wait = until <= at ? 0 : int((until - at + 999) / 1000);
            }
            if (::poll(fds, 2, wait) < 0 && errno != EINTR) return note(std::string("poll: ") + std::strerror(errno));
            if (fds[1].revents) return;
        }
    }

    // Reads a Response's code and enters its results; false (and the line) when the person or the desktop declined.
    bool response(SdBusMessage* m, const char* what) {
        std::uint32_t code = 2;
        if (b_->read(m, "u", &code) < 0 || code != 0) {
            note(std::string(what) + (code == 1 ? " was declined" : " failed") + "; the hotkey is the desktop shortcut's "
                "(nexus --toggle)");
            return false;
        }
        return b_->enterContainer(m, 'a', "{sv}") >= 0;
    }

    // Reads a variant's string (or object path) into `out`, or skips it.
    void variantString(SdBusMessage* m, std::string* out) {
        char type = 0;
        const char* contents = nullptr;
        if (b_->peekType(m, &type, &contents) >= 0 && type == 'v' && contents &&
            (std::strcmp(contents, "s") == 0 || std::strcmp(contents, "o") == 0)) {
            const char* value = nullptr;
            if (b_->enterContainer(m, 'v', contents) >= 0) {
                if (b_->read(m, contents, &value) >= 0 && value) *out = value;
                b_->exitContainer(m);
            }
            return;
        }
        b_->skip(m, "v");
    }

    static int onCreated(SdBusMessage* m, void* self, SdBusError*) {
        Portal& p = *static_cast<Portal*>(self);
        if (!p.response(m, "CreateSession")) return 0;
        const char* key = nullptr;
        while (p.b_->enterContainer(m, 'e', "sv") > 0) {
            if (p.b_->read(m, "s", &key) >= 0 && key && std::strcmp(key, "session_handle") == 0)
                p.variantString(m, &p.session_);
            else
                p.b_->skip(m, "v");
            p.b_->exitContainer(m);
        }
        if (p.session_.empty()) note("CreateSession gave no session; the hotkey is the desktop shortcut's");
        else p.bindDue_ = true;
        return 0;
    }

    static int onBound(SdBusMessage* m, void* self, SdBusError*) {
        Portal& p = *static_cast<Portal*>(self);
        if (!p.response(m, "BindShortcuts")) return 0;
        // results: shortcuts a(sa{sv}), each with the trigger_description the desktop gave it.
        std::string trigger;
        bool ours = false;
        const char* key = nullptr;
        while (p.b_->enterContainer(m, 'e', "sv") > 0) {
            if (p.b_->read(m, "s", &key) >= 0 && key && std::strcmp(key, "shortcuts") == 0 &&
                p.b_->enterContainer(m, 'v', "a(sa{sv})") >= 0) {
                if (p.b_->enterContainer(m, 'a', "(sa{sv})") >= 0) {
                    while (p.b_->enterContainer(m, 'r', "sa{sv}") > 0) {
                        const char* id = nullptr;
                        p.b_->read(m, "s", &id);
                        const bool toggle = id && std::strcmp(id, kShortcut) == 0;
                        ours = ours || toggle;
                        if (p.b_->enterContainer(m, 'a', "{sv}") >= 0) {
                            while (p.b_->enterContainer(m, 'e', "sv") > 0) {
                                const char* name = nullptr;
                                if (p.b_->read(m, "s", &name) >= 0 && toggle && name &&
                                    std::strcmp(name, "trigger_description") == 0)
                                    p.variantString(m, &trigger);
                                else
                                    p.b_->skip(m, "v");
                                p.b_->exitContainer(m);
                            }
                            p.b_->exitContainer(m);
                        }
                        p.b_->exitContainer(m);
                    }
                    p.b_->exitContainer(m);
                }
                p.b_->exitContainer(m);
            } else {
                p.b_->skip(m, "v");
            }
            p.b_->exitContainer(m);
        }
        if (!ours) note("the desktop bound no shortcut for nexus; the hotkey is the desktop shortcut's (nexus --toggle)");
        else note("bound: the hotkey is " + (trigger.empty() ? std::string("the one the desktop's settings give it") : trigger));
        return 0;
    }

    static int onActivated(SdBusMessage* m, void* self, SdBusError*) {
        Portal& p = *static_cast<Portal*>(self);
        const char* session = nullptr;
        const char* id = nullptr;
        std::uint64_t timestamp = 0;
        if (p.b_->read(m, "ost", &session, &id, &timestamp) < 0 || !session || !id) return 0;
        if (p.session_ != session || std::strcmp(id, kShortcut) != 0) return 0;
        p.pending_.fetch_add(1);
        p.wake_();
        return 0;
    }

    std::function<void()> wake_;
    std::atomic<unsigned> pending_{0};
    int stop_[2] = {-1, -1};
    const SdBusApi* b_ = nullptr;
    SdBus* bus_ = nullptr;
    SdBusSlot* activated_ = nullptr;
    SdBusSlot* created_ = nullptr;
    SdBusSlot* bound_ = nullptr;
    std::string unique_, sessionToken_, createToken_, bindToken_, session_;
    bool bindDue_ = false;
    std::thread thread_;
};

} // namespace

std::string portalRequestPath(const std::string& uniqueName, const std::string& token) {
    std::string sender = uniqueName.size() > 0 && uniqueName[0] == ':' ? uniqueName.substr(1) : uniqueName;
    for (char& c : sender)
        if (c == '.') c = '_';
    return std::string(kPath) + "/request/" + sender + "/" + token;
}

bool portalHotkeyWanted(const char* currentDesktop) {
    if (currentDesktop == nullptr) return true;
    const std::string list = currentDesktop;
    std::size_t at = 0;
    while (at <= list.size()) {
        const std::size_t end = list.find(':', at);
        const std::string name = list.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (name == "GNOME" || name == "KDE") return false;
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return true;
}

std::unique_ptr<PortalHotkey> PortalHotkey::start(std::function<void()> wake) {
    return std::make_unique<Portal>(std::move(wake));
}

} // namespace nexus
