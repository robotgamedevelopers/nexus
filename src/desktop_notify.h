// System notifications on Linux: the freedesktop notification service (org.freedesktop.Notifications, which GNOME, KDE,
// mako, dunst and every other notification server on a Linux desktop answer), reached over the session's D-Bus. The
// Linux part of platform.h's notifications, and of showLaunchError: the same notices, from the same triggers (frame_host.h
// FrameHost::notify), as macOS's UserNotifications.
//
// nexus links no D-Bus library (Glenn: fewest dependencies): the little of the D-Bus wire protocol that a notification
// needs is here, on a Unix socket. Not dbus_linux.h's sd-bus, which the hotkey portal uses: this needs no libsystemd,
// so notifications work on a desktop without systemd, and it was written and tested (on a real dbus-daemon) first. Hello, AddMatch for the service's two signals, Notify, CloseNotification, and the
// replies and signals that come back; the authentication is EXTERNAL, by the socket's own credentials. Three layers,
// each testable alone:
//   - BusMessage, encodeMessage and decodeMessage: a message to bytes and back (little-endian, protocol version 1).
//   - DesktopNotices: what to send for a post, a withdraw and a show, and what a reply or a signal means: which
//     notification id is which session's, and which session the person clicked. Pure: bytes out through `send`, messages
//     in through receive(); tests drive it with a fake bus.
//   - SessionBusNotices: the session bus itself, connected at the first post, read on a thread of its own.
//
// A click is the notification's default action (ActionInvoked with "default"), which a notification server invokes when
// the person clicks its body. A notification server without actions (it lacks the "actions" capability) shows the
// notice and cannot report a click: there the notice says, and the click does nothing, as on macOS when nexus is gone.

#pragma once

#include "notice_look.h"
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::dbus {

enum class MessageType : std::uint8_t { Invalid = 0, Call = 1, Return = 2, Error = 3, Signal = 4 };

// One D-Bus message: the header fields that are set (an empty string is a field left out) and the body, already
// marshalled (BodyWriter) for `signature`.
struct BusMessage {
    MessageType type = MessageType::Invalid;
    std::uint8_t flags = 0;
    std::uint32_t serial = 0;
    std::uint32_t replySerial = 0;     // a Return or an Error: the serial of the call it answers
    std::string path, interface, member, errorName, destination, sender, signature;
    std::string body;
};

// The message's bytes on the wire, little-endian. The caller gives a serial that is not 0.
std::string encodeMessage(const BusMessage& message);

// The length of the message at the start of `bytes` once its fixed header is there: 0 while fewer than 16 bytes have
// come, nullopt when the bytes cannot be a message (wrong endianness mark, version, or a length past the protocol's
// limit), which ends the connection.
std::optional<std::size_t> messageLength(std::string_view bytes);

// The whole message in `bytes` (exactly messageLength's length), or nullopt when it is malformed.
std::optional<BusMessage> decodeMessage(std::string_view bytes);

// A body, marshalled with the alignment each type needs, counted from the body's start (which the header pads to 8).
class BodyWriter {
public:
    void byte(std::uint8_t value);
    void u32(std::uint32_t value);
    void i32(std::int32_t value);
    void string(std::string_view value);      // s and o
    void signature(std::string_view value);   // g
    void strings(const std::vector<std::string>& values);  // as
    // a{sv}, each value a string variant.
    void stringVariants(const std::vector<std::pair<std::string, std::string>>& entries);
    // a{sv}, each value a string (s), a boolean (b) or a byte (y) variant.
    struct Variant {
        std::string key;
        std::string text;       // the value of an s
        bool boolean = false;   // a b, whose value is `flag`
        bool flag = false;
        bool isByte = false;    // a y, whose value is `byte`
        std::uint8_t byte = 0;
    };
    void variants(const std::vector<Variant>& entries);
    const std::string& bytes() const { return out_; }

private:
    void align(std::size_t n);
    std::string out_;
};

// Reads a body from its start, each read false (and every later one too) when the body runs out or is malformed.
class BodyReader {
public:
    explicit BodyReader(std::string_view body) : body_(body) {}
    explicit BodyReader(const std::string& body) : body_(body) {}
    BodyReader(std::string&&) = delete;
    bool u32(std::uint32_t& value);
    bool string(std::string& value);   // s and o
    bool strings(std::vector<std::string>& values);  // as
    // a{sv} whose values are strings (s), booleans (b) or bytes (y), as BodyWriter::variants writes them; any other type
    // fails.
    bool variants(std::vector<BodyWriter::Variant>& values);
    // To the next multiple of `n` (an empty array's padding to its element's alignment, which a read of the length
    // alone does not skip).
    bool align(std::size_t n);

private:
    std::string_view body_;
    std::size_t at_ = 0;
    bool failed_ = false;
};

// The EXTERNAL authentication's first line for user `uid`, the nul byte the protocol starts with included.
std::string authLine(unsigned long uid);

// Where the session bus listens, from DBUS_SESSION_BUS_ADDRESS (`address`), else $XDG_RUNTIME_DIR/bus (`runtimeDir`):
// the first unix:path= or unix:abstract= entry, unescaped. `abstract` says which. Empty when there is none.
std::string sessionBusPath(std::string_view address, std::string_view runtimeDir, bool* abstract);

} // namespace nexus::dbus

