// System notifications on Linux over the session's D-Bus (desktop_notify.h).

#include "desktop_notify.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

#if !defined(_WIN32)
#include <cerrno>
#include <cstddef>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#if !defined(MSG_NOSIGNAL)
#define MSG_NOSIGNAL 0  // macOS: SO_NOSIGPIPE on the socket instead
#endif
#endif

namespace nexus::dbus {

namespace {

// The protocol's limits: a message of at most 128 MiB, a header's fields of at most 64 MiB.
constexpr std::size_t kMaxMessage = std::size_t(1) << 27;
constexpr std::size_t kMaxArray = std::size_t(1) << 26;

void pad(std::string& out, std::size_t n) {
    while (out.size() % n != 0) out.push_back('\0');
}

void putU32(std::string& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
}

std::uint32_t getU32(std::string_view bytes, std::size_t at) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) value |= std::uint32_t(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
    return value;
}

std::size_t align(std::size_t at, std::size_t n) {
    return (at + n - 1) / n * n;
}

} // namespace

void BodyWriter::align(std::size_t n) {
    pad(out_, n);
}

void BodyWriter::byte(std::uint8_t value) {
    out_.push_back(static_cast<char>(value));
}

void BodyWriter::u32(std::uint32_t value) {
    align(4);
    putU32(out_, value);
}

void BodyWriter::i32(std::int32_t value) {
    u32(static_cast<std::uint32_t>(value));
}

void BodyWriter::string(std::string_view value) {
    u32(static_cast<std::uint32_t>(value.size()));
    out_.append(value);
    out_.push_back('\0');
}

void BodyWriter::signature(std::string_view value) {
    const auto clamped = value.substr(0, 255);
    byte(static_cast<std::uint8_t>(clamped.size()));
    out_.append(clamped);
    out_.push_back('\0');
}

void BodyWriter::strings(const std::vector<std::string>& values) {
    u32(0);
    const std::size_t lengthAt = out_.size() - 4;
    // An array's length counts its elements' bytes from the first one's alignment on; a string aligns to 4, as the
    // length just written left it.
    const std::size_t start = out_.size();
    for (const std::string& value : values) string(value);
    const std::uint32_t length = static_cast<std::uint32_t>(out_.size() - start);
    for (int i = 0; i < 4; ++i) out_[lengthAt + i] = static_cast<char>((length >> (8 * i)) & 0xff);
}

void BodyWriter::stringVariants(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::vector<Variant> all;
    for (const auto& [key, value] : entries) all.push_back({key, value});
    variants(all);
}

void BodyWriter::variants(const std::vector<Variant>& entries) {
    u32(0);
    const std::size_t lengthAt = out_.size() - 4;
    // Dict entries align to 8, and the padding to the first is not counted in the length, even for an empty array.
    align(8);
    const std::size_t start = out_.size();
    for (const Variant& entry : entries) {
        align(8);
        string(entry.key);
        signature(entry.isByte ? "y" : entry.boolean ? "b" : "s");
        if (entry.isByte) byte(entry.byte);
        else if (entry.boolean) u32(entry.flag ? 1 : 0);
        else string(entry.text);
    }
    const std::uint32_t length = static_cast<std::uint32_t>(out_.size() - start);
    for (int i = 0; i < 4; ++i) out_[lengthAt + i] = static_cast<char>((length >> (8 * i)) & 0xff);
}

bool BodyReader::strings(std::vector<std::string>& values) {
    std::uint32_t length = 0;
    if (!u32(length) || body_.size() - at_ < length) return failed_ = true, false;
    const std::size_t end = at_ + length;
    const std::string_view full = body_;
    const auto fail = [&] {
        body_ = full;
        values.clear();
        return failed_ = true, false;
    };
    body_ = full.substr(0, end);
    values.clear();
    while (at_ < end) {
        std::string value;
        if (!string(value)) return fail();
        values.push_back(std::move(value));
    }
    body_ = full;
    return at_ == end ? true : fail();
}

