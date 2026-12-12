#include "server/bus_attachment.h"

#include "server/bus_listener.h"
#include "server/sha256.h"
#include "store/codec.h"
#include "sync/bus_peer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace nexus::server {
namespace {

constexpr int kDirectory = O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
constexpr char kName[] = "message.txt";
constexpr char kPartial[] = ".message.partial";

struct Fd {
    explicit Fd(int value) : fd(value) {}
    ~Fd() { if (fd >= 0) ::close(fd); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int fd;
};

bool problem(const char* action, std::string& why) {
    why = std::string("Could not ") + action + " for the bus message: " + std::strerror(errno) +
          ". Check the storage directory and retry delivery.";
    return false;
}

int childDirectory(int parent, const char* name) {
    if (::mkdirat(parent, name, 0700) != 0 && errno != EEXIST) return -1;
    return ::openat(parent, name, kDirectory);
}

bool syncToDisk(int fd) {
#ifdef F_FULLFSYNC
    if (::fcntl(fd, F_FULLFSYNC) == 0) return true;
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) return false;
#endif
    return ::fsync(fd) == 0;
}

bool privateNode(int fd, bool directory, std::string& why) {
    struct stat st{};
    if (::fstat(fd, &st) != 0) return problem("inspect retained mail permissions", why);
    if (st.st_uid == ::geteuid() && (st.st_mode & 0777) == (directory ? 0700 : 0600) &&
        (directory ? S_ISDIR(st.st_mode) : (S_ISREG(st.st_mode) && st.st_nlink == 1))) return true;
    why = "Retained mail requires server-owned directories with mode 0700 and private regular files with mode 0600.";
    return false;
}

// What is written: bytes in memory, then the bytes of a staged body's file (BusMessage::bodyFile), read a buffer at a
// time, so that a body of any size is never all in memory.
struct Source {
    std::string_view head;
    const BusBodyFile* file = nullptr;
    std::uint64_t size() const { return head.size() + (file ? file->size : 0); }
    // Up to n bytes from offset, or -1 (errno set) if the file is shorter than it says.
    ssize_t read(std::uint64_t offset, char* out, std::size_t n) const {
        if (offset < head.size()) {
            const auto take = std::min<std::uint64_t>(n, head.size() - offset);
            std::memcpy(out, head.data() + offset, take);
            return static_cast<ssize_t>(take);
        }
        const std::uint64_t at = offset - head.size();
        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(n, size() - offset));
        for (;;) {
            const auto got = ::pread(file->fd, out, want, static_cast<off_t>(at));
            if (got < 0 && errno == EINTR) continue;
            if (got == 0 && want > 0) errno = EIO;
            return got > 0 || want == 0 ? got : -1;
        }
    }
};

constexpr std::size_t kCopyBuffer = 64 * 1024;

bool sameFile(int fd, const Source& body, std::string& why) {
    struct stat st{};
    if (::fstat(fd, &st) != 0) return problem("inspect the existing file", why);
    if (S_ISREG(st.st_mode) && st.st_size >= 0 && static_cast<std::uint64_t>(st.st_size) == body.size()) {
        std::vector<char> mine(kCopyBuffer), theirs(kCopyBuffer);
        std::uint64_t offset = 0;
        while (offset < body.size()) {
            const auto n = ::read(fd, mine.data(), static_cast<std::size_t>(std::min<std::uint64_t>(kCopyBuffer, body.size() - offset)));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return problem("read the existing file", why);
            if (n == 0) break;
            std::size_t have = 0;
            while (have < static_cast<std::size_t>(n)) {
                const auto got = body.read(offset + have, theirs.data() + have, static_cast<std::size_t>(n) - have);
                if (got < 0) return problem("read the staged message body", why);
                have += static_cast<std::size_t>(got);
            }
            if (std::memcmp(mine.data(), theirs.data(), have) != 0) break;
            offset += have;
        }
        if (offset == body.size()) return true;
    }
    why = "The stored bus file differs from this delivery. Check the retained file before retrying.";
    return false;
}

