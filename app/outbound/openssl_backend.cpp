// nexus application: the TLS library behind outbound calls, OpenSSL 3.5 (outbound.h make_system_tls_backend), as
// decided for roadmap row 1.11: the system's libssl where it is 3.5 or later, else the pinned openssl-3.5.10 the mobile
// clients build (cmake/ios_link.cmake), linked statically.
//
// A connection offers only the hybrid post-quantum groups (SSL_CTX_set1_groups_list) and TLS 1.3 with 256-bit suites
// (SSL_CTX_set_ciphersuites), verifies the peer's chain against the system's roots and that it names the host
// (SSL_set1_host); it reports the group it negotiated (SSL_get0_group_name) and the host it verified
// the peer for, and Connection checks both. Sockets are non-blocking; every wait is a poll bounded by its own step's
// deadline (connecting by the dial's budget, a write or read by the deadline it is given) and broken into short slices
// to see the cancel flag. This runs on a job's worker, never the engine's loop.
//
// On macOS the chain is verified against the system's own roots instead (platform_verify.h: SecTrust), from OpenSSL's
// certificate-verify callback; the name reported is then the host SecTrust verified the chain for. Windows is not built
// (nor is the engine there): app/outbound/CMakeLists.txt links no backend, and every call fails by name.
#include "app/outbound/outbound.h"

#if defined(NEXUS_OUTBOUND_OPENSSL)

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(__APPLE__)
#include "app/outbound/platform_verify.h"
#endif

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

namespace nexus::app::outbound {
namespace {

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// The clock one connection's deadlines are counted on: the dial's. A dial without one is counted on the backend's own,
// which no deadline given later is on, so the end of connecting is then the end of everything: never no end.
class DialClock {
public:
    explicit DialClock(const TlsDial& dial) : caller_(dial.clock) { connect_end_ = now() + dial.budget_ms; }
    std::uint64_t now() const { return caller_ ? caller_() : steady_ms(); }
    std::uint64_t connect_end() const { return connect_end_; }
    std::uint64_t end_of(std::uint64_t deadline_ms) const { return caller_ ? deadline_ms : connect_end_; }

private:
    ClockMsFn caller_;
    std::uint64_t connect_end_ = 0;
};

// One step's end, on the connection's clock.
struct Budget {
    const DialClock& clock;
    std::uint64_t end_ms;
    const std::atomic<bool>* cancel;
    bool cancelled() const { return cancel != nullptr && cancel->load(std::memory_order_acquire); }
    // The next poll's timeout: at most 50 ms, so a cancel is seen soon; -1 when the budget is spent.
    int slice() const {
        const std::uint64_t now = clock.now();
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
bool wait_fd(int fd, short events, const Budget& b, Io& io, std::string& why) {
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
        const int r = ::poll(&p, 1, ms);
        if (r > 0) return true;
        if (r < 0 && errno != EINTR) {
            io = Io::failed;
            why = std::string("poll: ") + std::strerror(errno);
            return false;
        }
    }
}

// Apple has neither SOCK_CLOEXEC nor MSG_NOSIGNAL: the socket is marked after it is made, and SO_NOSIGPIPE keeps a write
// to a connection the peer closed (OpenSSL's own writes too) an error, never a signal.
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

int open_socket(const addrinfo& a) {
#if defined(SOCK_CLOEXEC)
    const int fd = ::socket(a.ai_family, a.ai_socktype | SOCK_CLOEXEC, a.ai_protocol);
#else
    const int fd = ::socket(a.ai_family, a.ai_socktype, a.ai_protocol);
    if (fd >= 0) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    if (fd < 0) return -1;
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

int dial_tcp(const TlsDial& dial, const Budget& b, std::string& why, Io& io) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo* res = nullptr;
    const std::string port = std::to_string(dial.port);
    const int g = ::getaddrinfo(dial.host.c_str(), port.c_str(), &hints, &res);
    if (g != 0) {
        why = std::string("cannot resolve ") + dial.host + ": " + ::gai_strerror(g);
        io = Io::failed;
        return -1;
    }
    int fd = -1;
    for (addrinfo* a = res; a != nullptr && fd < 0; a = a->ai_next) {
        fd = open_socket(*a);
        if (fd < 0) continue;
        if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        if (errno == EINPROGRESS && wait_fd(fd, POLLOUT, b, io, why)) {
            int err = 0;
            socklen_t len = sizeof err;
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) break;
            why = std::string("connect: ") + std::strerror(err);
        } else if (errno != EINPROGRESS) {
            why = std::string("connect: ") + std::strerror(errno);
        }
        ::close(fd);
        fd = -1;
        if (io == Io::timed_out || io == Io::cancelled) break;
    }
    ::freeaddrinfo(res);
    if (fd >= 0) {
        const int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    } else if (why.empty()) {
        why = "connect failed";
        io = Io::failed;
    }
    return fd;
}

// A connection before (or without) TLS: plain reads and writes on the socket.
class PlainSocket final : public PlainStream {
public:
    // `last_ms`: no step ends later than this, whatever deadline it is given.
    PlainSocket(int fd, const DialClock& clock, std::uint64_t last_ms) : fd_(fd), clock_(clock), last_ms_(last_ms) {}
    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t deadline_ms,
                   const std::atomic<bool>& cancel) override {
        const Budget b{clock_, std::min(clock_.end_of(deadline_ms), last_ms_), &cancel};
        for (;;) {
            const ssize_t n = ::send(fd_, data, size, kSendFlags);
            if (n > 0) return IoResult{Io::ok, static_cast<std::size_t>(n), {}};
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                IoResult r;
                if (!wait_fd(fd_, POLLOUT, b, r.io, r.error)) return r;
                continue;
            }
            return IoResult{Io::failed, 0, std::string("send: ") + std::strerror(errno)};
        }
    }
    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t deadline_ms,
                  const std::atomic<bool>& cancel) override {
        const Budget b{clock_, std::min(clock_.end_of(deadline_ms), last_ms_), &cancel};
        for (;;) {
            const ssize_t n = ::recv(fd_, out, capacity, 0);
            if (n > 0) return IoResult{Io::ok, static_cast<std::size_t>(n), {}};
            if (n == 0) return IoResult{Io::closed, 0, {}};
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                IoResult r;
                if (!wait_fd(fd_, POLLIN, b, r.io, r.error)) return r;
                continue;
            }
            return IoResult{Io::failed, 0, std::string("recv: ") + std::strerror(errno)};
        }
    }