namespace nexus {

// The notices' logic, above the bus (header comment). Not thread-safe: SessionBusNotices holds its lock around every
// call.
class DesktopNotices {
public:
    using Send = std::function<void(const std::string& bytes)>;
    using Say = std::function<void(const std::string& line)>;  // a line for stderr, "nexus: " included
    DesktopNotices(Send send, Say say);

    // A new connection: Hello and the match for the service's signals, sent first; what was known of the old one forgotten.
    void connected();
    // Shows a notice for `session`, replacing that session's earlier one. A launch error is session 0, which has no
    // click. `look` (notice_look.h): with its sound the notice asks the server for the desktop's new-message sound
    // (hint sound-name, "message-new-instant" of the freedesktop sound naming), and without it asks for none
    // (suppress-sound), so a server that sounds every notice by default keeps quiet when the person said so; without
    // its banner (nexus active and ui_flags.notification_when_active off) it goes at low urgency (hint urgency 0),
    // which GNOME and KDE Plasma keep in their history without a popup.
    void post(std::uint64_t session, const std::string& title, const std::string& body, NoticeLook look = {});
    // Takes the session's notice away (its mark was read on some window). Nothing when it has none.
    void withdraw(std::uint64_t session);
    // A message from the bus. True when it is a click on a session's notice, which takeClicks then gives.
    bool receive(const dbus::BusMessage& message);
    std::vector<std::uint64_t> takeClicks();

    // For tests: the notification id the service gave the session's notice, 0 for none.
    std::uint32_t idOf(std::uint64_t session) const;

private:
    std::uint32_t call(const std::string& member, const std::string& signature, std::string body);
    void close(std::uint32_t id);

    Send send_;
    Say say_;
    std::uint32_t serial_ = 0;
    // Notify calls not answered yet: their serial, and whose.
    std::map<std::uint32_t, std::uint64_t> pending_;
    std::map<std::uint64_t, std::uint32_t> latest_;   // each session's newest Notify call not answered, by serial
    std::set<std::uint64_t> withdrawn_;               // withdrawn while their Notify was still unanswered
    std::map<std::uint64_t, std::uint32_t> ids_;      // each session's notice on screen
    std::map<std::uint32_t, std::uint64_t> sessions_; // and the other way
    std::vector<std::uint64_t> clicks_;
    std::set<std::string> said_;                      // each error said once
};

#if !defined(_WIN32)
// DesktopNotices on the session bus. Connects at the first post (a window that never notifies never touches the bus),
// on a thread of its own, which then reads the bus until it closes; the next post after a close connects again. `wake`
// is called from that thread for each click. Every call is safe from any thread.
class SessionBusNotices {
public:
    // `address` and `runtimeDir` as sessionBusPath takes them (main: the environment's; a test: its private bus).
    SessionBusNotices(std::string address, std::string runtimeDir, std::function<void()> wake);
    ~SessionBusNotices();
    void post(std::uint64_t session, const std::string& title, const std::string& body, NoticeLook look = {});
    void withdraw(std::uint64_t session);
    std::vector<std::uint64_t> takeClicks();

    struct State;

private:
    std::shared_ptr<State> state_;
};
#endif

} // namespace nexus