bool BodyReader::variants(std::vector<BodyWriter::Variant>& values) {
    std::uint32_t length = 0;
    if (!u32(length) || !align(8) || body_.size() - at_ < length) return failed_ = true, false;
    const std::size_t end = at_ + length;
    const std::string_view full = body_;
    const auto fail = [&] {
        body_ = full;
        values.clear();
        return failed_ = true, false;
    };
    body_ = full.substr(0, end);
    values.clear();
    while (at_ < end) {
        BodyWriter::Variant entry;
        if (!align(8) || !string(entry.key) || body_.size() - at_ < 3) return fail();
        // The value's signature: one type, its length byte, the type, the nul.
        const std::string_view type = body_.substr(at_, 3);
        at_ += 3;
        if (type == std::string_view("\001s\000", 3)) {
            if (!string(entry.text)) return fail();
        } else if (type == std::string_view("\001b\000", 3)) {
            std::uint32_t flag = 0;
            if (!u32(flag) || flag > 1) return fail();
            entry.boolean = true;
            entry.flag = flag == 1;
        } else if (type == std::string_view("\001y\000", 3)) {
            if (failed_ || at_ >= body_.size()) return fail();
            entry.isByte = true;
            entry.byte = static_cast<std::uint8_t>(body_[at_++]);
        } else {
            return fail();
        }
        values.push_back(std::move(entry));
    }
    body_ = full;
    return at_ == end ? true : fail();
}

bool BodyReader::align(std::size_t n) {
    if (failed_) return false;
    const std::size_t to = dbus::align(at_, n);
    if (to > body_.size()) return failed_ = true, false;
    at_ = to;
    return true;
}

bool BodyReader::u32(std::uint32_t& value) {
    if (failed_ || !align(4) || body_.size() - at_ < 4) return failed_ = true, false;
    value = getU32(body_, at_);
    at_ += 4;
    return true;
}

bool BodyReader::string(std::string& value) {
    std::uint32_t length = 0;
    if (!u32(length) || length >= body_.size() - at_ || body_[at_ + length] != '\0')
        return failed_ = true, false;
    value.assign(body_.substr(at_, length));
    at_ += std::size_t(length) + 1;
    return true;
}

std::string encodeMessage(const BusMessage& message) {
    std::string out;
    out.push_back('l');
    out.push_back(static_cast<char>(message.type));
    out.push_back(static_cast<char>(message.flags));
    out.push_back('\1');
    putU32(out, static_cast<std::uint32_t>(message.body.size()));
    putU32(out, message.serial);
    putU32(out, 0);  // the fields' length, below
    const std::size_t start = out.size();
    const auto field = [&out](std::uint8_t code, char type, std::string_view value, std::uint32_t number) {
        pad(out, 8);
        out.push_back(static_cast<char>(code));
        out.push_back('\1');
        out.push_back(type);
        out.push_back('\0');
        if (type == 'u') {
            pad(out, 4);
            putU32(out, number);
        } else if (type == 'g') {
            const auto clamped = value.substr(0, 255);
            out.push_back(static_cast<char>(clamped.size()));
            out.append(clamped);
            out.push_back('\0');
        } else {
            pad(out, 4);
            putU32(out, static_cast<std::uint32_t>(value.size()));
            out.append(value);
            out.push_back('\0');
        }
    };
    if (!message.path.empty()) field(1, 'o', message.path, 0);
    if (!message.interface.empty()) field(2, 's', message.interface, 0);
    if (!message.member.empty()) field(3, 's', message.member, 0);
    if (!message.errorName.empty()) field(4, 's', message.errorName, 0);
    if (message.replySerial != 0) field(5, 'u', {}, message.replySerial);
    if (!message.destination.empty()) field(6, 's', message.destination, 0);
    if (!message.sender.empty()) field(7, 's', message.sender, 0);
    if (!message.signature.empty()) field(8, 'g', message.signature, 0);
    const std::uint32_t length = static_cast<std::uint32_t>(out.size() - start);
    for (int i = 0; i < 4; ++i) out[12 + i] = static_cast<char>((length >> (8 * i)) & 0xff);
    pad(out, 8);
    out.append(message.body);
    return out;
}

std::optional<std::size_t> messageLength(std::string_view bytes) {
    if (bytes.size() < 16) return std::size_t(0);
    if (bytes[0] != 'l' || bytes[3] != '\1') return std::nullopt;
    const std::size_t body = getU32(bytes, 4);
    const std::size_t fields = getU32(bytes, 12);
    if (fields > kMaxArray) return std::nullopt;
    const std::uint64_t total = std::uint64_t(align(16 + fields, 8)) + std::uint64_t(body);
    if (total > kMaxMessage) return std::nullopt;
    return static_cast<std::size_t>(total);
}