private:
    int fd_;
    const DialClock& clock_;
    std::uint64_t last_ms_;
};

// A connection without TLS (loopback only; Connection refuses any other host before it asks).
class PlainOnly final : public TlsStream {
public:
    PlainOnly(int fd, DialClock clock)
        : fd_(fd), clock_(std::move(clock)), sock_(fd, clock_, std::numeric_limits<std::uint64_t>::max()) {}
    ~PlainOnly() override { ::close(fd_); }
    PqTlsSessionInfo negotiated() const override { return PqTlsSessionInfo{}; }
    IoResult write(const std::uint8_t* d, std::size_t n, std::uint64_t dl, const std::atomic<bool>& c) override {
        return sock_.write(d, n, dl, c);
    }
    IoResult read(std::uint8_t* o, std::size_t n, std::uint64_t dl, const std::atomic<bool>& c) override {
        return sock_.read(o, n, dl, c);
    }

private:
    int fd_;
    DialClock clock_;  // before sock_, which reads it
    PlainSocket sock_;
};

#if defined(__APPLE__)
// What SecTrust said of one connection: whether it verified the chain for `host`, or why it refused. Held by the
// connection, found by the verify callback through the SSL's ex_data.
struct VerifyNote {
    std::string host;
    const std::vector<Der>* extra_roots = nullptr;
    bool ok = false;
    std::string why;
};

int verify_note_index() {
    static const int index = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
    return index;
}

Der der_of(X509* x) {
    Der out;
    const int n = i2d_X509(x, nullptr);
    if (n <= 0) return out;
    out.resize(static_cast<std::size_t>(n));
    unsigned char* p = out.data();
    i2d_X509(x, &p);
    return out;
}

