#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#ifndef SIO_UDP_CONNRESET  // older SDK headers: the ioctl is always applied, so an ICMP reset never ends a receive (#1082 H-02)
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "link/link.h"

namespace nexus::core::link {
namespace {

class SystemClock final : public Clock {
public: std::int64_t now_ms() override {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
};

#if defined(_WIN32)
using sock_len_t = int;
using native_sock_t = SOCKET;
native_sock_t as_sock(std::intptr_t fd) noexcept { return static_cast<SOCKET>(fd); }
bool init_sockets(Status& err) {
    static const int init = []() -> int { WSADATA w = {}; return ::WSAStartup(MAKEWORD(2, 2), &w); }();
    if (init != 0) { err = Status{Code::os, init, "WSAStartup failed"}; return false; }
    return true;
}
Status sock_error(const std::string& call) {
    int e = ::WSAGetLastError();
    return Status{Code::os, e, call + ": wsa " + std::to_string(e)};
}
bool win_absolute_dir(const std::wstring& d) {
    const bool drive = d.size() >= 3 && ((d[0] >= L'A' && d[0] <= L'Z') || (d[0] >= L'a' && d[0] <= L'z')) && d[1] == L':' &&
                       (d[2] == L'\\' || d[2] == L'/');
    return drive || (d.size() >= 2 && d[0] == L'\\' && d[1] == L'\\');
}
bool win_is_file(const std::wstring& p) {
    const DWORD a = ::GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}
bool win_to_utf8(const std::wstring& w, std::string& out) {
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    out.assign(static_cast<std::size_t>(n), '\0');
    return ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &out[0], n, nullptr, nullptr) == n;
}
#else
using sock_len_t = socklen_t;
using native_sock_t = int;
native_sock_t as_sock(std::intptr_t fd) noexcept { return static_cast<int>(fd); }
bool init_sockets(Status&) noexcept { return true; }
[[maybe_unused]] inline std::string pick_sock_err(int rc, const char* buf, int e) { return rc == 0 ? std::string(buf) : ("errno " + std::to_string(e)); }
[[maybe_unused]] inline std::string pick_sock_err(const char* msg, const char*, int) { return msg != nullptr ? std::string(msg) : std::string(); }
Status sock_error(const std::string& call) {
    int e = errno;
    char buf[128] = {};
    return Status{Code::os, e, call + ": " + pick_sock_err(::strerror_r(e, buf, sizeof buf), buf, e)};
}
#endif

bool fill_sockaddr(const std::string& host, std::uint16_t port, sockaddr_storage& ss, sock_len_t& len, bool& v6) {
    if (host.empty() || host.find('\0') != std::string::npos) return false;
    std::memset(&ss, 0, sizeof(ss));
    in_addr a4 = {};
    if (::inet_pton(AF_INET, host.c_str(), &a4) == 1) {
        auto* sin = reinterpret_cast<sockaddr_in*>(&ss);
        sin->sin_family = AF_INET; sin->sin_port = htons(port); sin->sin_addr = a4;
        len = static_cast<sock_len_t>(sizeof(sockaddr_in)); v6 = false; return true;
    }
    in6_addr a6 = {};
    if (::inet_pton(AF_INET6, host.c_str(), &a6) == 1) {
        auto* sin6 = reinterpret_cast<sockaddr_in6*>(&ss);
        sin6->sin6_family = AF_INET6; sin6->sin6_port = htons(port); sin6->sin6_addr = a6;
        len = static_cast<sock_len_t>(sizeof(sockaddr_in6)); v6 = true; return true;
    }
    return false;
}

bool format_sockaddr(const sockaddr_storage& ss, Endpoint& out) {
    char buf[INET6_ADDRSTRLEN] = {};
    if (ss.ss_family == AF_INET) {
        const auto* s = reinterpret_cast<const sockaddr_in*>(&ss);
        if (!::inet_ntop(AF_INET, const_cast<in_addr*>(&s->sin_addr), buf, sizeof(buf))) return false;
        out = {buf, ntohs(s->sin_port)}; return true;
    }
    if (ss.ss_family == AF_INET6) {
        const auto* s = reinterpret_cast<const sockaddr_in6*>(&ss);
        if (!::inet_ntop(AF_INET6, const_cast<in6_addr*>(&s->sin6_addr), buf, sizeof(buf))) return false;
        out = {buf, ntohs(s->sin6_port)}; return true;
    }
    return false;
}

bool prep_udp_socket(std::intptr_t raw) {
#if defined(_WIN32)
    ::SetHandleInformation(reinterpret_cast<HANDLE>(as_sock(raw)), HANDLE_FLAG_INHERIT, 0);
    u_long mode = 1;
    if (::ioctlsocket(as_sock(raw), FIONBIO, &mode) != 0) return false;
    BOOL off = FALSE;
    DWORD bytes = 0;
    ::WSAIoctl(as_sock(raw), SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &bytes, nullptr, nullptr);
#if defined(SIO_UDP_NETRESET)
    BOOL net_off = FALSE;
    DWORD net_bytes = 0;
    ::WSAIoctl(as_sock(raw), SIO_UDP_NETRESET, &net_off, sizeof(net_off), nullptr, 0, &net_bytes, nullptr, nullptr);
#endif
    return true;
#else
    int fd = as_sock(raw), f = ::fcntl(fd, F_GETFD);
    if (f >= 0) ::fcntl(fd, F_SETFD, f | FD_CLOEXEC);
    int fl = ::fcntl(fd, F_GETFL);
    return fl >= 0 && ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0;
#endif
}

}  // namespace

const char* code_name(Code code) noexcept {
    static constexpr const char* kNames[] = {"ok", "invalid", "not_found", "busy", "timeout", "closed",
                                             "protocol", "auth_failed", "replay", "nonce_exhausted", "os"};
    std::size_t idx = static_cast<std::size_t>(code);
    return idx < (sizeof(kNames) / sizeof(kNames[0])) ? kNames[idx] : "unknown";
}

const char* step_name(Step step) noexcept {
    static constexpr const char* kNames[] = {"tx", "rx", "roam", "replay_drop", "auth_drop", "open",
                                             "deliver", "close", "outage_enter", "outage_resume", "peer_restart"};
    std::size_t idx = static_cast<std::size_t>(step);
    return idx < (sizeof(kNames) / sizeof(kNames[0])) ? kNames[idx] : "unknown";
}

void secure_zero(void* data, std::size_t size) noexcept {
    if (!data || !size) return;
    volatile unsigned char* p = static_cast<volatile unsigned char*>(data);
    while (size-- > 0) *p++ = 0;
}

Clock& system_clock() { static SystemClock c; return c; }

std::string Endpoint::text() const {
    return (host.find(':') != std::string::npos) ? ("[" + host + "]:" + std::to_string(port)) : (host + ":" + std::to_string(port));
}

bool udp_address_usable(const std::string& addr) {
    sockaddr_storage ss = {};
    sock_len_t len = 0;
    bool v6 = false;
    return fill_sockaddr(addr, 1, ss, len, v6);
}

namespace {
BindScope ipv4_scope(const unsigned char* b) {
    if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0) return BindScope::Unspecified;
    if (b[0] == 127) return BindScope::Loopback;
    if (b[0] == 100 && (b[1] & 0xC0) == 64) return BindScope::Tailnet;  // 100.64.0.0/10
    return BindScope::Other;
}
}  // namespace