std::optional<BusMessage> decodeMessage(std::string_view bytes) {
    const auto length = messageLength(bytes);
    if (!length || *length == 0 || *length != bytes.size()) return std::nullopt;
    BusMessage message;
    const auto type = static_cast<std::uint8_t>(bytes[1]);
    if (type < 1 || type > 4) return std::nullopt;
    message.type = static_cast<MessageType>(type);
    message.flags = static_cast<std::uint8_t>(bytes[2]);
    message.serial = getU32(bytes, 8);
    const std::size_t end = 16 + getU32(bytes, 12);
    std::size_t at = 16;
    while (at < end) {
        at = align(at, 8);
        if (at + 4 > end || bytes[at + 1] != '\1' || bytes[at + 3] != '\0') return std::nullopt;
        const auto code = static_cast<std::uint8_t>(bytes[at]);
        const char kind = bytes[at + 2];
        at += 4;
        std::string text;
        std::uint32_t number = 0;
        if (kind == 'u') {
            at = align(at, 4);
            if (at + 4 > end) return std::nullopt;
            number = getU32(bytes, at);
            at += 4;
        } else if (kind == 'g') {
            if (at + 1 > end) return std::nullopt;
            const std::size_t n = static_cast<unsigned char>(bytes[at]);
            if (at + 1 + n + 1 > end || bytes[at + 1 + n] != '\0') return std::nullopt;
            text.assign(bytes.substr(at + 1, n));
            at += 1 + n + 1;
        } else if (kind == 's' || kind == 'o') {
            at = align(at, 4);
            if (at + 4 > end) return std::nullopt;
            const std::size_t n = getU32(bytes, at);
            if (n > end || at + 4 + n + 1 > end || bytes[at + 4 + n] != '\0') return std::nullopt;
            text.assign(bytes.substr(at + 4, n));
            at += 4 + n + 1;
        } else {
            return std::nullopt;
        }
        switch (code) {
        case 1: message.path = text; break;
        case 2: message.interface = text; break;
        case 3: message.member = text; break;
        case 4: message.errorName = text; break;
        case 5: message.replySerial = number; break;
        case 6: message.destination = text; break;
        case 7: message.sender = text; break;
        case 8: message.signature = text; break;
        default: break;  // a field this code does not read (UNIX_FDS)
        }
    }
    if (at != end) return std::nullopt;
    message.body.assign(bytes.substr(align(end, 8)));
    return message;
}

std::string authLine(unsigned long uid) {
    static const char* const kHex = "0123456789abcdef";
    std::string hex;
    for (const char c : std::to_string(uid)) {
        hex.push_back(kHex[(static_cast<unsigned char>(c) >> 4) & 0xf]);
        hex.push_back(kHex[static_cast<unsigned char>(c) & 0xf]);
    }
    return std::string(1, '\0') + "AUTH EXTERNAL " + hex + "\r\n";
}

std::string sessionBusPath(std::string_view address, std::string_view runtimeDir, bool* abstract) {
    *abstract = false;
    const auto unescape = [](std::string_view text) {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '%' && i + 2 < text.size()) {
                const auto hex = [](char c) {
                    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                };
                const int high = hex(text[i + 1]), low = hex(text[i + 2]);
                if (high >= 0 && low >= 0) {
                    out.push_back(static_cast<char>(high * 16 + low));
                    i += 2;
                    continue;
                }
            }
            out.push_back(text[i]);
        }
        return out;
    };
    while (!address.empty()) {
        const std::size_t semicolon = address.find(';');
        std::string_view entry = address.substr(0, semicolon);
        address = semicolon == std::string_view::npos ? std::string_view{} : address.substr(semicolon + 1);
        if (entry.substr(0, 5) != "unix:") continue;
        entry.remove_prefix(5);
        while (!entry.empty()) {
            const std::size_t comma = entry.find(',');
            const std::string_view pair = entry.substr(0, comma);
            entry = comma == std::string_view::npos ? std::string_view{} : entry.substr(comma + 1);
            if (pair.substr(0, 5) == "path=") {
                std::string path = unescape(pair.substr(5));
                if (path.find('\0') == std::string::npos) return path;
                break;
            }
            if (pair.substr(0, 9) == "abstract=") {
                *abstract = true;
                return unescape(pair.substr(9));
            }
        }
    }
    if (!runtimeDir.empty()) return std::string(runtimeDir) + "/bus";
    return {};
}

} // namespace nexus::dbus

