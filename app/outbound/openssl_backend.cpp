// nexus application: the TLS library behind outbound calls, OpenSSL 3.5 (outbound.h make_system_tls_backend), as
// decided for roadmap row 1.11: the system's libssl where it is 3.5 or later, else the pinned openssl-3.5.10 the mobile
// clients build (cmake/ios_link.cmake), linked statically.
//
// A connection offers only the hybrid post-quantum groups (SSL_CTX_set1_groups_list) and TLS 1.3 with 256-bit suites
// (SSL_CTX_set_ciphersuites), verifies the peer's chain against the system's roots and that it names the host
// (SSL_set1_host); it reports the group it negotiated (SSL_get0_group_name) and the name it verified
// (SSL_get0_peername), and Connection checks both. Sockets are non-blocking; every wait is a poll bounded by the call's
// deadline and broken into short slices to see the cancel flag. This runs on a job's worker, never the engine's loop.
//
// On macOS and Windows the chain is verified against the platform's own roots instead (platform_verify.h: SecTrust,
// CertGetCertificateChain), from OpenSSL's certificate-verify callback; the name reported is then the host the platform
// verified the chain for. Sockets are POSIX's or Winsock's (the few calls that differ are wrapped below).
#include "app/outbound/outbound.h"

#if defined(NEXUS_OUTBOUND_OPENSSL)

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#if defined(__APPLE__) || defined(_WIN32)
#define NEXUS_OUTBOUND_PLATFORM_VERIFY 1
#include "app/outbound/platform_verify.h"
#endif

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

