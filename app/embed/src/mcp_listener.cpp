#include "mcp_listener.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace nexus::embed {

namespace {

constexpr std::size_t kMaxConnections = 8;
constexpr auto kIdleLimit = std::chrono::seconds(120);

void set_cloexec_nonblock(int fd) {
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
}

struct Conn {
    int fd = -1;
    HttpRequestParser parser;
    std::string out;
    bool close_after = false;
    std::chrono::steady_clock::time_point last;
};

} // namespace

McpListener::~McpListener() { stop(); }

Status McpListener::start(McpCore* core) {
    core_ = core;
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return Status::failed("MCP server: socket: errno " + std::to_string(errno));
    set_cloexec_nonblock(listen_fd_);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        const int err = errno;
        ::close(listen_fd_);
        listen_fd_ = -1;
        return Status::failed("MCP server: bind 127.0.0.1: errno " + std::to_string(err));
    }
    socklen_t len = sizeof a;
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&a), &len) != 0 || ::listen(listen_fd_, 8) != 0) {
        const int err = errno;
        ::close(listen_fd_);
        listen_fd_ = -1;
        return Status::failed("MCP server: listen: errno " + std::to_string(err));
    }
    port_ = ntohs(a.sin_port);
    core_->set_port(port_);
    if (::pipe(wake_) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return Status::failed("MCP server: pipe: errno " + std::to_string(errno));
    }
    set_cloexec_nonblock(wake_[0]);
    set_cloexec_nonblock(wake_[1]);
    stopping_ = false;
    thread_ = std::thread([this] { run(); });
    return Status::ok();
}

void McpListener::stop() {
    if (thread_.joinable()) {
        stopping_ = true;
        const char b = 1;
        (void)!::write(wake_[1], &b, 1);
        thread_.join();
    }
    for (int* fd : {&listen_fd_, &wake_[0], &wake_[1]}) {
        if (*fd >= 0) ::close(*fd);
        *fd = -1;
    }
}

void McpListener::run() {
    std::vector<Conn> conns;
    while (!stopping_) {
        std::vector<pollfd> pfds;
        pfds.push_back({wake_[0], POLLIN, 0});
        pfds.push_back({listen_fd_, POLLIN, 0});
        for (const auto& c : conns) pfds.push_back({c.fd, static_cast<short>(c.out.empty() ? POLLIN : POLLOUT), 0});
        const int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 1000);
        if (pr < 0 && errno != EINTR) break;
        if (stopping_) break;
        const auto now = std::chrono::steady_clock::now();

        if (pfds[1].revents & POLLIN) {
            for (;;) {
                sockaddr_in peer{};
                socklen_t plen = sizeof peer;
                const int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &plen);
                if (fd < 0) break;
                set_cloexec_nonblock(fd);
                if (peer.sin_family != AF_INET || peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK) ||
                    conns.size() >= kMaxConnections) {
                    ::close(fd);
                    continue;
                }
#if defined(SO_NOSIGPIPE)
                const int one = 1;
                (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                Conn c;
                c.fd = fd;
                c.last = now;
                conns.push_back(std::move(c));
            }
        }

        for (std::size_t i = 0; i < conns.size(); ++i) {
            Conn& c = conns[i];
            const short re = (i + 2 < pfds.size() && pfds[i + 2].fd == c.fd) ? pfds[i + 2].revents : 0;
            bool drop = false;
            if (re & (POLLERR | POLLNVAL)) drop = true;
            if (!drop && !c.out.empty() && (re & POLLOUT)) {
#if defined(MSG_NOSIGNAL)
                const ssize_t w = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL);
#else
                const ssize_t w = ::send(c.fd, c.out.data(), c.out.size(), 0);
#endif
                if (w > 0) {
                    c.out.erase(0, static_cast<std::size_t>(w));
                    c.last = now;
                    if (c.out.empty() && c.close_after) drop = true;
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    drop = true;
                }
            } else if (!drop && c.out.empty() && (re & (POLLIN | POLLHUP))) {
                char buf[16384];
                const ssize_t n = ::recv(c.fd, buf, sizeof buf, 0);
                if (n == 0) {
                    drop = true;
                } else if (n < 0) {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) drop = true;
                } else {
                    c.last = now;
                    std::string pending(buf, static_cast<std::size_t>(n));
                    // Serve every complete request in what arrived (pipelining), one at a time.
                    for (;;) {
                        const auto st = c.parser.feed(pending);
                        pending.clear();
                        if (st == HttpRequestParser::State::NeedMore) break;
                        if (st == HttpRequestParser::State::Error) {
                            HttpResponse r;
                            r.status = c.parser.error_status();
                            r.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
                            r.body = c.parser.error() + "\n";
                            c.out += r.serialize(false);
                            c.close_after = true;
                            break;
                        }
                        const HttpRequest& req = c.parser.request();
                        const auto conn_h = req.headers.find("connection");
                        const bool keep = req.version == "HTTP/1.1" &&
                                          !(conn_h != req.headers.end() && conn_h->second == "close");
                        c.out += core_->handle(req).serialize(keep);
                        if (!keep) {
                            c.close_after = true;
                            break;
                        }
                        pending = c.parser.take_leftover();
                        c.parser.reset();
                        if (pending.empty()) break;
                    }
                }
            }
            if (!drop && now - c.last > kIdleLimit) drop = true;
            if (drop) {
                ::close(c.fd);
                c.fd = -1;
            }
        }
        conns.erase(std::remove_if(conns.begin(), conns.end(), [](const Conn& c) { return c.fd < 0; }), conns.end());
    }
    for (auto& c : conns) ::close(c.fd);
}

} // namespace nexus::embed
