// nexus embed, part B: the in-library egress proxy (egress_proxy.h).
#include "egress_proxy.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>

namespace nexus::app::embed_wall {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

void no_sigpipe(int fd) {
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    (void)fd;
#endif
}

bool send_all(int fd, const char* p, std::size_t n) {
    while (n > 0) {
        const ssize_t w = ::send(fd, p, n, kSendFlags);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}

bool from_sockaddr(const sockaddr* sa, egress::Address& out) {
    if (sa == nullptr) return false;
    if (sa->sa_family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(sa);
        const auto* b = reinterpret_cast<const std::uint8_t*>(&in->sin_addr);
        out = egress::Address::v4(b[0], b[1], b[2], b[3]);
        return true;
    }
    if (sa->sa_family == AF_INET6) {
        const auto* in6 = reinterpret_cast<const sockaddr_in6*>(sa);
        std::array<std::uint8_t, 16> b{};
        std::memcpy(b.data(), &in6->sin6_addr, 16);
        out = egress::Address::v6(b);
        return true;
    }
    return false;
}

}  // namespace

void relay_both_ways(int a, int b) {
    bool a_open = true;
    bool b_open = true;
    char buf[16384];
    while (a_open || b_open) {
        pollfd p[2] = {{a, static_cast<short>(a_open ? POLLIN : 0), 0}, {b, static_cast<short>(b_open ? POLLIN : 0), 0}};
        const int r = ::poll(p, 2, -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        for (int i = 0; i < 2; ++i) {
            if (p[i].revents == 0) continue;
            const int from = i == 0 ? a : b;
            const int to = i == 0 ? b : a;
            const ssize_t n = ::recv(from, buf, sizeof(buf), 0);
            if (n > 0) {
                if (!send_all(to, buf, static_cast<std::size_t>(n))) return;
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                (void)::shutdown(to, SHUT_WR);
                (i == 0 ? a_open : b_open) = false;
            }
        }
    }
}

std::vector<egress::Address> resolve_host(const std::string& host, std::string& err) {
    std::vector<egress::Address> out;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    const int rc = ::getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rc != 0) {
        err = ::gai_strerror(rc);
        return out;
    }
    for (addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
        egress::Address a;
        if (from_sockaddr(ai->ai_addr, a)) {
            bool dup = false;
            for (const auto& o : out) dup = dup || o == a;
            if (!dup) out.push_back(a);
        }
    }
    ::freeaddrinfo(res);
    return out;
}

int connect_address(const egress::Address& a, std::uint16_t port, int timeout_ms, std::string& err) {
    sockaddr_storage ss{};
    socklen_t len = 0;
    if (a.family == 4) {
        auto* in = reinterpret_cast<sockaddr_in*>(&ss);
        in->sin_family = AF_INET;
        in->sin_port = htons(port);
        std::memcpy(&in->sin_addr, a.bytes.data(), 4);
        len = sizeof(sockaddr_in);
    } else {
        auto* in6 = reinterpret_cast<sockaddr_in6*>(&ss);
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons(port);
        std::memcpy(&in6->sin6_addr, a.bytes.data(), 16);
        len = sizeof(sockaddr_in6);
    }
    const int fd = ::socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        err = std::string("socket: ") + std::strerror(errno);
        return -1;
    }
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    no_sigpipe(fd);
    const int fl = ::fcntl(fd, F_GETFL);
    (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&ss), len);
    if (rc != 0 && errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        rc = ::poll(&p, 1, timeout_ms);
        if (rc == 1) {
            int soerr = 0;
            socklen_t sl = sizeof(soerr);
            (void)::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
            if (soerr != 0) {
                errno = soerr;
                rc = -1;
            } else {
                rc = 0;
            }
        } else {
            if (rc == 0) errno = ETIMEDOUT;
            rc = -1;
        }
    }
    if (rc != 0) {
        err = std::string("connect: ") + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    (void)::fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    return fd;
}

