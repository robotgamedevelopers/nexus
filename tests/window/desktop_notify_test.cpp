// Unit test of the Linux window's notifications (src/desktop_notify.h), over a fake bus: the messages are bytes in a
// list, and the bus's answers are messages handed to receive(). No socket, no bus, no clock. The wire itself, against a
// real dbus-daemon, is desktop_notify_functional.cpp's.
//
// Usage: desktop_notify_test

#include <cstdio>
#include <string>
#include <vector>

#include "desktop_notify.h"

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

struct FakeBus {
    std::vector<BusMessage> sent;
    std::vector<std::string> said;
    DesktopNotices notices{[this](const std::string& bytes) {
                               const auto length = dbus::messageLength(bytes);
                               CHECK(length && *length == bytes.size());
                               const auto message = dbus::decodeMessage(bytes);
                               CHECK(message.has_value());
                               if (message) sent.push_back(*message);
                           },
        [this](const std::string& line) { said.push_back(line); }};

    BusMessage last() const { return sent.empty() ? BusMessage{} : sent.back(); }

    // The service's answer to call `serial`: the notice's id.
    bool answer(std::uint32_t serial, std::uint32_t id) {
        BusMessage reply;
        reply.type = MessageType::Return;
        reply.serial = 900 + serial;
        reply.replySerial = serial;
        reply.signature = "u";
        dbus::BodyWriter w;
        w.u32(id);
        reply.body = w.bytes();
        return notices.receive(reply);
    }
    bool signal(const std::string& member, std::uint32_t id, const std::string& key) {
        BusMessage s;
        s.type = MessageType::Signal;
        s.serial = 77;
        s.path = "/org/freedesktop/Notifications";
        s.interface = "org.freedesktop.Notifications";
        s.member = member;
        dbus::BodyWriter w;
        w.u32(id);
        if (member == "ActionInvoked") {
            s.signature = "us";
            w.string(key);
        } else {
            s.signature = "uu";
            w.u32(2);
        }
        s.body = w.bytes();
        return notices.receive(s);
    }
};

struct Notify {
    std::string app, icon, summary, body;
    std::uint32_t replaces = 0;
    std::vector<std::string> actions;
    std::vector<dbus::BodyWriter::Variant> hints;
    std::uint32_t timeout = 0;
    bool ok = false;
};

Notify readNotify(const BusMessage& m) {
    Notify n;
    if (m.type != MessageType::Call || m.member != "Notify" || m.signature != "susssasa{sv}i" ||
        m.destination != "org.freedesktop.Notifications" || m.path != "/org/freedesktop/Notifications" ||
        m.interface != "org.freedesktop.Notifications")
        return n;
    dbus::BodyReader r(m.body);
    n.ok = r.string(n.app) && r.u32(n.replaces) && r.string(n.icon) && r.string(n.summary) && r.string(n.body) &&
        r.strings(n.actions) && r.variants(n.hints) && r.u32(n.timeout);
    return n;
}

std::uint32_t closedId(const BusMessage& m) {
    if (m.type != MessageType::Call || m.member != "CloseNotification" || m.signature != "u") return 0;
    std::uint32_t id = 0;
    dbus::BodyReader r(m.body);
    return r.u32(id) ? id : 0;
}