namespace nexus {

using dbus::BusMessage;
using dbus::MessageType;

namespace {
constexpr const char* kService = "org.freedesktop.Notifications";
constexpr const char* kPath = "/org/freedesktop/Notifications";
std::uint32_t nextSerial(std::uint32_t& serial) {
    serial = (serial == 0xffffffffu) ? 1u : (serial + 1u);
    return serial;
}
} // namespace

DesktopNotices::DesktopNotices(Send send, Say say) : send_(std::move(send)), say_(std::move(say)) {}

std::uint32_t DesktopNotices::call(const std::string& member, const std::string& signature, std::string body) {
    BusMessage message;
    message.type = MessageType::Call;
    message.serial = nextSerial(serial_);
    message.destination = kService;
    message.path = kPath;
    message.interface = kService;
    message.member = member;
    message.signature = signature;
    message.body = std::move(body);
    send_(dbus::encodeMessage(message));
    return message.serial;
}

void DesktopNotices::connected() {
    pending_.clear();
    latest_.clear();
    withdrawn_.clear();
    ids_.clear();
    sessions_.clear();
    BusMessage hello;
    hello.type = MessageType::Call;
    hello.serial = nextSerial(serial_);
    hello.destination = "org.freedesktop.DBus";
    hello.path = "/org/freedesktop/DBus";
    hello.interface = "org.freedesktop.DBus";
    hello.member = "Hello";
    send_(dbus::encodeMessage(hello));
    BusMessage match = hello;
    match.serial = nextSerial(serial_);
    match.member = "AddMatch";
    match.signature = "s";
    dbus::BodyWriter rule;
    rule.string(std::string("type='signal',interface='") + kService + "',path='" + kPath + "'");
    match.body = rule.bytes();
    send_(dbus::encodeMessage(match));
}

void DesktopNotices::post(std::uint64_t session, const std::string& title, const std::string& body, NoticeLook look) {
    const auto shown = ids_.find(session);
    dbus::BodyWriter w;
    w.string("nexus");                                           // app_name
    w.u32(shown != ids_.end() ? shown->second : 0);              // replaces_id: the session's notice, replaced
    w.string("");                                                // app_icon
    w.string(title);                                             // summary
    w.string(body);                                              // body
    // The default action is the click on the notice's body; its label is for servers that draw actions as buttons.
    w.strings(session != 0 ? std::vector<std::string>{"default", "Show"} : std::vector<std::string>{});
    // hints: the sound, or none (the class header says why both are said), and low urgency for no banner.
    std::vector<dbus::BodyWriter::Variant> hints;
    if (look.sound) hints.push_back({"sound-name", "message-new-instant"});
    else hints.push_back({"suppress-sound", "", true, true});
    if (!look.banner) hints.push_back({"urgency", "", false, false, true, 0});
    w.variants(hints);
    w.i32(-1);                                                   // expire_timeout: the server's own
    const std::uint32_t serial = call("Notify", "susssasa{sv}i", w.bytes());
    pending_[serial] = session;
    latest_[session] = serial;
    withdrawn_.erase(session);
}

void DesktopNotices::close(std::uint32_t id) {
    dbus::BodyWriter w;
    w.u32(id);
    call("CloseNotification", "u", w.bytes());
}

void DesktopNotices::withdraw(std::uint64_t session) {
    if (latest_.count(session)) withdrawn_.insert(session);
    const auto shown = ids_.find(session);
    if (shown == ids_.end()) return;
    close(shown->second);
    sessions_.erase(shown->second);
    ids_.erase(shown);
}

bool DesktopNotices::receive(const BusMessage& message) {
    if (message.type == MessageType::Return) {
        const auto call = pending_.find(message.replySerial);
        if (call == pending_.end()) return false;
        const std::uint64_t session = call->second;
        pending_.erase(call);
        std::uint32_t id = 0;
        dbus::BodyReader r(message.body);
        if (message.signature != "u" || !r.u32(id)) return false;
        const auto latest = latest_.find(session);
        const auto shown = ids_.find(session);
        if (latest == latest_.end() || latest->second != message.replySerial) {
            // A later post for the session overtook this one: this notice is not the session's, unless the service
            // gave both the same id (the later one replaced it).
            if (shown == ids_.end() || shown->second != id) close(id);
            return false;
        }
        latest_.erase(latest);
        if (withdrawn_.erase(session)) {
            close(id);
            return false;
        }
        if (shown != ids_.end()) sessions_.erase(shown->second);
        ids_[session] = id;
        sessions_[id] = session;
        return false;
    }
    if (message.type == MessageType::Error) {
        if (const auto call = pending_.find(message.replySerial); call != pending_.end()) {
            const auto latest = latest_.find(call->second);
            if (latest != latest_.end() && latest->second == message.replySerial) {
                latest_.erase(latest);
                withdrawn_.erase(call->second);
            }
            pending_.erase(call);
        }
        if (said_.insert(message.errorName).second) {
            std::string why;
            dbus::BodyReader r(message.body);
            if (message.signature.substr(0, 1) == "s") r.string(why);
            say_("nexus: a notification was not shown (" + message.errorName + (why.empty() ? "" : ": " + why) +
                "); is a notification server running on the desktop? Set ui_flags.notifications to false to turn "
                "them off");
        }
        return false;
    }
    if (message.type != MessageType::Signal || message.interface != kService) return false;
    dbus::BodyReader r(message.body);
    std::uint32_t id = 0;
    if (message.member == "ActionInvoked") {
        std::string key;
        if (message.signature != "us" || !r.u32(id) || !r.string(key) || key != "default") return false;
        const auto session = sessions_.find(id);
        if (session == sessions_.end() || session->second == 0) return false;
        clicks_.push_back(session->second);
        return true;
    }
    if (message.member == "NotificationClosed") {
        if (message.signature.substr(0, 1) != "u" || !r.u32(id)) return false;
        const auto session = sessions_.find(id);
        if (session == sessions_.end()) return false;
        ids_.erase(session->second);
        sessions_.erase(session);
    }
    return false;
}

std::vector<std::uint64_t> DesktopNotices::takeClicks() {
    return std::exchange(clicks_, {});
}

std::uint32_t DesktopNotices::idOf(std::uint64_t session) const {
    const auto shown = ids_.find(session);
    return shown == ids_.end() ? 0 : shown->second;
}

#if !defined(_WIN32)

struct SessionBusNotices::State {
    std::mutex mutex;
    std::string address, runtimeDir;
    std::function<void()> wake;
    int fd = -1;
    bool connecting = false;
    bool ended = false;          // the SessionBusNotices is gone
    std::string outbox;          // what was sent before the connection was up
    std::set<std::string> said;  // each line once
    std::unique_ptr<DesktopNotices> notices;