// OpenSSL's certificate-verify callback, in place of its own chain building: the leaf and what the server sent besides
// it go to SecTrust, for the host this connection dialled.
int platform_verify_callback(X509_STORE_CTX* store, void*) {
    SSL* ssl = static_cast<SSL*>(X509_STORE_CTX_get_ex_data(store, SSL_get_ex_data_X509_STORE_CTX_idx()));
    auto* note = ssl != nullptr ? static_cast<VerifyNote*>(SSL_get_ex_data(ssl, verify_note_index())) : nullptr;
    X509* leaf = X509_STORE_CTX_get0_cert(store);
    if (note == nullptr || leaf == nullptr) {
        X509_STORE_CTX_set_error(store, X509_V_ERR_UNSPECIFIED);
        return 0;
    }
    std::vector<Der> chain{der_of(leaf)};
    if (STACK_OF(X509)* sent = X509_STORE_CTX_get0_untrusted(store)) {
        for (int i = 0; i < sk_X509_num(sent); ++i) {
            X509* x = sk_X509_value(sent, i);
            if (X509_cmp(x, leaf) != 0) chain.push_back(der_of(x));
        }
    }
    static const std::vector<Der> none;
    note->ok = platform_verify_chain(chain, note->host, note->extra_roots != nullptr ? *note->extra_roots : none,
                                     note->why);
    X509_STORE_CTX_set_error(store, note->ok ? X509_V_OK : X509_V_ERR_CERT_UNTRUSTED);
    return note->ok ? 1 : 0;
}
#else
struct VerifyNote {};  // OpenSSL verifies the chain and the name itself
#endif

class OpensslStream final : public TlsStream {
public:
    OpensslStream(int fd, SSL* ssl, DialClock clock, std::string host, std::unique_ptr<VerifyNote> note)
        : fd_(fd), ssl_(ssl), clock_(std::move(clock)), host_(std::move(host)), note_(std::move(note)) {}
    ~OpensslStream() override {
        SSL_shutdown(ssl_);  // our close_notify, without waiting for the peer's
        SSL_free(ssl_);
        ::close(fd_);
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
#if defined(__APPLE__)
        info.peer_verified = info.peer_verified && note_ != nullptr && note_->ok;
#endif
        // The verification above includes the name (SSL_set1_host; on macOS, SecTrust's policy for the host), so what it
        // verified the peer for is the host dialled. Not SSL_get0_peername: that is the certificate's own entry, a
        // wildcard, or none for an IP address.
        info.verified_name = info.peer_verified ? host_ : "";
        return info;
    }

    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t deadline_ms,
                   const std::atomic<bool>& cancel) override {
        const Budget b{clock_, clock_.end_of(deadline_ms), &cancel};
        for (;;) {
            std::size_t done = 0;
            ERR_clear_error();  // SSL_get_error reads this thread's queue: only this call's errors may be on it
            if (SSL_write_ex(ssl_, data, size, &done) == 1) return IoResult{Io::ok, done, {}};
            IoResult r;
            if (!step(SSL_get_error(ssl_, 0), b, r)) return r;
        }
    }

    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t deadline_ms,
                  const std::atomic<bool>& cancel) override {
        const Budget b{clock_, clock_.end_of(deadline_ms), &cancel};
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

    int fd_;
    SSL* ssl_;
    DialClock clock_;
    std::string host_;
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
            SSL_CTX_set_ciphersuites(ctx_, suites.c_str()) != 1) {
            why = "OpenSSL cannot be held to hybrid post-quantum TLS 1.3: " + last_ssl_error();
            return false;
        }
        if (!load_system_roots(why)) return false;
        SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
#if defined(__APPLE__)
        // macOS keeps its roots in the system, not in files OpenSSL reads: SecTrust judges the chain.
        SSL_CTX_set_cert_verify_callback(ctx_, platform_verify_callback, nullptr);
#endif
        // One read handles one record: with OpenSSL's default it would go on through a stream of records that hold no
        // data (session tickets) inside one call, where neither the deadline nor a cancel is seen.
        SSL_CTX_clear_mode(ctx_, SSL_MODE_AUTO_RETRY);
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
#if defined(__APPLE__)
        if (ok) extra_roots_.push_back(der_of(cert));