void messagesRoundTrip() {
    BusMessage m;
    m.type = MessageType::Error;
    m.flags = 1;
    m.serial = 12;
    m.replySerial = 7;
    m.path = "/a/b";
    m.interface = "x.y";
    m.member = "M";
    m.errorName = "x.y.Error";
    m.destination = ":1.4";
    m.sender = "org.freedesktop.DBus";
    m.signature = "su";
    dbus::BodyWriter w;
    w.string("why");
    w.u32(5);
    m.body = w.bytes();
    const std::string bytes = dbus::encodeMessage(m);
    CHECK(dbus::messageLength(bytes) == bytes.size());
    const auto back = dbus::decodeMessage(bytes);
    CHECK(back.has_value());
    if (back) {
        CHECK(back->type == MessageType::Error && back->flags == 1 && back->serial == 12 && back->replySerial == 7);
        CHECK(back->path == "/a/b" && back->interface == "x.y" && back->member == "M");
        CHECK(back->errorName == "x.y.Error" && back->destination == ":1.4" && back->sender == "org.freedesktop.DBus");
        CHECK(back->signature == "su" && back->body == m.body);
    }
    // The fixed header is 16 bytes; less is "not yet", never a message.
    CHECK(dbus::messageLength(bytes.substr(0, 15)) == std::size_t(0));
    // Big-endian, another version, or a length past the protocol's limit: no message.
    std::string big = bytes;
    big[0] = 'B';
    CHECK(!dbus::messageLength(big).has_value());
    std::string version = bytes;
    version[3] = '\2';
    CHECK(!dbus::messageLength(version).has_value());
    std::string huge = bytes;
    huge[7] = '\x7f';
    CHECK(!dbus::messageLength(huge).has_value());
    // Cut short or with a byte too many: not decoded.
    CHECK(!dbus::decodeMessage(bytes.substr(0, bytes.size() - 1)).has_value());
    CHECK(!dbus::decodeMessage(bytes + "x").has_value());
    // A string field whose nul is missing: not decoded.
    std::string broken = bytes;
    const std::size_t at = broken.find("/a/b");
    broken[at + 4] = 'z';
    CHECK(!dbus::decodeMessage(broken).has_value());
}

// A header with only a member: the field's code, signature and string, padded so the body starts at a multiple of 8.
void headerLayout() {
    BusMessage m;
    m.type = MessageType::Call;
    m.serial = 1;
    m.member = "Hi";
    const std::string bytes = dbus::encodeMessage(m);
    const std::string want = std::string("l\1\0\1", 4) + std::string("\0\0\0\0", 4) + std::string("\1\0\0\0", 4) +
        std::string("\13\0\0\0", 4) + std::string("\3\1s\0", 4) + std::string("\2\0\0\0Hi\0", 7) + std::string(5, '\0');
    CHECK(bytes == want);
}

void bodyLayout() {
    // as: the length counts the strings, not the padding before the first; a{sv} empty still pads to 8.
    dbus::BodyWriter w;
    w.byte(1);
    w.strings({"a", "bc"});
    w.stringVariants({});
    w.i32(-1);
    const std::string want = std::string("\1\0\0\0", 4) + std::string("\17\0\0\0", 4) + std::string("\1\0\0\0a\0\0\0", 8) +
        std::string("\2\0\0\0bc\0", 7) + std::string("\0", 1) + std::string("\0\0\0\0", 4) + std::string("\0\0\0\0", 4) +
        std::string("\xff\xff\xff\xff", 4);
    CHECK(w.bytes() == want);
    dbus::BodyWriter d;
    d.stringVariants({{"k", "v"}});
    // The length, padding to 8, then the entry: "k", the variant's signature "s", padding to 4, "v".
    const std::string wantDict = std::string("\22\0\0\0", 4) + std::string(4, '\0') + std::string("\1\0\0\0k\0", 6) +
        std::string("\1s\0", 3) + std::string(3, '\0') + std::string("\1\0\0\0v\0", 6);
    CHECK(d.bytes() == wantDict);
    // A reader stops at the end and stays stopped.
    dbus::BodyReader r(std::string("\1\0\0", 3));
    std::uint32_t value = 0;
    CHECK(!r.u32(value));
    std::string text;
    CHECK(!r.string(text));
}

void addresses() {
    bool abstract = true;
    CHECK(dbus::sessionBusPath("unix:path=/run/user/1000/bus", "/x", &abstract) == "/run/user/1000/bus" && !abstract);
    CHECK(dbus::sessionBusPath("unix:abstract=/tmp/dbus-AbC,guid=12", "", &abstract) == "/tmp/dbus-AbC" && abstract);
    CHECK(dbus::sessionBusPath("tcp:host=h,port=1;unix:guid=9,path=/a%2cb%3Bc", "", &abstract) == "/a,b;c" && !abstract);
    CHECK(dbus::sessionBusPath("", "/run/user/7", &abstract) == "/run/user/7/bus" && !abstract);
    CHECK(dbus::sessionBusPath("tcp:host=h", "", &abstract).empty());
    CHECK(dbus::authLine(1000) == std::string("\0AUTH EXTERNAL 31303030\r\n", 25));
}