BindScope udp_address_scope(const std::string& addr) {
    sockaddr_storage ss = {};
    sock_len_t len = 0;
    bool v6 = false;
    if (!fill_sockaddr(addr, 1, ss, len, v6)) return BindScope::Unparsed;
    if (!v6) return ipv4_scope(reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in*>(&ss)->sin_addr));
    const unsigned char* b = reinterpret_cast<const sockaddr_in6*>(&ss)->sin6_addr.s6_addr;
    bool zero10 = true;
    for (int i = 0; i < 10; ++i) zero10 = zero10 && b[i] == 0;
    if (zero10 && b[10] == 0xff && b[11] == 0xff) return ipv4_scope(b + 12);  // ::ffff:a.b.c.d
    bool zero15 = zero10 && b[10] == 0 && b[11] == 0 && b[12] == 0 && b[13] == 0 && b[14] == 0;
    if (zero15 && b[15] == 0) return BindScope::Unspecified;
    if (zero15 && b[15] == 1) return BindScope::Loopback;
    if (b[0] == 0xfd && b[1] == 0x7a && b[2] == 0x11 && b[3] == 0x5c && b[4] == 0xa1 && b[5] == 0xe0) {
        return BindScope::Tailnet;  // fd7a:115c:a1e0::/48
    }
    return BindScope::Other;
}