std::vector<egress::Address> own_interface_addresses() {
    std::vector<egress::Address> out;
    ifaddrs* ifs = nullptr;
    if (::getifaddrs(&ifs) != 0) return out;
    for (ifaddrs* i = ifs; i != nullptr; i = i->ifa_next) {
        egress::Address a;
        if (from_sockaddr(i->ifa_addr, a)) out.push_back(a);
    }
    ::freeifaddrs(ifs);
    return out;
}

EgressProxy::EgressProxy(Options opts) : opts_(std::move(opts)) {
    if (!opts_.resolve) opts_.resolve = resolve_host;
    if (!opts_.connect) {
        opts_.connect = [](const egress::Address& a, std::uint16_t port, std::string& err) {
            return connect_address(a, port, 10000, err);
        };
    }
    if (!opts_.own_addresses) opts_.own_addresses = own_interface_addresses;
}

Status EgressProxy::start(Options opts, std::uint16_t port, std::unique_ptr<EgressProxy>& out) {
    out.reset();
    std::unique_ptr<EgressProxy> p(new EgressProxy(std::move(opts)));
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return Status::refused("proxy_listen", std::string("egress proxy socket: ") + std::strerror(errno));
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 || ::listen(fd, 64) != 0) {
        const std::string e = std::strerror(errno);
        ::close(fd);
        return Status::refused("proxy_listen", "egress proxy cannot listen on 127.0.0.1:" + std::to_string(port) +
                                                   ": " + e);
    }
    socklen_t len = sizeof(sa);
    (void)::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len);
    p->port_ = ntohs(sa.sin_port);
    p->listeners_.push_back(fd);
    if (::pipe(p->wake_) != 0) {
        return Status::refused("proxy_listen", std::string("egress proxy pipe: ") + std::strerror(errno));
    }
    for (int w : p->wake_) (void)::fcntl(w, F_SETFD, FD_CLOEXEC);
    EgressProxy* raw = p.get();
    p->acceptor_ = std::thread([raw] { raw->accept_loop(); });
    out = std::move(p);
    return Status::good();
}

EgressProxy::~EgressProxy() {
    stop();
    for (int w : wake_) {
        if (w >= 0) ::close(w);
    }
}

Status EgressProxy::serve_listener(int listen_fd) {
    if (listen_fd < 0) return Status::refused("proxy_listen", "bad listener descriptor");
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (stopping_) {
            ::close(listen_fd);
            return Status::refused("proxy_stopped", "egress proxy is stopping");
        }
        listeners_.push_back(listen_fd);
    }
    const char c = 'l';
    if (::write(wake_[1], &c, 1) < 0) {}
    return Status::good();
}

void EgressProxy::stop() {
    if (stopping_.exchange(true)) {
        if (acceptor_.joinable()) acceptor_.join();
        return;
    }
    const char c = 's';
    if (wake_[1] >= 0 && ::write(wake_[1], &c, 1) < 0) {}
    if (acceptor_.joinable()) acceptor_.join();
    std::unique_lock<std::mutex> lk(mu_);
    for (int fd : listeners_) ::close(fd);
    listeners_.clear();
    for (int fd : open_fds_) (void)::shutdown(fd, SHUT_RDWR);
    idle_.wait(lk, [this] { return active_ == 0; });
}

std::vector<std::string> EgressProxy::log_lines() const {
    std::lock_guard<std::mutex> lk(mu_);
    return lines_;
}

void EgressProxy::note(const std::string& line) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        lines_.push_back(line);
    }
    if (opts_.log) opts_.log(line);
}

void EgressProxy::track(int fd) {
    std::lock_guard<std::mutex> lk(mu_);
    open_fds_.push_back(fd);
}