void connectedSaysHelloFirst() {
    FakeBus bus;
    bus.notices.connected();
    CHECK(bus.sent.size() == 2);
    if (bus.sent.size() == 2) {
        CHECK(bus.sent[0].member == "Hello" && bus.sent[0].destination == "org.freedesktop.DBus");
        CHECK(bus.sent[1].member == "AddMatch" && bus.sent[1].signature == "s");
        std::string rule;
        dbus::BodyReader r(bus.sent[1].body);
        CHECK(r.string(rule));
        CHECK(rule == "type='signal',interface='org.freedesktop.Notifications',path='/org/freedesktop/Notifications'");
        CHECK(bus.sent[0].serial != bus.sent[1].serial);
    }
}

// ui_flags.notification_sound off: the notice asks for no sound, so a server that sounds every notice keeps quiet; on, it
// names the sound. Either way the rest of the notice is the same.
void notificationSound() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(3, "Ada needs you", "Which branch?", nexus::NoticeLook{true, false});
    Notify quiet = readNotify(bus.last());
    CHECK(quiet.ok && quiet.summary == "Ada needs you" && quiet.timeout == 0xffffffffu);
    CHECK(quiet.hints.size() == 1 && quiet.hints[0].key == "suppress-sound" && quiet.hints[0].boolean &&
          quiet.hints[0].flag);
    bus.notices.post(4, "Emma finished", "Done.", nexus::NoticeLook{true, true});
    Notify loud = readNotify(bus.last());
    CHECK(loud.ok && loud.hints.size() == 1 && loud.hints[0].key == "sound-name" &&
          loud.hints[0].text == "message-new-instant");
    // The layout of a boolean entry: "suppress-sound", the signature "b", padding to 4, 1.
    dbus::BodyWriter w;
    w.variants({{"suppress-sound", "", true, true}});
    const std::string want = std::string("\34\0\0\0", 4) + std::string(4, '\0') + std::string("\16\0\0\0suppress-sound\0", 19) +
        std::string("\1b\0", 3) + std::string(2, '\0') + std::string("\1\0\0\0", 4);
    CHECK(w.bytes() == want);
    // A reader takes back what was written, and refuses a variant of any other type.
    std::vector<dbus::BodyWriter::Variant> back;
    dbus::BodyReader r(w.bytes());
    CHECK(r.variants(back) && back.size() == 1 && back[0].boolean && back[0].flag && back[0].key == "suppress-sound");
    std::string other = w.bytes();
    other[other.size() - 8] = 'u';
    dbus::BodyReader bad(other);
    CHECK(!bad.variants(back));
}

// ui_flags.notification_when_active off while nexus is active (notice_look.h): no banner and no sound, so the notice goes
// at low urgency, which the desktops keep in their history without a popup, and asks for no sound.
void notificationWhenActive() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(5, "Ada needs you", "Which branch?", nexus::noticeLook(true, false, true));
    Notify n = readNotify(bus.last());
    CHECK(n.ok && n.summary == "Ada needs you");
    CHECK(n.hints.size() == 2 && n.hints[0].key == "suppress-sound" && n.hints[0].flag && n.hints[1].key == "urgency" &&
          n.hints[1].isByte && n.hints[1].byte == 0);
    // Not active, or with the flag on: the banner, at the server's own urgency (no hint), and the sound.
    for (const auto look : {nexus::noticeLook(true, false, false), nexus::noticeLook(true, true, true)}) {
        bus.notices.post(6, "Ada needs you", "Which branch?", look);
        n = readNotify(bus.last());
        CHECK(n.ok && n.hints.size() == 1 && n.hints[0].key == "sound-name");
    }
    // A byte entry's layout: "urgency", the signature "y", the byte; and it reads back.
    dbus::BodyWriter w;
    w.variants({{"urgency", "", false, false, true, 0}});
    const std::string want = std::string("\20\0\0\0", 4) + std::string(4, '\0') + std::string("\7\0\0\0urgency\0", 12) +
        std::string("\1y\0", 3) + std::string(1, '\0');
    CHECK(w.bytes() == want);
    std::vector<dbus::BodyWriter::Variant> back;
    dbus::BodyReader r(w.bytes());
    CHECK(r.variants(back) && back.size() == 1 && back[0].isByte && back[0].byte == 0 && back[0].key == "urgency");
}