Status resolve_host_address(const std::string& host, std::string& out_ip) {
    out_ip.clear(); if (host.empty() || host.find('\0') != std::string::npos) return Status{Code::invalid, 0, "empty host"};
    if (udp_address_usable(host)) { out_ip = host; return Status{}; }
    Status se; if (!init_sockets(se)) return se;
    addrinfo hints = {}, *res = nullptr; hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_DGRAM;
    int rc = ::getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rc != 0 || !res) { if (res) ::freeaddrinfo(res); return Status{Code::not_found, rc, "host not resolved: " + host}; }
    std::string v6;
    for (addrinfo* cur = res; cur; cur = cur->ai_next) {
        sockaddr_storage ss = {}; Endpoint ep;
        if (cur->ai_addrlen >= sizeof(sockaddr_in)) {
            std::memcpy(&ss, cur->ai_addr, std::min<std::size_t>(cur->ai_addrlen, sizeof(ss)));
            if (format_sockaddr(ss, ep)) { if (cur->ai_family == AF_INET) { out_ip = ep.host; break; } if (v6.empty()) v6 = ep.host; }
        }
    }
    ::freeaddrinfo(res);
    if (out_ip.empty()) out_ip = v6;
    return out_ip.empty() ? Status{Code::not_found, 0, "no usable address for " + host} : Status{};
}

UdpSocket::UdpSocket(UdpSocket&& o) noexcept : fd_(o.fd_), ipv6_(o.ipv6_), port_(o.port_) { o.fd_ = -1; o.ipv6_ = false; o.port_ = 0; }
UdpSocket& UdpSocket::operator=(UdpSocket&& o) noexcept {
    if (this != &o) { close(); fd_ = o.fd_; ipv6_ = o.ipv6_; port_ = o.port_; o.fd_ = -1; o.ipv6_ = false; o.port_ = 0; }
    return *this;
}

void UdpSocket::close() noexcept {
    if (fd_ == -1) return;
#if defined(_WIN32)
    ::closesocket(as_sock(fd_));
#else
    ::close(as_sock(fd_));
#endif
    fd_ = -1; ipv6_ = false; port_ = 0;
}

Status UdpSocket::open_client(bool ipv6) { return open_bound(ipv6 ? "::" : "0.0.0.0", 0); }

Status UdpSocket::open_bound(const std::string& bind_host, std::uint16_t port) {
    close();
    Status se; if (!init_sockets(se)) return se;
    sockaddr_storage ss = {}; sock_len_t len = 0; bool v6 = false;
    if (!fill_sockaddr(bind_host.empty() ? "0.0.0.0" : bind_host, port, ss, len, v6)) return Status{Code::invalid, 0, "invalid bind address"};
    native_sock_t s = ::socket(v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
#if defined(_WIN32)
    if (s == INVALID_SOCKET) return sock_error("socket");
#else
    if (s < 0) return sock_error("socket");
#endif
    fd_ = static_cast<std::intptr_t>(s); ipv6_ = v6;
    if (!prep_udp_socket(fd_) || ::bind(s, reinterpret_cast<const sockaddr*>(&ss), len) != 0) {
        Status err = sock_error("bind"); close(); return err;
    }
    sock_len_t nlen = static_cast<sock_len_t>(sizeof(ss)); Endpoint local;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&ss), &nlen) == 0 && format_sockaddr(ss, local)) port_ = local.port;
    return Status{};
}