    // With `mutex` held.
    void sayOnce(const std::string& line) {
        if (said.insert(line).second) std::fprintf(stderr, "%s\n", line.c_str());
    }
    void send(const std::string& bytes) {
        if (fd < 0) {
            constexpr std::size_t kMaxOutbox = 1u << 20;
            if (bytes.size() > kMaxOutbox - std::min(outbox.size(), kMaxOutbox)) {
                sayOnce("nexus: notification outbox exceeded limit before session bus connected");
                return;
            }
            outbox += bytes;
            return;
        }
        writeAll(bytes);
    }
    void writeAll(const std::string& bytes) {
        std::size_t at = 0;
        while (at < bytes.size()) {
            const ssize_t n = ::send(fd, bytes.data() + at, bytes.size() - at, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                // The reader sees the same failure and ends the connection.
                ::shutdown(fd, SHUT_RDWR);
                return;
            }
            at += static_cast<std::size_t>(n);
        }
    }
};

namespace {

// Connects and authenticates; -1, with why, when it cannot.
int openBus(const std::string& address, const std::string& runtimeDir, std::string* why) {
    bool abstract = false;
    const std::string path = dbus::sessionBusPath(address, runtimeDir, &abstract);
    if (path.empty()) {
        *why = "no session bus (DBUS_SESSION_BUS_ADDRESS and XDG_RUNTIME_DIR are not set)";
        return -1;
    }
    sockaddr_un where{};
    where.sun_family = AF_UNIX;
    const std::size_t room = sizeof where.sun_path - (abstract ? 1 : 0) - 1;
    if (path.size() > room) {
        *why = "the session bus's socket path is too long: " + path;
        return -1;
    }
    std::memcpy(where.sun_path + (abstract ? 1 : 0), path.data(), path.size());
    const socklen_t length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + (abstract ? 1 : 0) + path.size() +
        (abstract ? 0 : 1));
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        *why = std::string("no socket: ") + std::strerror(errno);
        return -1;
    }
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
    const int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&where), length) != 0) {
        *why = "the session bus at " + path + " did not answer: " + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    const auto put = [fd](const std::string& text) {
        std::size_t at = 0;
        while (at < text.size()) {
            const ssize_t n = ::send(fd, text.data() + at, text.size() - at, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            at += static_cast<std::size_t>(n);
        }
        return true;
    };
    // The answer is one line; nothing follows it until BEGIN, so it is read a byte at a time and nothing more.
    std::string line;
    bool ok = put(dbus::authLine(static_cast<unsigned long>(::getuid())));
    while (ok && (line.size() < 2 || line.compare(line.size() - 2, 2, "\r\n") != 0) && line.size() < 512) {
        char c = 0;
        const ssize_t n = ::recv(fd, &c, 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false;
        else line.push_back(c);
    }
    if (!ok || line.compare(0, 3, "OK ") != 0 || !put("BEGIN\r\n")) {
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        *why = "the session bus at " + path + " refused nexus (" + (line.empty() ? "no answer" : line) + ")";
        ::close(fd);
        return -1;
    }
    return fd;
}

void readBus(const std::shared_ptr<SessionBusNotices::State>& state) {
    std::string why;
    const int fd = openBus(state->address, state->runtimeDir, &why);
    {
        std::lock_guard<std::mutex> hold(state->mutex);
        state->connecting = false;
        if (fd < 0 || state->ended) {
            if (fd >= 0) ::close(fd);
            state->outbox.clear();
            if (fd < 0) state->sayOnce("nexus: notifications are not shown: " + why);
            return;
        }
        state->fd = fd;
        state->writeAll(std::exchange(state->outbox, {}));
    }
    std::string buffer;
    char chunk[4096];
    for (;;) {
        const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buffer.append(chunk, static_cast<std::size_t>(n));
        std::function<void()> wake;
        bool broken = false;
        for (;;) {
            const auto length = dbus::messageLength(buffer);
            if (!length) {
                broken = true;
                break;
            }
            if (*length == 0 || buffer.size() < *length) break;
            const auto message = dbus::decodeMessage(std::string_view(buffer).substr(0, *length));
            buffer.erase(0, *length);
            if (!message) {
                broken = true;
                break;
            }
            std::lock_guard<std::mutex> hold(state->mutex);
            if (state->notices->receive(*message) && !state->ended) wake = state->wake;
        }
        if (wake) wake();
        if (broken) {
            std::lock_guard<std::mutex> hold(state->mutex);
            state->sayOnce("nexus: the session bus sent a message nexus cannot read; the next notification connects again");
            break;
        }
    }
    std::lock_guard<std::mutex> hold(state->mutex);
    state->fd = -1;
    ::close(fd);
}

// With `state->mutex` held: a connection, started if there is none.
void ensureConnected(const std::shared_ptr<SessionBusNotices::State>& state) {
    if (state->fd >= 0 || state->connecting) return;
    state->connecting = true;
    state->outbox.clear();
    state->notices->connected();
    std::thread([state] { readBus(state); }).detach();
}

} // namespace

SessionBusNotices::SessionBusNotices(std::string address, std::string runtimeDir, std::function<void()> wake)
    : state_(std::make_shared<State>()) {
    state_->address = std::move(address);
    state_->runtimeDir = std::move(runtimeDir);
    state_->wake = std::move(wake);
    State* state = state_.get();
    state_->notices = std::make_unique<DesktopNotices>([state](const std::string& bytes) { state->send(bytes); },
        [state](const std::string& line) { state->sayOnce(line); });
}

SessionBusNotices::~SessionBusNotices() {
    std::lock_guard<std::mutex> hold(state_->mutex);
    state_->ended = true;
    state_->wake = nullptr;
    // The reader thread ends at the shutdown, and closes the socket.
    if (state_->fd >= 0) ::shutdown(state_->fd, SHUT_RDWR);
}

void SessionBusNotices::post(std::uint64_t session, const std::string& title, const std::string& body, NoticeLook look) {
    std::lock_guard<std::mutex> hold(state_->mutex);
    ensureConnected(state_);
    state_->notices->post(session, title, body, look);
}

void SessionBusNotices::withdraw(std::uint64_t session) {
    std::lock_guard<std::mutex> hold(state_->mutex);
    // A withdraw needs no connection of its own: with none, the session has no notice that nexus knows of.
    state_->notices->withdraw(session);
}

std::vector<std::uint64_t> SessionBusNotices::takeClicks() {
    std::lock_guard<std::mutex> hold(state_->mutex);
    return state_->notices->takeClicks();
}

#endif

} // namespace nexus