namespace nexus::app::outbound {
namespace {

// The socket calls that differ between POSIX and Winsock.
#if defined(_WIN32)
using Sock = SOCKET;
constexpr Sock kNoSock = INVALID_SOCKET;
void close_sock(Sock s) { ::closesocket(s); }
int sock_error() { return ::WSAGetLastError(); }
bool would_block(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR; }
bool in_progress(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
bool interrupted(int) { return false; }
int poll_sock(pollfd* p, int ms) { return ::WSAPoll(p, 1, ms); }
void set_nonblocking(Sock s) {
    u_long on = 1;
    ::ioctlsocket(s, FIONBIO, &on);
}
std::string sock_text(int e) { return "Winsock error " + std::to_string(e); }
int send_sock(Sock s, const std::uint8_t* d, std::size_t n) {
    return ::send(s, reinterpret_cast<const char*>(d), static_cast<int>(std::min<std::size_t>(n, 1 << 30)), 0);
}
int recv_sock(Sock s, std::uint8_t* d, std::size_t n) {
    return ::recv(s, reinterpret_cast<char*>(d), static_cast<int>(std::min<std::size_t>(n, 1 << 30)), 0);
}
// Winsock is started once for the process, before the first dial.
bool start_sockets(std::string& why) {
    static std::once_flag once;
    static int started = -1;
    std::call_once(once, [] {
        WSADATA data;
        started = ::WSAStartup(MAKEWORD(2, 2), &data);
    });
    if (started != 0) why = "WSAStartup failed: " + std::to_string(started);
    return started == 0;
}
#else
using Sock = int;
constexpr Sock kNoSock = -1;
void close_sock(Sock s) { ::close(s); }
int sock_error() { return errno; }
bool would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
bool in_progress(int e) { return e == EINPROGRESS; }
bool interrupted(int e) { return e == EINTR; }
int poll_sock(pollfd* p, int ms) { return ::poll(p, 1, ms); }
void set_nonblocking(Sock s) { ::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL) | O_NONBLOCK); }
std::string sock_text(int e) { return std::strerror(e); }
ssize_t send_sock(Sock s, const std::uint8_t* d, std::size_t n) { return ::send(s, d, n, MSG_NOSIGNAL); }
ssize_t recv_sock(Sock s, std::uint8_t* d, std::size_t n) { return ::recv(s, d, n, 0); }
bool start_sockets(std::string&) { return true; }
#endif

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// The client's clock and the backend's differ: the backend counts its own milliseconds from the dial, with the same
// budget the dial's deadline leaves (deadline_ms - the client's now, which the dial does not carry: the budget is
// measured from the call to connect).
struct Budget {
    std::uint64_t end_ms;
    const std::atomic<bool>* cancel;
    bool cancelled() const { return cancel != nullptr && cancel->load(std::memory_order_acquire); }
    // The next poll's timeout: at most 50 ms, so a cancel is seen soon; -1 when the budget is spent.
    int slice() const {
        const std::uint64_t now = steady_ms();
        if (now >= end_ms) return -1;
        return static_cast<int>(std::min<std::uint64_t>(50, end_ms - now));
    }
};

std::string last_ssl_error() {
    const unsigned long e = ERR_get_error();
    if (e == 0) return "TLS error";
    char buf[256];
    ERR_error_string_n(e, buf, sizeof buf);
    ERR_clear_error();
    return buf;
}

// Waits until `fd` is ready for `events`; false with why on the budget's end, a cancel, or an error.
bool wait_fd(Sock fd, short events, const Budget& b, Io& io, std::string& why) {
    for (;;) {
        if (b.cancelled()) {
            io = Io::cancelled;
            why = "cancelled";
            return false;
        }
        const int ms = b.slice();
        if (ms < 0) {
            io = Io::timed_out;
            why = "timed out";
            return false;
        }
        pollfd p{fd, events, 0};
        const int r = poll_sock(&p, ms);
        if (r > 0) return true;
        if (r < 0) {
            const int e = sock_error();
            if (interrupted(e)) continue;
            io = Io::failed;
            why = "poll: " + sock_text(e);
            return false;
        }
    }
}

Sock dial_tcp(const TlsDial& dial, const Budget& b, std::string& why, Io& io) {
    if (!start_sockets(why)) {
        io = Io::failed;
        return kNoSock;
    }
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo* res = nullptr;
    const std::string port = std::to_string(dial.port);
    const int g = ::getaddrinfo(dial.host.c_str(), port.c_str(), &hints, &res);
    if (g != 0) {
        why = std::string("cannot resolve ") + dial.host + ": " + ::gai_strerror(g);
        io = Io::failed;
        return kNoSock;
    }
    Sock fd = kNoSock;
    for (addrinfo* a = res; a != nullptr && fd == kNoSock; a = a->ai_next) {
#if defined(_WIN32)
        fd = ::WSASocketW(a->ai_family, a->ai_socktype, a->ai_protocol, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
#else
        fd = ::socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
#endif
        if (fd == kNoSock) continue;
        set_nonblocking(fd);
        if (::connect(fd, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) break;
        const int e = sock_error();
        if (in_progress(e) && wait_fd(fd, POLLOUT, b, io, why)) {
            int err = 0;
            socklen_t len = sizeof err;
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && err == 0) break;
            why = "connect: " + sock_text(err);
        } else if (!in_progress(e)) {
            why = "connect: " + sock_text(e);
        }
        close_sock(fd);
        fd = kNoSock;
        if (io == Io::timed_out || io == Io::cancelled) break;
    }
    ::freeaddrinfo(res);
    if (fd != kNoSock) {
        const int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    } else if (why.empty()) {
        why = "connect failed";
        io = Io::failed;
    }
    return fd;
}

// A connection before (or without) TLS: plain reads and writes on the socket.
class PlainSocket final : public PlainStream {
public:
    explicit PlainSocket(Sock fd) : fd_(fd) {}
    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t, const std::atomic<bool>& cancel) override {
        const Budget b{end_, &cancel};
        for (;;) {
            const auto n = send_sock(fd_, data, size);
            if (n > 0) return IoResult{Io::ok, static_cast<std::size_t>(n), {}};
            const int e = sock_error();
            if (n < 0 && would_block(e)) {
                IoResult r;
                if (!wait_fd(fd_, POLLOUT, b, r.io, r.error)) return r;
                continue;
            }
            return IoResult{Io::failed, 0, "send: " + sock_text(e)};
        }
    }
    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t, const std::atomic<bool>& cancel) override {
        const Budget b{end_, &cancel};
        for (;;) {
            const auto n = recv_sock(fd_, out, capacity);
            if (n > 0) return IoResult{Io::ok, static_cast<std::size_t>(n), {}};
            if (n == 0) return IoResult{Io::closed, 0, {}};
            const int e = sock_error();
            if (would_block(e)) {
                IoResult r;
                if (!wait_fd(fd_, POLLIN, b, r.io, r.error)) return r;
                continue;
            }
            return IoResult{Io::failed, 0, "recv: " + sock_text(e)};
        }
    }
    void set_end(std::uint64_t end) { end_ = end; }

private:
    Sock fd_;
    std::uint64_t end_ = 0;
};