bool UdpSocket::can_send_to(const Endpoint& to) const {
    sockaddr_storage ss = {}; sock_len_t len = 0; bool v6 = false;
    return valid() && to.valid() && fill_sockaddr(to.host, to.port, ss, len, v6) && v6 == ipv6_;
}

Status UdpSocket::send(const Endpoint& to, const std::uint8_t* data, std::size_t size) {
    if (!valid()) return Status{Code::closed, 0, "socket closed"};
    if (!data && size > 0) return Status{Code::invalid, 0, "null data"};
    sockaddr_storage ss = {}; sock_len_t len = 0; bool v6 = false;
    if (!to.valid() || !fill_sockaddr(to.host, to.port, ss, len, v6) || v6 != ipv6_) return Status{Code::invalid, 0, "bad endpoint"};
    for (int tries = 0; tries < 16; ++tries) {
#if defined(_WIN32)
        int n = ::sendto(as_sock(fd_), reinterpret_cast<const char*>(data), static_cast<int>(size), 0, reinterpret_cast<const sockaddr*>(&ss), len);
        if (n != SOCKET_ERROR) return Status{};
        int e = ::WSAGetLastError();
        if (e == WSAEINTR) continue;
        if (e == WSAEWOULDBLOCK || e == WSAENOBUFS || e == WSAENETDOWN || e == WSAENETUNREACH || e == WSAENETRESET ||
            e == WSAEHOSTDOWN || e == WSAEHOSTUNREACH || e == WSAEADDRNOTAVAIL || e == WSAECONNRESET || e == WSAECONNREFUSED)
            return Status{Code::busy, e, "transient"};
        return sock_error("sendto");
#else
        ssize_t n = ::sendto(as_sock(fd_), data, size, 0, reinterpret_cast<const sockaddr*>(&ss), len);
        if (n >= 0) return Status{};
        int e = errno;
        if (e == EINTR) continue;
        if (e == EAGAIN || e == EWOULDBLOCK || e == ENOBUFS || e == ENETDOWN || e == ENETUNREACH || e == ENETRESET ||
            e == EHOSTDOWN || e == EHOSTUNREACH || e == EADDRNOTAVAIL || e == ECONNREFUSED)
            return Status{Code::busy, e, "transient"};
        return sock_error("sendto");
#endif
    }
    return Status{Code::busy, 0, "sendto interrupted"};
}

Status UdpSocket::receive(Endpoint& from, std::vector<std::uint8_t>& out_packet, bool& got) {
    got = false; out_packet.clear();
    if (!valid()) return Status{Code::closed, 0, "socket closed"};
    std::uint8_t buf[4096];
    for (int steps = 0; steps < 64; ++steps) {
        sockaddr_storage ss = {};
#if defined(_WIN32)
        sock_len_t len = static_cast<sock_len_t>(sizeof(ss));
        int n = ::recvfrom(as_sock(fd_), reinterpret_cast<char*>(buf), static_cast<int>(sizeof(buf)), 0, reinterpret_cast<sockaddr*>(&ss), &len);
        if (n == SOCKET_ERROR) {
            int e = ::WSAGetLastError();
            if (e == WSAEWOULDBLOCK) return Status{};
            if (e == WSAEINTR || e == WSAECONNRESET || e == WSAECONNREFUSED || e == WSAENETRESET || e == WSAENETDOWN ||
                e == WSAENETUNREACH || e == WSAEHOSTDOWN || e == WSAEHOSTUNREACH || e == WSAEADDRNOTAVAIL || e == WSAEMSGSIZE || e == WSAENOBUFS) continue;
            return sock_error("recvfrom");
        }
#else
        iovec iov{buf, sizeof(buf)}; msghdr msg{};
        msg.msg_name = &ss; msg.msg_namelen = sizeof(ss); msg.msg_iov = &iov; msg.msg_iovlen = 1;
        ssize_t n = ::recvmsg(as_sock(fd_), &msg, 0);
        if (n < 0) {
            int e = errno;
            if (e == EAGAIN || e == EWOULDBLOCK) return Status{};
            if (e == EINTR || e == ECONNREFUSED || e == ENETRESET || e == ENETDOWN || e == ENETUNREACH ||
                e == EHOSTDOWN || e == EHOSTUNREACH || e == EADDRNOTAVAIL || e == EMSGSIZE || e == ENOBUFS) continue;
            return sock_error("recvmsg");
        }
        if ((msg.msg_flags & MSG_TRUNC) != 0 || static_cast<std::size_t>(n) > sizeof(buf)) continue;
#endif
        if (!format_sockaddr(ss, from)) continue;
        out_packet.assign(buf, buf + static_cast<std::size_t>(n)); got = true; return Status{};
    }
    return Status{};
}