void EgressProxy::untrack(int fd) {
    std::lock_guard<std::mutex> lk(mu_);
    for (std::size_t i = 0; i < open_fds_.size(); ++i) {
        if (open_fds_[i] == fd) {
            open_fds_.erase(open_fds_.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
}

void EgressProxy::accept_loop() {
    while (!stopping_) {
        std::vector<pollfd> p;
        {
            std::lock_guard<std::mutex> lk(mu_);
            p.push_back({wake_[0], POLLIN, 0});
            for (int fd : listeners_) p.push_back({fd, POLLIN, 0});
        }
        const int r = ::poll(p.data(), static_cast<nfds_t>(p.size()), -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (p[0].revents != 0) {
            char buf[16];
            if (::read(wake_[0], buf, sizeof(buf)) < 0) {}
            if (stopping_) return;
        }
        for (std::size_t i = 1; i < p.size(); ++i) {
            if ((p[i].revents & POLLIN) == 0) continue;
            const int c = ::accept(p[i].fd, nullptr, nullptr);
            if (c < 0) continue;
            (void)::fcntl(c, F_SETFD, FD_CLOEXEC);
            no_sigpipe(c);
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (stopping_) {
                    ::close(c);
                    return;
                }
                ++active_;
                open_fds_.push_back(c);
            }
            std::thread([this, c] {
                serve(c);
                untrack(c);
                ::close(c);
                std::lock_guard<std::mutex> lk(mu_);
                --active_;
                idle_.notify_all();
            }).detach();
        }
    }
}

void EgressProxy::serve(int client) {
    std::string head;
    egress::Head h;
    char buf[2048];
    for (;;) {
        h = egress::parse_head(head);
        if (h.kind != egress::Head::Kind::need_more) break;
        pollfd p{client, POLLIN, 0};
        const int r = ::poll(&p, 1, opts_.head_timeout_ms);
        if (r <= 0) {
            ++refused_;
            note("REFUSED (no request head within the limit)");
            return;
        }
        const ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) return;
        head.append(buf, static_cast<std::size_t>(n));
    }
    auto refuse = [&](int code, const std::string& why) {
        ++refused_;
        note("REFUSED " + why);
        const std::string status = code == 405 ? "405 Method Not Allowed" : (code == 400 ? "400 Bad Request"
                                                                                         : "403 Forbidden");
        const std::string body = "nexus embed egress: " + why + "\n";
        const std::string resp = "HTTP/1.1 " + status + "\r\nContent-Type: text/plain\r\nContent-Length: " +
                                 std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        (void)send_all(client, resp.data(), resp.size());
    };
    switch (h.kind) {
        case egress::Head::Kind::connect: break;
        case egress::Head::Kind::not_connect: refuse(405, h.why); return;
        case egress::Head::Kind::need_more:
        case egress::Head::Kind::too_long:
        case egress::Head::Kind::malformed: refuse(400, h.why); return;
    }
    egress::Decision d = egress::decide_target(h.host, h.port, opts_.allow);
    if (!d.allowed) {
        refuse(403, d.reason);
        return;
    }
    const std::string host = egress::normalize_host(h.host);
    std::string err;
    const std::vector<egress::Address> addrs = opts_.resolve(host, err);
    if (addrs.empty()) {
        refuse(403, "CONNECT " + host + ": does not resolve" + (err.empty() ? "" : " (" + err + ")"));
        return;
    }
    d = egress::decide_addresses(host, addrs, opts_.own_addresses());
    if (!d.allowed) {
        refuse(403, d.reason);
        return;
    }
    const int up = opts_.connect(d.pinned, h.port, err);
    if (up < 0) {
        ++refused_;
        note("FAILED CONNECT " + host + " " + d.pinned.text() + ": " + err);
        const std::string resp = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)send_all(client, resp.data(), resp.size());
        return;
    }
    no_sigpipe(up);
    ++allowed_;
    note("ALLOWED CONNECT " + host + ":" + std::to_string(h.port) + " via " + d.pinned.text());
    track(up);
    static const char kOk[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
    bool ok = send_all(client, kOk, sizeof(kOk) - 1);
    if (ok && head.size() > h.length) ok = send_all(up, head.data() + h.length, head.size() - h.length);
    if (ok) relay_both_ways(client, up);
    untrack(up);
    ::close(up);
}

}  // namespace nexus::app::embed_wall