// A connection without TLS (loopback only; Connection refuses any other host before it asks).
class PlainOnly final : public TlsStream {
public:
    PlainOnly(Sock fd, std::uint64_t end) : fd_(fd), sock_(fd) { sock_.set_end(end); }
    ~PlainOnly() override { close_sock(fd_); }
    PqTlsSessionInfo negotiated() const override { return PqTlsSessionInfo{}; }
    IoResult write(const std::uint8_t* d, std::size_t n, std::uint64_t dl, const std::atomic<bool>& c) override {
        return sock_.write(d, n, dl, c);
    }
    IoResult read(std::uint8_t* o, std::size_t n, std::uint64_t dl, const std::atomic<bool>& c) override {
        return sock_.read(o, n, dl, c);
    }

private:
    Sock fd_;
    PlainSocket sock_;
};

// What the platform's verification said of one connection (macOS, Windows): the host it verified the chain for, or
// why it refused. Held by the connection, found by the verify callback through the SSL's ex_data.
struct VerifyNote {
    std::string host;
    const std::vector<std::vector<unsigned char>>* extra_roots = nullptr;
    bool ok = false;
    std::string why;
};

int verify_note_index() {
    static const int index = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
    return index;
}

std::vector<unsigned char> der_of(X509* x) {
    std::vector<unsigned char> out;
    const int n = i2d_X509(x, nullptr);
    if (n <= 0) return out;
    out.resize(static_cast<std::size_t>(n));
    unsigned char* p = out.data();
    i2d_X509(x, &p);
    return out;
}

#if defined(NEXUS_OUTBOUND_PLATFORM_VERIFY)

// OpenSSL's certificate-verify callback, in place of its own chain building: the leaf and what the server sent besides
// it go to the platform (platform_verify.h), for the host this connection dialled.
int platform_verify_callback(X509_STORE_CTX* store, void*) {
    SSL* ssl = static_cast<SSL*>(X509_STORE_CTX_get_ex_data(store, SSL_get_ex_data_X509_STORE_CTX_idx()));
    auto* note = ssl != nullptr ? static_cast<VerifyNote*>(SSL_get_ex_data(ssl, verify_note_index())) : nullptr;
    X509* leaf = X509_STORE_CTX_get0_cert(store);
    if (note == nullptr || leaf == nullptr) {
        X509_STORE_CTX_set_error(store, X509_V_ERR_UNSPECIFIED);
        return 0;
    }
    std::vector<std::vector<unsigned char>> chain{der_of(leaf)};
    if (STACK_OF(X509)* sent = X509_STORE_CTX_get0_untrusted(store)) {
        for (int i = 0; i < sk_X509_num(sent); ++i) {
            X509* x = sk_X509_value(sent, i);
            if (X509_cmp(x, leaf) != 0) chain.push_back(der_of(x));
        }
    }
    static const std::vector<std::vector<unsigned char>> none;
    note->ok = platform_verify_chain(chain, note->host, note->extra_roots != nullptr ? *note->extra_roots : none,
                                     note->why);
    X509_STORE_CTX_set_error(store, note->ok ? X509_V_OK : X509_V_ERR_CERT_UNTRUSTED);
    return note->ok ? 1 : 0;
}
#endif

class OpensslStream final : public TlsStream {
public:
    OpensslStream(Sock fd, SSL* ssl, std::uint64_t end, std::unique_ptr<VerifyNote> note)
        : fd_(fd), ssl_(ssl), end_(end), note_(std::move(note)) {}
    ~OpensslStream() override {
        SSL_shutdown(ssl_);  // our close_notify, without waiting for the peer's
        SSL_free(ssl_);
        close_sock(fd_);
    }