Status resolve_executable(const std::string& program, std::string& out_path) {
    out_path.clear(); if (program.empty() || program.find('\0') != std::string::npos) return Status{Code::invalid, 0, "empty program"};
#if defined(_WIN32)
    if (program.find('\\') != std::string::npos || program.find('/') != std::string::npos || program.find(':') != std::string::npos) {
        DWORD a = ::GetFileAttributesA(program.c_str());
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) != 0) return Status{Code::not_found, 0, "not found: " + program};
        out_path = program;
        return Status{};
    }
    // Never SearchPathA (#1082 H-02): it looks in the current directory first, so a planted ssh.exe there would get the
    // key. The system's OpenSSH first, then only the absolute directories of PATH, by their wide names.
    const int wn = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, program.data(), static_cast<int>(program.size()), nullptr, 0);
    if (wn <= 0) return Status{Code::invalid, 0, "not UTF-8: " + program};
    std::wstring wprog(static_cast<std::size_t>(wn), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, program.data(), static_cast<int>(program.size()), &wprog[0], wn);
    const std::wstring wexe = (wprog.size() >= 4 && ::_wcsicmp(wprog.c_str() + wprog.size() - 4, L".exe") == 0) ? wprog : wprog + L".exe";
    wchar_t sysdir[MAX_PATH] = {};
    const UINT slen = ::GetSystemDirectoryW(sysdir, MAX_PATH);
    if (slen > 0 && slen < MAX_PATH) {
        const std::wstring cand = std::wstring(sysdir, slen) + L"\\OpenSSH\\" + wexe;
        if (win_is_file(cand) && win_to_utf8(cand, out_path)) return Status{};
    }
    const DWORD plen = ::GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring env(plen, L'\0');
    if (plen > 0) env.resize(::GetEnvironmentVariableW(L"PATH", &env[0], plen));
    for (std::size_t pos = 0; plen > 0 && pos <= env.size();) {
        const std::size_t sc = env.find(L';', pos);
        std::wstring dir = env.substr(pos, sc == std::wstring::npos ? sc : sc - pos);
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
        if (win_absolute_dir(dir)) {
            for (const std::wstring& tail : {wprog, wexe}) {
                const std::wstring cand = dir + L'\\' + tail;
                if (win_is_file(cand) && win_to_utf8(cand, out_path)) return Status{};
            }
        }
        if (sc == std::wstring::npos) break;
        pos = sc + 1;
    }
    return Status{Code::not_found, 0, "not on PATH: " + program};
#else
    auto ok_exec = [](const std::string& p) { struct stat st = {}; return !p.empty() && p[0] == '/' && ::stat(p.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) && ::access(p.c_str(), X_OK) == 0; };
    if (program.find('/') != std::string::npos) {
        if (program[0] != '/') return Status{Code::invalid, 0, "relative path: " + program};
        if (!ok_exec(program)) return Status{Code::not_found, errno, "not executable: " + program};
        out_path = program;
        return Status{};
    }
    std::string env;
    if (!platform::environment_value("PATH", env) || env.empty()) env = "/usr/bin:/bin:/usr/local/bin:/opt/homebrew/bin";
    for (std::size_t pos = 0; pos <= env.size();) {
        std::size_t c = env.find(':', pos);
        std::string dir = env.substr(pos, c == std::string::npos ? c : c - pos);
        if (!dir.empty() && dir[0] == '/') {  // only absolute directories: never the current one (#1082 H-02)
            std::string cand = dir + (dir.back() != '/' ? "/" : "") + program;
            if (ok_exec(cand)) { out_path = cand; return Status{}; }
        }
        if (c == std::string::npos) break;
        pos = c + 1;
    }
    return Status{Code::not_found, 0, "not on PATH: " + program};
