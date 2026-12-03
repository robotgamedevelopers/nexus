#include "overlay_toggle.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace nexus {

namespace {

constexpr char kWord[] = "toggle\n";
constexpr char kAnswer[] = "ok\n";
constexpr int kWaitMs = 2000;

bool addressOf(const std::string& path, sockaddr_un* out, std::string* why) {
    std::memset(out, 0, sizeof *out);
    out->sun_family = AF_UNIX;
    if (path.size() >= sizeof out->sun_path) {
        *why = "the toggle socket's path is too long for a socket (" + std::to_string(path.size()) + " bytes): " + path;
        return false;
    }
    std::memcpy(out->sun_path, path.data(), path.size());
    return true;
}

void closeOnExec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags >= 0) ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

// Reads up to `size` bytes within kWaitMs in all; the count read, or -1.
long readSome(int fd, char* data, std::size_t size) {
    pollfd p{fd, POLLIN, 0};
    int ready;
    do {
        ready = ::poll(&p, 1, kWaitMs);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0) return -1;
    long n;
    do {
        n = ::read(fd, data, size);
    } while (n < 0 && errno == EINTR);
    return n;
}

bool writeAll(int fd, const char* data, std::size_t size) {
    while (size > 0) {
        const long n = ::send(fd, data, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        size -= std::size_t(n);
    }
    return true;
}

class Listener final : public OverlayToggle {
public:
    Listener(int listener, int stopRead, int stopWrite, std::string path, std::function<void()> wake)
        : listener_(listener), stopRead_(stopRead), stopWrite_(stopWrite), path_(std::move(path)),
          wake_(std::move(wake)), thread_([this] { serve(); }) {}

    ~Listener() override {
        const char byte = 0;
        (void)!::write(stopWrite_, &byte, 1);
        thread_.join();
        ::close(listener_);
        ::close(stopRead_);
        ::close(stopWrite_);
        ::unlink(path_.c_str());
    }

    unsigned take() override { return pending_.exchange(0); }

private:
    void serve() {
        for (;;) {
            pollfd fds[2] = {{listener_, POLLIN, 0}, {stopRead_, POLLIN, 0}};
            const int ready = ::poll(fds, 2, -1);
            if (ready < 0 && errno == EINTR) continue;
            if (ready < 0 || (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) return;
            if (!(fds[0].revents & POLLIN)) continue;
            const int peer = ::accept(listener_, nullptr, nullptr);
            if (peer < 0) continue;
            closeOnExec(peer);
            char word[sizeof kWord] = {};
            std::size_t have = 0;
            while (have < sizeof kWord - 1) {
                const long n = readSome(peer, word + have, sizeof kWord - 1 - have);
                if (n <= 0) break;
                have += std::size_t(n);
            }
            if (have == sizeof kWord - 1 && std::memcmp(word, kWord, have) == 0) {
                pending_.fetch_add(1);
                wake_();
                writeAll(peer, kAnswer, sizeof kAnswer - 1);
            }
            ::close(peer);
        }
    }

    int listener_;
    int stopRead_;
    int stopWrite_;
    std::string path_;
    std::function<void()> wake_;
    std::atomic<unsigned> pending_{0};
    std::thread thread_;
};

} // namespace

std::string overlayTogglePath(const std::string& clientHome) {
    return clientHome + "/toggle.sock";
}

std::unique_ptr<OverlayToggle> OverlayToggle::start(const std::string& path, std::function<void()> wake,
                                                    std::string* why) {
    sockaddr_un address;
    if (!addressOf(path, &address, why)) return nullptr;
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        *why = std::string("cannot make the toggle socket: ") + std::strerror(errno);
        return nullptr;
    }
    closeOnExec(listener);
    // The file of a window that ended: this window holds the client home, so no live window listens on it.
    ::unlink(path.c_str());
    const mode_t before = ::umask(0177);
    const int bound = ::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address);
    const int bindError = errno;
    ::umask(before);
    int stop[2] = {-1, -1};
    if (bound != 0 || ::listen(listener, 8) != 0 || ::pipe(stop) != 0) {
        *why = "cannot listen on " + path + ": " + std::strerror(bound != 0 ? bindError : errno);
        ::close(listener);
        if (bound == 0) ::unlink(path.c_str());
        return nullptr;
    }
    closeOnExec(stop[0]);
    closeOnExec(stop[1]);
    return std::make_unique<Listener>(listener, stop[0], stop[1], path, std::move(wake));
}

bool requestOverlayToggle(const std::string& path, std::string* why) {
    sockaddr_un address;
    if (!addressOf(path, &address, why)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        *why = std::string("cannot make a socket: ") + std::strerror(errno);
        return false;
    }
    closeOnExec(fd);
    int connected;
    do {
        connected = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address);
    } while (connected != 0 && errno == EINTR);
    if (connected != 0) {
        *why = errno == ENOENT || errno == ECONNREFUSED
            ? "no nexus window is running here (nothing listens on " + path + "): start it with `nexus`, or log in "
              "again so that its login item starts it"
            : "cannot reach the window on " + path + ": " + std::strerror(errno);
        ::close(fd);
        return false;
    }
    char answer[sizeof kAnswer] = {};
    const bool sent = writeAll(fd, kWord, sizeof kWord - 1);
    const long n = sent ? readSome(fd, answer, sizeof kAnswer - 1) : -1;
    ::close(fd);
    if (n != long(sizeof kAnswer - 1) || std::memcmp(answer, kAnswer, sizeof kAnswer - 1) != 0) {
        *why = "the window on " + path + " did not answer the toggle within " + std::to_string(kWaitMs / 1000) + " s";
        return false;
    }
    return true;
}

} // namespace nexus