    PqTlsSessionInfo negotiated() const override {
        PqTlsSessionInfo info;
        info.tls_version = SSL_get_version(ssl_);
        const char* group = SSL_get0_group_name(ssl_);
        info.kex = group != nullptr ? group : "";
        const SSL_CIPHER* c = SSL_get_current_cipher(ssl_);
        info.cipher = c != nullptr ? SSL_CIPHER_get_name(c) : "";
        X509* peer = SSL_get1_peer_certificate(ssl_);
        info.peer_verified = peer != nullptr && SSL_get_verify_result(ssl_) == X509_V_OK;
        if (peer != nullptr) X509_free(peer);
#if defined(NEXUS_OUTBOUND_PLATFORM_VERIFY)
        // The platform verified the chain for the host dialled, or the handshake would have failed.
        info.peer_verified = info.peer_verified && note_ != nullptr && note_->ok;
        info.verified_name = info.peer_verified ? note_->host : "";
#else
        const char* name = SSL_get0_peername(ssl_);
        info.verified_name = info.peer_verified && name != nullptr ? name : "";
#endif
        return info;
    }

    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t, const std::atomic<bool>& cancel) override {
        const Budget b{end_, &cancel};
        for (;;) {
            std::size_t done = 0;
            ERR_clear_error();  // SSL_get_error reads this thread's queue: only this call's errors may be on it
            if (SSL_write_ex(ssl_, data, size, &done) == 1) return IoResult{Io::ok, done, {}};
            IoResult r;
            if (!step(SSL_get_error(ssl_, 0), b, r)) return r;
        }
    }

    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t, const std::atomic<bool>& cancel) override {
        const Budget b{end_, &cancel};
        for (;;) {
            std::size_t got = 0;
            ERR_clear_error();
            if (SSL_read_ex(ssl_, out, capacity, &got) == 1) return IoResult{Io::ok, got, {}};
            const int e = SSL_get_error(ssl_, 0);
            if (e == SSL_ERROR_ZERO_RETURN) return IoResult{Io::closed, 0, {}};  // the peer's close_notify
            IoResult r;
            if (!step(e, b, r)) return r;
        }
    }

private:
    // Waits as OpenSSL asks, or ends the operation: a connection that ends without close_notify is a failure
    // (truncation), never a clean close.
    bool step(int e, const Budget& b, IoResult& r) {
        if (e == SSL_ERROR_WANT_READ) return wait_fd(fd_, POLLIN, b, r.io, r.error);
        if (e == SSL_ERROR_WANT_WRITE) return wait_fd(fd_, POLLOUT, b, r.io, r.error);
        r.io = Io::failed;
        r.error = e == SSL_ERROR_SYSCALL ? "the connection ended without close_notify" : last_ssl_error();
        return false;
    }

    Sock fd_;
    SSL* ssl_;
    std::uint64_t end_;
    std::unique_ptr<VerifyNote> note_;
};

class OpensslBackend final : public TlsBackend {
public:
    OpensslBackend() = default;
    ~OpensslBackend() override {
        if (ctx_ != nullptr) SSL_CTX_free(ctx_);
    }