void postReplaceWithdraw() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(7, "Ada needs you", "Which branch?");
    Notify n = readNotify(bus.last());
    CHECK(n.ok);
    CHECK(n.app == "nexus" && n.replaces == 0 && n.icon.empty() && n.summary == "Ada needs you" &&
          n.body == "Which branch?");
    CHECK((n.actions == std::vector<std::string>{"default", "Show"}));
    CHECK(n.timeout == 0xffffffffu);
    // ui_flags.notification_sound on (the default): the desktop's new-message sound.
    CHECK(n.hints.size() == 1 && n.hints[0].key == "sound-name" && !n.hints[0].boolean &&
          n.hints[0].text == "message-new-instant");
    CHECK(!bus.answer(bus.last().serial, 41));
    CHECK(bus.notices.idOf(7) == 41);
    // A second post replaces the first.
    bus.notices.post(7, "Ada finished", "Done.");
    n = readNotify(bus.last());
    CHECK(n.ok && n.replaces == 41);
    bus.answer(bus.last().serial, 41);
    CHECK(bus.notices.idOf(7) == 41);
    // Withdrawn: closed, and gone.
    const std::size_t before = bus.sent.size();
    bus.notices.withdraw(7);
    CHECK(bus.sent.size() == before + 1 && closedId(bus.last()) == 41);
    CHECK(bus.notices.idOf(7) == 0);
    // A withdraw of a session with no notice sends nothing.
    bus.notices.withdraw(8);
    CHECK(bus.sent.size() == before + 1);
}

void withdrawnBeforeTheAnswer() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(3, "t", "b");
    const std::uint32_t serial = bus.last().serial;
    bus.notices.withdraw(3);
    const std::size_t before = bus.sent.size();
    bus.answer(serial, 9);
    CHECK(bus.sent.size() == before + 1 && closedId(bus.last()) == 9);
    CHECK(bus.notices.idOf(3) == 0);
    // A post after the withdraw shows again.
    bus.notices.post(3, "t", "b");
    bus.notices.withdraw(3);
    bus.notices.post(3, "t2", "b2");
    const std::uint32_t second = bus.sent[bus.sent.size() - 2].serial;
    const std::uint32_t third = bus.last().serial;
    bus.answer(second, 10);  // overtaken by the third: closed
    CHECK(closedId(bus.last()) == 10);
    bus.answer(third, 11);
    CHECK(bus.notices.idOf(3) == 11);
}

void clicks() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(5, "t", "b");
    bus.answer(bus.last().serial, 20);
    bus.notices.post(6, "t", "b");
    bus.answer(bus.last().serial, 21);
    CHECK(!bus.signal("ActionInvoked", 20, "Show"));       // only the default action is the click
    CHECK(!bus.signal("ActionInvoked", 99, "default"));    // not nexus's notice
    CHECK(bus.signal("ActionInvoked", 21, "default"));
    CHECK(bus.signal("ActionInvoked", 20, "default"));
    CHECK((bus.notices.takeClicks() == std::vector<std::uint64_t>{6, 5}));
    CHECK(bus.notices.takeClicks().empty());
    // Closed by the person or the server: forgotten, and the next post is a new notice.
    CHECK(!bus.signal("NotificationClosed", 20, ""));
    CHECK(bus.notices.idOf(5) == 0);
    bus.notices.post(5, "t", "b");
    CHECK(readNotify(bus.last()).replaces == 0);
    // Another interface's signal (the bus's NameAcquired): nothing.
    BusMessage other;
    other.type = MessageType::Signal;
    other.interface = "org.freedesktop.DBus";
    other.member = "ActionInvoked";
    CHECK(!bus.notices.receive(other));
}

void launchErrorHasNoClick() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(0, "nexus", "nexus: the overlay hotkey did not register");
    const Notify n = readNotify(bus.last());
    CHECK(n.ok && n.actions.empty() && n.summary == "nexus");
    bus.answer(bus.last().serial, 30);
    CHECK(!bus.signal("ActionInvoked", 30, "default"));
    CHECK(bus.notices.takeClicks().empty());
}

