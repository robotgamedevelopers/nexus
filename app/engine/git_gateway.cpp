#include "app/engine/git_gateway.h"

#include <chrono>
#include <deque>
#include <utility>

#include "app/broker/git_routes.h"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Handle;
using core::platform::Status;

namespace {

using Clock = std::chrono::steady_clock;

#if !defined(_WIN32)
bool set_flags(int fd, bool nonblocking) {
    const int fl = ::fcntl(fd, F_GETFL);
    return fl >= 0 && ::fcntl(fd, F_SETFL, nonblocking ? fl | O_NONBLOCK : fl & ~O_NONBLOCK) == 0 &&
           ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

int most_descriptors() {
    struct rlimit r{};
    if (::getrlimit(RLIMIT_NOFILE, &r) != 0 || r.rlim_cur == RLIM_INFINITY || r.rlim_cur > 1u << 20) return 1 << 20;
    return static_cast<int>(r.rlim_cur);
}
#endif

}  // namespace

struct GitGateway::Unnamed {
    Handle fd;
    std::string held;
    Clock::time_point until;
};

GitGateway::GitGateway(Limits limits) : limits_(limits) {}
GitGateway::~GitGateway() { close(); }

bool GitGateway::read_line(const std::string& line, std::string& token, std::string& service, std::string& repository) {
    const std::size_t a = line.find(' ');
    const std::size_t b = a == std::string::npos ? a : line.find(' ', a + 1);
    if (b == std::string::npos || line.find(' ', b + 1) != std::string::npos || line.size() > kMostLine) return false;
    for (const char c : line) {
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    }
    token = line.substr(0, a);
    service = line.substr(a + 1, b - a - 1);
    repository = line.substr(b + 1);
    return token.size() == 64 && !repository.empty() && (service == "git-upload-pack" || service == "git-receive-pack");
}

std::string GitGateway::token_of(const std::string& ai, bool home_only) {
    std::lock_guard<std::mutex> lock(mu_);
    std::string& token = tokens_[{ai, home_only}];
    if (token.empty()) {
        unsigned char raw[32];
        if (!core::platform::random_bytes(raw, sizeof raw).ok()) return {};
        static const char* const kHex = "0123456789abcdef";
        for (const unsigned char b : raw) {
            token += kHex[b >> 4];
            token += kHex[b & 15];
        }
    }
    return token;
}

void GitGateway::name(GitAsk& ask, const std::string& token) {
    // Every one is compared whole, so the time taken says nothing of any.
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& [whose, theirs] : tokens_) {
        unsigned char differs = theirs.size() == token.size() && !theirs.empty() ? 0 : 1;
        for (std::size_t i = 0; i < token.size() && i < theirs.size(); ++i) {
            differs = static_cast<unsigned char>(differs | (token[i] ^ theirs[i]));
        }
        if (differs == 0) {
            ask.ai = whose.first;
            ask.home_only = whose.second;
        }
    }
}

std::vector<GitAsk> GitGateway::take() {
    std::lock_guard<std::mutex> lock(mu_);
    return std::exchange(asks_, {});
}

#if defined(_WIN32)

Status GitGateway::open(std::function<void()>) { return Status{Code::invalid, 0, "no git gateway on this platform"}; }
void GitGateway::close() {}
void GitGateway::run() {}
bool GitGateway::hear(Unnamed&) { return false; }
void refuse_git(GitAsk& ask, const std::string&) { ask.connection.reset(); }

#else

Status GitGateway::open(std::function<void()> wake) {
    const auto failed = [](const char* what) { return Status{Code::os, errno, std::string("git gateway: ") + what}; };
    Handle listener(::socket(AF_INET, SOCK_STREAM, 0));
    if (!listener.valid() || !set_flags(static_cast<int>(listener.get()), true)) return failed("no socket");
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof at;
    const int fd = static_cast<int>(listener.get());
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0 || ::listen(fd, 128) != 0 ||
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&at), &size) != 0) {
        return failed("cannot listen on 127.0.0.1");
    }
    int stop[2];
    if (::pipe(stop) != 0) return failed("no pipe");
    stop_read_ = Handle(stop[0]);
    stop_write_ = Handle(stop[1]);
    if (!set_flags(stop[0], true) || !set_flags(stop[1], true)) return failed("no pipe");
    listener_ = std::move(listener);
    port_ = ntohs(at.sin_port);
    wake_ = std::move(wake);
    thread_ = std::thread([this] { run(); });
    return {};
}

