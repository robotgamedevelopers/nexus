#pragma once

// A minimal blocking HTTP/1.1 client to 127.0.0.1, for functional tests and the fake harness only.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct HttpResult {
    int status = 0;
    std::string head;
    std::string body;
};

inline bool parse_url(const std::string& url, std::uint16_t& port, std::string& path) {
    const std::string pfx = "http://127.0.0.1:";
    if (url.rfind(pfx, 0) != 0) return false;
    const std::size_t slash = url.find('/', pfx.size());
    port = static_cast<std::uint16_t>(std::stoi(url.substr(pfx.size(), slash - pfx.size())));
    path = slash == std::string::npos ? "/" : url.substr(slash);
    return true;
}

// Sends raw bytes and reads until the peer closes or one Content-Length body has arrived.
inline HttpResult http_raw(std::uint16_t port, const std::string& raw) {
    HttpResult out;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return out;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd);
        return out;
    }
    std::size_t off = 0;
    while (off < raw.size()) {
        const ssize_t w = ::send(fd, raw.data() + off, raw.size() - off, 0);
        if (w <= 0) break;
        off += static_cast<std::size_t>(w);
    }
    std::string buf;
    char tmp[8192];
    for (;;) {
        const ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        buf.append(tmp, static_cast<std::size_t>(n));
        const std::size_t he = buf.find("\r\n\r\n");
        if (he == std::string::npos) continue;
        const std::size_t cl = buf.find("Content-Length: ");
        if (cl != std::string::npos && cl < he) {
            const std::size_t len = std::stoul(buf.substr(cl + 16));
            if (buf.size() >= he + 4 + len) break;
        }
    }
    ::close(fd);
    const std::size_t he = buf.find("\r\n\r\n");
    if (buf.size() >= 12 && buf.rfind("HTTP/1.1 ", 0) == 0) out.status = std::stoi(buf.substr(9, 3));
    if (he != std::string::npos) {
        out.head = buf.substr(0, he);
        out.body = buf.substr(he + 4);
    }
    return out;
}

inline HttpResult http_post(std::uint16_t port, const std::string& path, const std::string& body,
                            const std::vector<std::pair<std::string, std::string>>& headers) {
    std::string raw = "POST " + path + " HTTP/1.1\r\n";
    for (const auto& [k, v] : headers) raw += k + ": " + v + "\r\n";
    raw += "Content-Type: application/json\r\nAccept: application/json, text/event-stream\r\n";
    raw += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    return http_raw(port, raw);
}