#endif
        if (cert != nullptr) X509_free(cert);
        if (bio != nullptr) BIO_free(bio);
        return ok;
    }

    const char* name() const override { return "openssl"; }

    std::unique_ptr<TlsStream> connect(const TlsDial& dial, std::string& why) override {
        const DialClock clock(dial);
        const Budget b{clock, clock.connect_end(), dial.cancel};
        Io io = Io::failed;
        const int fd = dial_tcp(dial, b, why, io);
        if (fd < 0) return nullptr;
        if (dial.before_tls) {
            PlainSocket plain(fd, clock, b.end_ms);
            static const std::atomic<bool> never{false};
            if (!dial.before_tls(plain, dial.deadline_ms, dial.cancel != nullptr ? *dial.cancel : never, why)) {
                ::close(fd);
                return nullptr;
            }
        }
        auto note = std::make_unique<VerifyNote>();
        SSL* ssl = SSL_new(ctx_);
#if defined(__APPLE__)
        note->host = dial.host;
        note->extra_roots = &extra_roots_;
        const bool noted = ssl != nullptr && SSL_set_ex_data(ssl, verify_note_index(), note.get()) == 1;
#else
        const bool noted = ssl != nullptr;
#endif
        // SSL_set1_host takes an IP address as one, matched with the certificate's IP entries; SNI names no address
        // (RFC 6066 3).
        in6_addr address;
        const bool is_ip = ::inet_pton(AF_INET, dial.host.c_str(), &address) == 1 ||
                           ::inet_pton(AF_INET6, dial.host.c_str(), &address) == 1;
        if (!noted || SSL_set_fd(ssl, fd) != 1 || SSL_set1_host(ssl, dial.host.c_str()) != 1 ||
            (!is_ip && SSL_set_tlsext_host_name(ssl, dial.host.c_str()) != 1)) {
            why = last_ssl_error();
            if (ssl != nullptr) SSL_free(ssl);
            ::close(fd);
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
                    const char* refused = X509_verify_cert_error_string(v);
#if defined(__APPLE__)
                    if (!note->why.empty()) refused = note->why.c_str();
#endif
                    why = v != X509_V_OK ? std::string("certificate: ") + refused : "handshake: " + last_ssl_error();
                }
                SSL_free(ssl);
                ::close(fd);
                return nullptr;
            }
        }
        return std::make_unique<OpensslStream>(fd, ssl, clock, dial.host, std::move(note));
    }

    std::unique_ptr<TlsStream> connect_plain(const TlsDial& dial, std::string& why) override {
        const DialClock clock(dial);
        const Budget b{clock, clock.connect_end(), dial.cancel};
        Io io = Io::failed;
        const int fd = dial_tcp(dial, b, why, io);
        if (fd < 0) return nullptr;
        return std::make_unique<PlainOnly>(fd, clock);
    }

private:
    // The roots Linux trusts. The system's own library knows where they are; the pinned one was built knowing no
    // directory of this machine, so it takes the distribution's bundle from where each family keeps it.
    bool load_system_roots(std::string& why) {
#if defined(__APPLE__)
        (void)why;  // SecTrust judges the chain (init)
        return true;
#elif defined(NEXUS_OUTBOUND_PINNED)
        for (const char* bundle : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                   "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"}) {
            if (SSL_CTX_load_verify_file(ctx_, bundle) == 1) return true;
        }
        ERR_clear_error();
        why = "no bundle of trusted roots on this machine (looked for /etc/ssl/certs/ca-certificates.crt, "
              "/etc/pki/tls/certs/ca-bundle.crt, /etc/ssl/ca-bundle.pem and /etc/ssl/cert.pem)";
        return false;
#else
        if (SSL_CTX_set_default_verify_paths(ctx_) == 1) return true;
        why = "OpenSSL cannot read the system's trusted roots: " + last_ssl_error();
        return false;
#endif
    }

    SSL_CTX* ctx_ = nullptr;
#if defined(__APPLE__)
    std::vector<Der> extra_roots_;  // the test's own roots, for SecTrust (empty in production)
#endif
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