#endif
}

Status read_pipe_deadline(const platform::Handle& read_end, platform::Process& child, Clock& clock,
                          std::int64_t timeout_ms, std::size_t max_bytes, std::string& out_output, int& out_exit_code) {
    out_output.clear(); out_exit_code = -1;
    std::int64_t start = clock.now_ms();
    char buf[4096];
    bool child_ended = false;
    platform::ExitStatus ended_st;
    auto fail_limit = [&]() {
        if (!child_ended) { (void)child.kill_group(); platform::ExitStatus st; (void)child.wait(st); }
        return Status{Code::protocol, 0, "output too large"};
    };
    for (;;) {
        const std::int64_t now_ms = clock.now_ms();
        const std::uint64_t elapsed_u = now_ms >= start ? static_cast<std::uint64_t>(now_ms) - static_cast<std::uint64_t>(start) : 0ULL;
        const std::int64_t elapsed = elapsed_u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ? std::numeric_limits<std::int64_t>::max() : static_cast<std::int64_t>(elapsed_u);
        if (timeout_ms > 0 && elapsed >= timeout_ms) {
            (void)child.kill_group(); platform::ExitStatus st; (void)child.wait(st);
            return Status{Code::timeout, 0, "ssh timed out"};
        }
#if defined(_WIN32)
        DWORD avail = 0;
        if (!::PeekNamedPipe(reinterpret_cast<HANDLE>(read_end.get()), nullptr, 0, nullptr, &avail, nullptr)) {
            DWORD e = ::GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) break;
            return Status{Code::os, static_cast<int>(e), "PeekNamedPipe failed"};
        }
        if (avail == 0) {
            bool ended = false;
            if (child.poll(ended, ended_st).ok() && ended) {
                child_ended = true;
                if (!::PeekNamedPipe(reinterpret_cast<HANDLE>(read_end.get()), nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
                    out_exit_code = ended_st.signaled ? -1 : ended_st.code; return Status{};
                }
            } else { ::Sleep(5); continue; }
        }
#else
        int wait_ms = timeout_ms > 0 ? static_cast<int>(std::clamp<std::int64_t>(timeout_ms - elapsed, 1, 100)) : 100;
        pollfd pfd = {as_sock(read_end.get()), POLLIN | POLLHUP, 0}; int pr = ::poll(&pfd, 1, wait_ms);
        if (pr < 0) { if (errno == EINTR) continue; return sock_error("poll"); }
        if (pr == 0) continue;
#endif
        std::size_t got = 0;
        platform::Status ps = platform::read_some(read_end, buf, sizeof(buf), got);
        if (!ps.ok()) return Status{Code::os, ps.os_error, ps.what};
        if (got == 0) break;
        if (got > max_bytes || out_output.size() > max_bytes - got) return fail_limit();
        out_output.append(buf, got);
    }
    if (child_ended) { out_exit_code = ended_st.signaled ? -1 : ended_st.code; return Status{}; }
    // The output is closed but the child may live on (ssh left behind, or a child that closed its stdout): its exit
    // is waited for within the same deadline, never without one (#1082 H-02).
    for (;;) {
        bool ended = false;
        platform::ExitStatus st;
        if (platform::Status ws = child.poll(ended, st); !ws.ok()) return Status{Code::os, ws.os_error, ws.what};
        if (ended) { out_exit_code = st.signaled ? -1 : st.code; return Status{}; }
        const std::int64_t now_ms = clock.now_ms();
        if (timeout_ms > 0 && now_ms >= start && now_ms - start >= timeout_ms) {
            (void)child.kill_group(); platform::ExitStatus kst; (void)child.wait(kst);
            return Status{Code::timeout, 0, "ssh timed out"};
        }
#if defined(_WIN32)
        ::Sleep(5);
#else
        (void)::poll(nullptr, 0, 5);
#endif
    }
}

}  // namespace nexus::core::link