    bool init(std::string& why) {
        ERR_clear_error();
        ctx_ = SSL_CTX_new(TLS_client_method());
        if (ctx_ == nullptr) {
            why = last_ssl_error();
            return false;
        }
        std::string groups, suites;
        for (const auto& g : offered_groups()) groups += (groups.empty() ? "" : ":") + g;
        for (const auto& s : offered_ciphers()) suites += (suites.empty() ? "" : ":") + s;
        if (SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION) != 1 ||
            SSL_CTX_set_max_proto_version(ctx_, TLS1_3_VERSION) != 1 ||
            SSL_CTX_set1_groups_list(ctx_, groups.c_str()) != 1 ||
            SSL_CTX_set_ciphersuites(ctx_, suites.c_str()) != 1 || SSL_CTX_set_default_verify_paths(ctx_) != 1) {
            why = "OpenSSL cannot be held to hybrid post-quantum TLS 1.3: " + last_ssl_error();
            return false;
        }
        SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
#if defined(NEXUS_OUTBOUND_PLATFORM_VERIFY)
        // macOS and Windows keep their roots in the system, not in files OpenSSL reads: the platform judges the chain.
        SSL_CTX_set_cert_verify_callback(ctx_, platform_verify_callback, nullptr);
#endif
        // Plaintext in the record layer's buffers is wiped once read: what a server echoes is not left in them.
        SSL_CTX_set_options(ctx_, SSL_OP_CLEANSE_PLAINTEXT);
        return true;
    }

    // Roots for a test's own local server, on top of the system's; never set outside the functional test.
    bool add_test_root_pem(const std::string& pem, std::string& why) {
        BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
        X509* cert = bio != nullptr ? PEM_read_bio_X509(bio, nullptr, nullptr, nullptr) : nullptr;
        const bool ok = cert != nullptr && X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx_), cert) == 1;
        if (!ok) why = last_ssl_error();
        if (ok) extra_roots_.push_back(der_of(cert));
        if (cert != nullptr) X509_free(cert);
        if (bio != nullptr) BIO_free(bio);
        return ok;
    }

    const char* name() const override { return "openssl"; }

    std::unique_ptr<TlsStream> connect(const TlsDial& dial, std::string& why) override {
        Budget b{budget_end(dial), dial.cancel};
        Io io = Io::failed;
        const Sock fd = dial_tcp(dial, b, why, io);
        if (fd == kNoSock) return nullptr;
        if (dial.before_tls) {
            PlainSocket plain(fd);
            plain.set_end(b.end_ms);
            static const std::atomic<bool> never{false};
            if (!dial.before_tls(plain, dial.deadline_ms, dial.cancel != nullptr ? *dial.cancel : never, why)) {
                close_sock(fd);
                return nullptr;
            }
        }
        auto note = std::make_unique<VerifyNote>();
        note->host = dial.host;
        note->extra_roots = &extra_roots_;
        SSL* ssl = SSL_new(ctx_);
        if (ssl == nullptr || SSL_set_fd(ssl, static_cast<int>(fd)) != 1 ||
            SSL_set_ex_data(ssl, verify_note_index(), note.get()) != 1 ||
            SSL_set1_host(ssl, dial.host.c_str()) != 1 || SSL_set_tlsext_host_name(ssl, dial.host.c_str()) != 1) {
            why = last_ssl_error();
            if (ssl != nullptr) SSL_free(ssl);
            close_sock(fd);
            return nullptr;
        }
        for (;;) {
            ERR_clear_error();
            if (SSL_connect(ssl) == 1) break;
            const int e = SSL_get_error(ssl, 0);
            const short ev = e == SSL_ERROR_WANT_READ ? POLLIN : e == SSL_ERROR_WANT_WRITE ? POLLOUT : 0;
            if (ev == 0 || !wait_fd(fd, ev, b, io, why)) {
                if (ev == 0) {
                    const long v = SSL_get_verify_result(ssl);
                    why = v != X509_V_OK ? std::string("certificate: ") +
                                               (note->why.empty() ? X509_verify_cert_error_string(v) : note->why)
                                         : "handshake: " + last_ssl_error();
                }
                SSL_free(ssl);
                close_sock(fd);
                return nullptr;
            }
        }
        return std::make_unique<OpensslStream>(fd, ssl, b.end_ms, std::move(note));
    }

    std::unique_ptr<TlsStream> connect_plain(const TlsDial& dial, std::string& why) override {
        Budget b{budget_end(dial), dial.cancel};
        Io io = Io::failed;
        const Sock fd = dial_tcp(dial, b, why, io);
        if (fd == kNoSock) return nullptr;
        return std::make_unique<PlainOnly>(fd, b.end_ms);
    }

private:
    // The dial carries a deadline on the client's clock; the backend keeps its own: the same budget, from now. Without a
    // way to read the client's clock here, the budget is the client's whole timeout, which Connection also enforces.
    static std::uint64_t budget_end(const TlsDial& dial) { return steady_ms() + dial.budget_ms; }

    SSL_CTX* ctx_ = nullptr;
    // The test's own roots as DER, for the platform's verification (empty in production).
    std::vector<std::vector<unsigned char>> extra_roots_;
};

}  // namespace

std::unique_ptr<TlsBackend> make_system_tls_backend(std::string& why) {
    auto backend = std::make_unique<OpensslBackend>();
    if (!backend->init(why)) return nullptr;
    return backend;
}

std::unique_ptr<TlsBackend> make_test_tls_backend(const std::string& root_pem, std::string& why) {
    auto backend = std::make_unique<OpensslBackend>();
    if (!backend->init(why) || !backend->add_test_root_pem(root_pem, why)) return nullptr;
    return backend;
}

}  // namespace nexus::app::outbound

#endif  // NEXUS_OUTBOUND_OPENSSL
