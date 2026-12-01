#include "server/bus_frame.h"

#include "driver/protocol.h"
#include "server/bus_attachment.h"
#include "sync/bus_peer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace nexus::server {
namespace {

bool streamId(std::string_view s) {
    const auto dash = s.find('-');
    return dash != std::string_view::npos && dash > 0 && dash + 1 < s.size() &&
        s.find_first_not_of("0123456789") == dash &&
        s.find_first_not_of("0123456789", dash + 1) == std::string_view::npos;
}

constexpr std::size_t kBodyField = 4;
// The envelope's fields before the body, held in memory: the ids are stream ids, and nova's bus can name non-AI
// publishers longer than the registry's 128-byte limit, so the sender and the subject take a driver line each.
constexpr std::array<std::size_t, kBodyField> kLimits{64, driver::kMaxLineBytes, 64, driver::kMaxLineBytes};

} // namespace

BusFrame::~BusFrame() { closeStage(); }

void BusFrame::closeStage() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

void BusFrame::reset(int stagingDir) {
    closeStage();
    stagingDir_ = stagingDir;
    msg_ = {};
    ended_ = escaped_ = spilled_ = false;
    field_ = 0;
    pending_ = {};
    written_ = 0;
    problem_.clear();
}

bool BusFrame::stage() {
    if (stagingDir_ < 0) {
        problem_ = "the message bus has no staging directory for a body over " + std::to_string(kBusInlineBytes) +
                   " bytes";
        return false;
    }
    // A name of this process's own, made exclusively and unlinked at once: the file is the descriptor's alone.
    static std::atomic<unsigned long long> counter{0};
    for (int attempt = 0; attempt < 64; ++attempt) {
        const std::string name = ".bus-body-" + std::to_string(::getpid()) + "-" + std::to_string(++counter);
        const int fd = ::openat(stagingDir_, name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0 && errno == EEXIST) continue;
        if (fd < 0) break;
        if (::unlinkat(stagingDir_, name.c_str(), 0) != 0) {
            const int error = errno;
            ::close(fd);
            errno = error;
            break;
        }
        fd_ = fd;
        return true;
    }
    problem_ = std::string("could not make a private file for the message body: ") + std::strerror(errno);
    return false;
}

bool BusFrame::flush() {
    std::size_t done = 0;
    while (done < pending_.size()) {
        const auto n = ::write(fd_, pending_.data() + done, pending_.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            problem_ = std::string("could not write the message body to its private file: ") +
                       (n < 0 ? std::strerror(errno) : "no progress");
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    written_ += pending_.size();
    pending_.clear();
    return true;
}

// The body in memory while it fits kBusInlineBytes; once it would not, the file is made, what was held goes into the
// buffer, and the buffer is written each time it holds kBusStageBuffer (models/BusBodyStaging.tla Feed).
bool BusFrame::appendBody(std::string_view bytes) {
    if (!spilled_) {
        if (bytes.size() <= inline_ - msg_.body.size()) {
            msg_.body.append(bytes);
            return true;
        }
        if (!stage()) return false;
        spilled_ = true;
        pending_.reserve(kBusStageBuffer);
        pending_.append(msg_.body);
        msg_.body = std::string();
    }
    while (!bytes.empty()) {
        const auto n = std::min(bytes.size(), kBusStageBuffer - pending_.size());
        pending_.append(bytes.substr(0, n));
        bytes.remove_prefix(n);
        if (pending_.size() == kBusStageBuffer && !flush()) return false;
    }
    return true;
}

BusFrame::Fed BusFrame::feed(std::string_view bytes) {
    const std::array<std::string*, kBodyField> fields{&msg_.id, &msg_.from, &msg_.replyTo, &msg_.subject};
    while (!bytes.empty()) {
        if (ended_) return Fed::Invalid;
        const bool body = field_ == kBodyField;
        if (escaped_) {
            if (field_ == 1 || (!body && fields[field_]->size() == kLimits[field_])) return Fed::Invalid; // bus names hold no escapes
            char c;
            switch (bytes.front()) {
            case 't': c = '\t'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case '\\': c = '\\'; break;
            default: return Fed::Invalid;
            }
            if (body) {
                if (!appendBody({&c, 1})) return Fed::Storage;
            } else {
                fields[field_]->push_back(c);
            }
            escaped_ = false;
            bytes.remove_prefix(1);
            continue;
        }
        const auto n = std::min(bytes.find_first_of("\\\t\r\n"), bytes.size());
        if (body) {
            if (!appendBody(bytes.substr(0, n))) return Fed::Storage;
        } else {
            auto& out = *fields[field_];
            if (n > kLimits[field_] - out.size()) return Fed::Invalid;
            out.append(bytes.substr(0, n));
        }
        bytes.remove_prefix(n);
        if (bytes.empty()) break;
        switch (bytes.front()) {
        case '\\': escaped_ = true; break;
        case '\t':
            if (body) return Fed::Invalid;
            ++field_;
            break;
        case '\n':
            if (!body || !streamId(msg_.id) || !sync::busEnvelopeSender(msg_.from) ||
                (msg_.replyTo != "-" && !streamId(msg_.replyTo))) return Fed::Invalid;
            if (msg_.replyTo == "-") msg_.replyTo.clear();
            if (spilled_) {
                if (!flush()) return Fed::Storage;
                msg_.bodyFile = std::make_shared<const BusBodyFile>(fd_, written_);
                fd_ = -1;
                pending_ = std::string();
            }
            ended_ = true;
            break;
        default: return Fed::Invalid; // an unescaped carriage return
        }
        bytes.remove_prefix(1);
    }
    return Fed::Ok;
}

} // namespace nexus::server