bool putBody(int dir, const char* name, const Source& body, bool privateMail, std::string& why) {
    // Hold one writer per receipt, including when reclaiming a partial write from a previous process.
    if (::flock(dir, LOCK_EX | LOCK_NB) != 0) return problem("lock the incoming folder", why);
    if (::unlinkat(dir, kPartial, 0) != 0 && errno != ENOENT) return problem("clear the partial file", why);
    const Fd existing(::openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (existing.fd >= 0) return (!privateMail || privateNode(existing.fd, false, why)) && sameFile(existing.fd, body, why);
    if (errno != ENOENT) return problem("open the existing file", why);

    const Fd out(::openat(dir, kPartial, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (out.fd < 0) return problem("create the partial file", why);
    if (privateMail && !privateNode(out.fd, false, why)) return false;
    std::vector<char> buffer(kCopyBuffer);
    for (std::uint64_t offset = 0; offset < body.size();) {
        const auto got = body.read(offset, buffer.data(), buffer.size());
        if (got < 0) return problem("read the staged message body", why);
        std::size_t written = 0;
        while (written < static_cast<std::size_t>(got)) {
            const auto n = ::write(out.fd, buffer.data() + written, static_cast<std::size_t>(got) - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return problem("write the partial file", why);
            written += static_cast<std::size_t>(n);
        }
        offset += written;
    }
    if (!syncToDisk(out.fd)) return problem("sync the file", why);
    // linkat publishes complete bytes and refuses to overwrite a file the AI may have added.
    if (::linkat(dir, kPartial, dir, name, 0) != 0) return problem("publish the file", why);
    if (::unlinkat(dir, kPartial, 0) != 0) return problem("remove the partial file", why);
    return true;
}

} // namespace

namespace {
bool inboxStream(const std::string& recipient, const std::string& stream);

bool prepare(const std::string& workspace, const std::string& address, const std::string& recipient,
             const std::string& stream, const std::string& messageId, const Source& body, BusBody& result,
             std::string& why) {
    result = {};
    why.clear();
    if (!body.file && body.size() <= kBusInlineBytes) {
        result = {std::string(body.head), std::string(body.head)};
        return true;
    }
    const std::filesystem::path path(workspace);
    if (!path.is_absolute() || workspace.find('\0') != std::string::npos) {
        why = "An attached bus message needs an AI instance with an absolute working directory on this server.";
        return false;
    }
    Fd root(::open("/", kDirectory));
    if (root.fd < 0) return problem("open the filesystem root", why);
    for (const auto& part : path.relative_path()) {
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            why = "The receiving AI's working directory contains '..'. Configure its absolute directory.";
            return false;
        }
        const int next = ::openat(root.fd, part.c_str(), kDirectory);
        if (next < 0) return problem("open the receiving AI's workspace", why);
        ::close(root.fd);
        root.fd = next;
    }
    // Hash the receipt identity, never the message or its subject, into a single safe path component: (Redis, recipient,
    // stream, id), as the receipt (sync::BusLane), so the same id on another stream is never given this one's body.
    auto folder = "bus-" + sha256Hex(address + '\0' + recipient + '\0' + stream + '\0' + messageId);
    const Fd incoming(childDirectory(root.fd, "incoming"));
    if (incoming.fd < 0) return problem("open the incoming directory", why);
    // A body staged before 2026-12-12 under (recipient, id), on the recipient's own inbox stream: its replay keeps it.
    if (inboxStream(recipient, stream)) {
        const auto legacy = "bus-" + sha256Hex(recipient + '\0' + messageId);
        struct stat st {};
        if (::fstatat(incoming.fd, legacy.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode)) folder = legacy;
    }
    const Fd dest(childDirectory(incoming.fd, folder.c_str()));
    if (dest.fd < 0) return problem("open the attachment folder", why);
    if (!putBody(dest.fd, kName, body, false, why)) return false;
    // Sync the complete path even on replay: an earlier attempt may have stopped during these syncs.
    if (!syncToDisk(dest.fd) || !syncToDisk(incoming.fd) || !syncToDisk(root.fd))
        return problem("sync the incoming directories", why);
    result = {"[message.txt (" + std::to_string(body.size()) + " bytes)]", "incoming/" + folder + '/' + kName};
    return true;
}
} // namespace

bool prepareBusBody(const std::string& workspace, const std::string& address, const std::string& recipient,
                    const std::string& stream, const BusMessage& message, BusBody& result, std::string& why) {
    return prepare(workspace, address, recipient, stream, message.id, Source{message.body, message.bodyFile.get()},
                   result, why);
}

bool prepareBusBody(const std::string& workspace, const std::string& address, const std::string& recipient,
                    const std::string& stream, const std::string& messageId, const std::string& body, BusBody& result,
                    std::string& why) {
    return prepare(workspace, address, recipient, stream, messageId, Source{body}, result, why);
}

bool loadBusBody(const BusMessage& message, std::string& body, std::string& why, std::size_t maxBytes) {
    why.clear();
    if (message.bodySize() > maxBytes) {
        why = "staged message body exceeds limit";
        return false;
    }
    if (!message.bodyFile) {
        body = message.body;
        return true;
    }
    struct stat st{};
    if (::fstat(message.bodyFile->fd, &st) == 0 && st.st_size > 0 &&
        static_cast<std::uint64_t>(st.st_size) > maxBytes) {
        why = "staged message body exceeds limit";
        return false;
    }
    const Source source{{}, message.bodyFile.get()};
    if (source.size() > maxBytes) {
        why = "staged message body exceeds limit";
        return false;
    }
    body.assign(static_cast<std::size_t>(source.size()), '\0');
    for (std::uint64_t offset = 0; offset < source.size();) {
        const auto got = source.read(offset, body.data() + offset, static_cast<std::size_t>(source.size() - offset));
        if (got <= 0) {
            body.clear();
            return problem("read the staged message body", why);
        }
        offset += static_cast<std::uint64_t>(got);
    }
    return true;
}

std::string canonicalBusAddress(std::string_view address, const std::vector<std::string>& self) {
    if (address.starts_with("redis://")) address.remove_prefix(8);
    if (const auto at = address.rfind('@'); at != address.npos) address.remove_prefix(at + 1);
    std::string_view host = address, port;
    if (address.starts_with('[')) {
        const auto close = address.find(']');
        host = address.substr(0, close == address.npos ? address.npos : close + 1);
        if (close != address.npos && close + 1 < address.size() && address[close + 1] == ':')
            port = address.substr(close + 2);
    } else if (const auto colon = address.rfind(':');
               colon != address.npos && address.find(':') == colon) {
        host = address.substr(0, colon);
        port = address.substr(colon + 1);
    }
    std::string name(host);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto bare = name.size() > 1 && name.front() == '[' && name.back() == ']' ? name.substr(1, name.size() - 2) : name;
    const auto dottedLoopback = [](std::string_view h) {
        if (!h.starts_with("127.")) return false;
        int parts = 0;
        for (std::string_view rest = h; !rest.empty();) {
            const auto dot = rest.find('.');
            const auto part = rest.substr(0, dot);
            if (part.empty() || part.size() > 3 || part.find_first_not_of("0123456789") != part.npos) return false;
            ++parts;
            rest = dot == rest.npos ? std::string_view{} : rest.substr(dot + 1);
        }
        return parts == 4;
    };
    const bool mine = std::any_of(self.begin(), self.end(), [&](const std::string& own) {
        std::string lower(own);
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return !lower.empty() && (lower == bare || lower == name);
    });
    if (bare == "localhost" || bare == "::1" || dottedLoopback(bare) || mine) name = "127.0.0.1";
    std::string digits(port);
    const auto first = digits.find_first_not_of('0');
    digits = first == digits.npos ? std::string() : digits.substr(first);
    if (digits.empty()) digits = "6379";
    return name + ":" + digits;
}

std::string busInboxStream(const std::string& recipient, bool prefixed) {
    return "bus:" + sync::outsideBusName(recipient, prefixed);
}

namespace {
bool inboxStream(const std::string& recipient, const std::string& stream) {
    return stream == busInboxStream(recipient, false) || stream == busInboxStream(recipient, true);
}

// The retained envelope's directory: (address, recipient, stream, id) since 2026-12-12; (address, recipient, id) for
// one retained before, read on the recipient's own inbox stream only.
std::string retainedKey(const std::string& address, const std::string& recipient, const std::string& stream,
                        const std::string& id) {
    return sha256Hex(address + '\0' + recipient + '\0' + stream + '\0' + id);
}
std::string legacyRetainedKey(const std::string& address, const std::string& recipient, const std::string& id) {
    return sha256Hex(address + '\0' + recipient + '\0' + id);
}
} // namespace

sync::BusLane busLane(const std::string& address, const std::string& recipient, const std::string& stream) {
    return {sha256Hex(address + '\0' + stream).substr(0, 32), inboxStream(recipient, stream)};
}

bool filteredBusRetained(int serverDirFd, const std::string& address, const std::string& recipient,
                         const std::string& stream, const std::string& id) {
    const auto retained = [&](const std::string& key) {
        const std::string path = "bus-filtered/" + key + "/envelope.bin";
        struct stat st {};
        return ::fstatat(serverDirFd, path.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode);
    };
    return retained(retainedKey(address, recipient, stream, id)) ||
           (inboxStream(recipient, stream) && retained(legacyRetainedKey(address, recipient, id)));
}

bool retainFilteredBus(int serverDirFd, const std::string& address, const std::string& recipient,
                       const std::string& stream, const BusMessage& message, std::string& why) {
    why.clear();
    const Fd mail(childDirectory(serverDirFd, "bus-filtered"));
    if (mail.fd < 0) return problem("open the private retained mail directory", why);
    if (!privateNode(mail.fd, true, why)) return false;
    const auto key = retainedKey(address, recipient, stream, message.id);
    const Fd dest(childDirectory(mail.fd, key.c_str()));
    if (dest.fd < 0) return problem("open the retained message directory", why);
    if (!privateNode(dest.fd, true, why)) return false;

    // NBUS v1 is the complete decoded delivery. Each field has a little-endian u32 byte length,
    // so embedded newlines and NULs round-trip without interpretation. The body is last: a staged one is copied
    // from its file after the fields before it, a buffer at a time.
    store::Writer record;
    constexpr std::array<std::uint8_t, 5> tag{'N', 'B', 'U', 'S', 1};
    const std::array fields{&address, &recipient, &message.id, &message.from, &message.replyTo, &message.subject};
    record.out().reserve(message.body.size() + message.subject.size() + 512);
    record.raw(tag);
    for (const auto* field : fields) {
        if (field->size() > std::numeric_limits<std::uint32_t>::max()) {
            why = "A field exceeds the retained envelope format's size limit.";
            return false;
        }
        record.str(*field);
    }
    // A u32 length: 4 GiB, eight times the most a field of the bus's Redis holds (512 MiB), so never reached by mail.
    if (message.bodySize() > std::numeric_limits<std::uint32_t>::max()) {
        why = "The message body exceeds the retained envelope format's 4 GiB field.";
        return false;
    }
    record.u32(static_cast<std::uint32_t>(message.bodySize()));
    if (!message.bodyFile) record.raw({reinterpret_cast<const std::uint8_t*>(message.body.data()), message.body.size()});
    const auto& bytes = record.out();
    const Source source{{reinterpret_cast<const char*>(bytes.data()), bytes.size()}, message.bodyFile.get()};
    if (!putBody(dest.fd, "envelope.bin", source, true, why)) return false;
    // This includes replay after publishing a file but before completing the original directory syncs.
    if (!syncToDisk(dest.fd) || !syncToDisk(mail.fd) || !syncToDisk(serverDirFd))
        return problem("sync the private retained mail directories", why);
    return true;
}

} // namespace nexus::server