void errorsSaidOnce() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(1, "t", "b");
    BusMessage error;
    error.type = MessageType::Error;
    error.serial = 50;
    error.replySerial = bus.last().serial;
    error.errorName = "org.freedesktop.DBus.Error.ServiceUnknown";
    error.signature = "s";
    dbus::BodyWriter w;
    w.string("The name is not activatable");
    error.body = w.bytes();
    CHECK(!bus.notices.receive(error));
    CHECK(bus.said.size() == 1);
    if (!bus.said.empty()) {
        CHECK(bus.said[0].find("nexus: a notification was not shown (org.freedesktop.DBus.Error.ServiceUnknown: The "
                               "name is not activatable)") == 0);
        CHECK(bus.said[0].find("ui_flags.notifications") != std::string::npos);
    }
    bus.notices.post(1, "t", "b");
    error.replySerial = bus.last().serial;
    bus.notices.receive(error);
    CHECK(bus.said.size() == 1);
    // The failed post left nothing to replace or close.
    CHECK(bus.notices.idOf(1) == 0);
    bus.notices.post(1, "t", "b");
    CHECK(readNotify(bus.last()).replaces == 0);
    // An answer to no call of nexus's (AddMatch's, Hello's): nothing.
    CHECK(!bus.answer(1, 5));
    CHECK(bus.notices.idOf(1) == 0);
}

void reconnectForgets() {
    FakeBus bus;
    bus.notices.connected();
    bus.notices.post(2, "t", "b");
    bus.answer(bus.last().serial, 8);
    bus.notices.connected();
    CHECK(bus.notices.idOf(2) == 0);
    bus.notices.post(2, "t", "b");
    CHECK(readNotify(bus.last()).replaces == 0);
}

void securityAndBounds() {
    // Array length must bound BodyReader::strings/variants strictly within `end` (no reading past `end`).
    {
        dbus::BodyWriter w;
        // Craft an `as` array declaring 4 bytes, followed by a valid string that crosses `end` (must leave `out` empty).
        w.u32(4);
        w.string("abcd");
        std::vector<std::string> out{"keep"};
        dbus::BodyReader r(w.bytes());
        CHECK(!r.strings(out) && out.empty());
        // Craft `a{sv}` declaring 0 bytes vs overflowing entry key across trailing data.
        dbus::BodyWriter vw;
        vw.u32(8);
        vw.u32(0);
        vw.string("oversized-key");
        std::vector<dbus::BodyWriter::Variant> vout{{"keep", "v"}};
        dbus::BodyReader vr(vw.bytes());
        CHECK(!vr.variants(vout) && vout.empty());
    }
    // Signature fields longer than 255 bytes must not wrap their 1-byte length into a mismatched frame.
    {
        BusMessage m;
        m.type = MessageType::Call;
        m.serial = 1;
        m.member = "Hi";
        m.signature = std::string(260, 's');
        const std::string wire = dbus::encodeMessage(m);
        const auto decoded = dbus::decodeMessage(wire);
        CHECK(decoded.has_value());
        if (decoded) CHECK(decoded->signature.size() <= 255);
    }
    // Embedded NUL via %00 in a non-abstract unix:path= must be refused (pathname C-string smuggling).
    {
        bool abstract = true;
        CHECK(dbus::sessionBusPath("unix:path=/tmp/bad%00ignored", "", &abstract).empty());
        CHECK(dbus::sessionBusPath("unix:path=/tmp/bad%00ignored;unix:path=/tmp/good", "", &abstract) == "/tmp/good" &&
              !abstract);
    }
}

} // namespace

int main() {
    messagesRoundTrip();
    headerLayout();
    bodyLayout();
    addresses();
    connectedSaysHelloFirst();
    postReplaceWithdraw();
    notificationSound();
    notificationWhenActive();
    withdrawnBeforeTheAnswer();
    clicks();
    launchErrorHasNoClick();
    errorsSaidOnce();
    reconnectForgets();
    securityAndBounds();
    if (failures != 0) {
        std::fprintf(stderr, "desktop_notify_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("desktop_notify_test: ok\n");
    return 0;
}