void GitGateway::close() {
    if (thread_.joinable()) {
        stop_write_.reset();
        thread_.join();
    }
    listener_.reset();
    stop_read_.reset();
    std::lock_guard<std::mutex> lock(mu_);
    asks_.clear();
}

bool GitGateway::hear(Unnamed& c) {
    char buf[kMostLine + 1];
    const ssize_t n = ::recv(static_cast<int>(c.fd.get()), buf, sizeof buf, 0);
    if (n < 0) return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
    if (n == 0) return false;
    c.held.append(buf, static_cast<std::size_t>(n));
    const std::size_t end = c.held.find('\n');
    if (end == std::string::npos) return c.held.size() <= kMostLine;
    GitAsk ask;
    std::string token;
    const bool whole = end + 1 == c.held.size() && read_line(c.held.substr(0, end), token, ask.service, ask.repository);
    if (whole) name(ask, token);
    (void)set_flags(static_cast<int>(c.fd.get()), false);
    ask.connection = std::make_shared<Handle>(std::move(c.fd));
    if (ask.ai.empty()) {
        refuse_git(ask, "this is not an AI of this server, or its session is from before the server started again");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        asks_.push_back(std::move(ask));
    }
    if (wake_) wake_();
    return false;
}

void GitGateway::run() {
    std::deque<Unnamed> unnamed;  // the oldest first
    const int fd_most = most_descriptors() - limits_.descriptors_to_leave;
    std::vector<pollfd> polled;
    while (true) {
        polled.clear();
        polled.push_back({static_cast<int>(stop_read_.get()), POLLIN, 0});
        polled.push_back({static_cast<int>(listener_.get()), POLLIN, 0});
        for (const Unnamed& c : unnamed) polled.push_back({static_cast<int>(c.fd.get()), POLLIN, 0});
        int wait = -1;
        if (!unnamed.empty()) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(unnamed.front().until - Clock::now()).count();
            wait = left < 0 ? 0 : static_cast<int>(left) + 1;
        }
        if (::poll(polled.data(), static_cast<nfds_t>(polled.size()), wait) < 0 && errno != EINTR) return;
        if (polled[0].revents != 0) return;
        std::deque<Unnamed> kept;
        const Clock::time_point now = Clock::now();
        for (std::size_t i = 0; i < unnamed.size(); ++i) {
            const bool stays = polled[i + 2].revents != 0 ? hear(unnamed[i]) : true;
            if (stays && now < unnamed[i].until) kept.push_back(std::move(unnamed[i]));
        }
        unnamed.swap(kept);
        if (polled[1].revents == 0) continue;
        while (true) {
            const int fd = ::accept(static_cast<int>(listener_.get()), nullptr, nullptr);
            if (fd < 0 && (errno == EMFILE || errno == ENFILE)) {
                // It stays in the listener's queue and the poll returns at once: not a loop that takes a processor.
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (fd < 0) break;
            Handle h(fd);
            if (fd >= fd_most || !set_flags(fd, true)) continue;
            int on = 1;
#if defined(SO_NOSIGPIPE)
            (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
            // An AI's side that is gone with its machine asleep is found by the system, not kept for ever.
            (void)::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
            if (unnamed.size() >= limits_.unnamed) unnamed.pop_front();
            unnamed.push_back(Unnamed{std::move(h), {}, now + std::chrono::milliseconds(limits_.name_within_ms)});
        }
    }
}

void refuse_git(GitAsk& ask, const std::string& why) {
    if (!ask.connection || !ask.connection->valid()) return;
    const int fd = static_cast<int>(ask.connection->get());
    const std::string packet = broker::git_error_packet(why);
#if defined(MSG_NOSIGNAL)
    constexpr int kFlags = MSG_NOSIGNAL | MSG_DONTWAIT;
#else
    constexpr int kFlags = MSG_DONTWAIT;
#endif
    // Nothing was sent on it before, so its buffer takes one packet whole.
    const ssize_t sent = ::send(fd, packet.data(), packet.size(), kFlags);
    (void)sent;
    (void)::shutdown(fd, SHUT_WR);
    ask.connection->reset();
}

#endif

}  // namespace nexus::app::engine
