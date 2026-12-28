// Functional test (label functional): outbound calls through the TLS library this build links (OpenSSL 3.5, the
// system's or the pinned one; openssl_backend.cpp), against a local TLS server this test starts on the loopback. The
// test makes its own CA and a leaf certificate it signs, at run time (no key in the tree). The chain is verified as the
// platform verifies it: OpenSSL against the system's roots on Linux, SecTrust on macOS. Sockets, threads and real time, each wait bounded.
//
//   - with the test CA trusted (make_test_tls_backend), a server offering X25519MLKEM768: the call is ok, the group
//     reported is X25519MLKEM768, the name verified is the host dialled;
//   - without it (make_system_tls_backend, the platform's roots alone): the same server is refused by its certificate,
//     and nothing is sent;
//   - a server offering only X25519: the handshake fails (the client offers no classical group), nothing is sent;
//   - a certificate from the test CA for another name: refused, nothing is sent;
//   - each step keeps its own deadline, on the caller's clock (the test's, moved by the server, no real waits): a
//     connect of 8 s within its 10 s, then an answer 12 s after the request, is read; an answer that never comes ends
//     at the read's deadline; a handshake past the connect's budget ends there, and nothing is sent;
//   - a server that echoes the credential: no freed block, OpenSSL's own included (CRYPTO_set_mem_functions), holds it.
//
// With no TLS library linked the test cannot run: it says so in one line that its registration then expects
// (tests/CMakeLists.txt), and exits 1.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "app/outbound/outbound.h"
#include "check.h"

#if defined(NEXUS_OUTBOUND_OPENSSL)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

namespace ob = nexus::app::outbound;

#if defined(NEXUS_OUTBOUND_OPENSSL)
namespace {

constexpr char kSecret[] = "functional-credential-0123456789-ABCDEFGHIJKLMNOPQRS";
std::atomic<long> g_hits{0};

bool holds_secret(const unsigned char* p, std::size_t n) {
    const std::size_t m = sizeof(kSecret) - 1;
    for (std::size_t i = 0; i + m <= n; ++i) {
        if (p[i] == static_cast<unsigned char>(kSecret[0]) && std::memcmp(p + i, kSecret, m) == 0) return true;
    }
    return false;
}

// OpenSSL's allocations, scanned as they are freed: each block carries its size in a 16-byte header.
void* scan_malloc(std::size_t n, const char*, int) {
    void* base = std::malloc(n + 16);
    if (base == nullptr) return nullptr;
    *static_cast<std::size_t*>(base) = n;
    return static_cast<unsigned char*>(base) + 16;
}
void scan_free(void* p, const char*, int) {
    if (p == nullptr) return;
    unsigned char* base = static_cast<unsigned char*>(p) - 16;
    if (holds_secret(static_cast<unsigned char*>(p), *reinterpret_cast<std::size_t*>(base))) g_hits.fetch_add(1);
    std::free(base);
}
void* scan_realloc(void* p, std::size_t n, const char* f, int l) {
    if (p == nullptr) return scan_malloc(n, f, l);
    void* q = scan_malloc(n, f, l);
    if (q == nullptr) return nullptr;
    const std::size_t old = *reinterpret_cast<std::size_t*>(static_cast<unsigned char*>(p) - 16);
    std::memcpy(q, p, old < n ? old : n);
    scan_free(p, f, l);
    return q;
}

using Sock = int;
void close_sock(Sock s) { ::close(s); }
int poll_one(Sock s, int ms) {
    pollfd p{s, POLLIN, 0};
    return ::poll(&p, 1, ms);
}
void read_timeout(Sock s, int seconds) {
    timeval tv{seconds, 0};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

struct Cert {
    std::string cert_pem, key_pem;
};

std::string pem_of(X509* x) {
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(b, x);
    char* data = nullptr;
    const long len = BIO_get_mem_data(b, &data);
    std::string out(data, static_cast<std::size_t>(len));
    BIO_free(b);
    return out;
}

std::string pem_of(EVP_PKEY* key) {
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr);
    char* data = nullptr;
    const long len = BIO_get_mem_data(b, &data);
    std::string out(data, static_cast<std::size_t>(len));
    BIO_free(b);
    return out;
}

void add_ext(X509* x, X509* issuer, int nid, const std::string& value) {
    X509V3_CTX ctx;
    X509V3_set_ctx(&ctx, issuer, x, nullptr, nullptr, 0);
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value.c_str());
    X509_add_ext(x, ext, -1);
    X509_EXTENSION_free(ext);
}

// The test's own CA: a P-256 key and a self-signed CA certificate, made at run time.
struct Ca {
    EVP_PKEY* key = nullptr;
    X509* cert = nullptr;
    long serial = 1;
    Ca() {
        key = EVP_EC_gen("P-256");
        cert = X509_new();
        ASN1_INTEGER_set(X509_get_serialNumber(cert), serial++);
        X509_gmtime_adj(X509_getm_notBefore(cert), -60);
        X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
        X509_set_pubkey(cert, key);
        X509_NAME* name = X509_get_subject_name(cert);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("nexus outbound test CA"), -1, -1, 0);
        X509_set_issuer_name(cert, name);
        add_ext(cert, cert, NID_basic_constraints, "critical,CA:TRUE");
        add_ext(cert, cert, NID_key_usage, "critical,keyCertSign,cRLSign");
        add_ext(cert, cert, NID_subject_key_identifier, "hash");
        X509_sign(cert, key, EVP_sha256());
    }
    ~Ca() {
        X509_free(cert);
        EVP_PKEY_free(key);
    }
    Ca(const Ca&) = delete;
    Ca& operator=(const Ca&) = delete;
    std::string pem() const { return pem_of(cert); }

    // A server certificate for `name` (subjectAltName DNS:name, serverAuth), signed by this CA.
    Cert leaf(const std::string& name) {
        EVP_PKEY* k = EVP_EC_gen("P-256");
        X509* x = X509_new();
        X509_set_version(x, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(x), serial++);
        X509_gmtime_adj(X509_getm_notBefore(x), -60);
        X509_gmtime_adj(X509_getm_notAfter(x), 3600);
        X509_set_pubkey(x, k);
        X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>(name.c_str()), -1, -1, 0);
        X509_set_issuer_name(x, X509_get_subject_name(cert));
        add_ext(x, cert, NID_basic_constraints, "critical,CA:FALSE");
        add_ext(x, cert, NID_key_usage, "critical,digitalSignature");
        add_ext(x, cert, NID_ext_key_usage, "serverAuth");
        add_ext(x, cert, NID_subject_alt_name, (name == "127.0.0.1" ? "IP:" : "DNS:") + name);
        add_ext(x, cert, NID_authority_key_identifier, "keyid:always");
        X509_sign(x, key, EVP_sha256());
        Cert out{pem_of(x), pem_of(k)};
        X509_free(x);
        EVP_PKEY_free(k);
        return out;
    }
};

// One connection's worth of TLS server on 127.0.0.1, in a thread: answers an HTTP request with `body` (or, when
// echo is set, with what it received). Its waits are bounded (accept 10 s, reads 10 s).
class Server {
public:
    // `pause` is called before the handshake (0) and before the answer (1), to pass time.
    using Pause = std::function<void(int)>;
    Server(const Cert& cert, const char* groups, bool echo, Pause pause = {}) : pause_(std::move(pause)), echo_(echo) {
        ctx_ = SSL_CTX_new(TLS_server_method());
        SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION);
        SSL_CTX_set1_groups_list(ctx_, groups);
        SSL_CTX_set_options(ctx_, SSL_OP_CLEANSE_PLAINTEXT);
        BIO* cb = BIO_new_mem_buf(cert.cert_pem.data(), static_cast<int>(cert.cert_pem.size()));
        X509* x = PEM_read_bio_X509(cb, nullptr, nullptr, nullptr);
        BIO* kb = BIO_new_mem_buf(cert.key_pem.data(), static_cast<int>(cert.key_pem.size()));
        EVP_PKEY* k = PEM_read_bio_PrivateKey(kb, nullptr, nullptr, nullptr);
        SSL_CTX_use_certificate(ctx_, x);
        SSL_CTX_use_PrivateKey(ctx_, k);
        X509_free(x);
        EVP_PKEY_free(k);
        BIO_free(cb);
        BIO_free(kb);
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a);
        ::listen(fd_, 1);
        socklen_t len = sizeof a;
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len);
        port_ = ntohs(a.sin_port);
        thread_ = std::thread([this] { serve(); });
    }
    ~Server() {
        if (thread_.joinable()) thread_.join();
        close_sock(fd_);
        SSL_CTX_free(ctx_);
    }
    std::uint16_t port() const { return port_; }
    // What the server saw, once it is done with its one connection.
    std::string received() {
        if (thread_.joinable()) thread_.join();
        return got_;
    }

private:
    void serve() {
        if (poll_one(fd_, 10000) <= 0) return;
        const Sock c = ::accept(fd_, nullptr, nullptr);
        if (c < 0) return;
        read_timeout(c, 10);
        SSL* ssl = SSL_new(ctx_);
        SSL_set_fd(ssl, static_cast<int>(c));
        if (pause_) pause_(0);
        if (SSL_accept(ssl) == 1) {
            char buf[4096];
            std::string req;
            req.reserve(65536);
            while (req.find("\r\n\r\n") == std::string::npos) {
                const int n = SSL_read(ssl, buf, sizeof buf);
                if (n <= 0) break;
                req.append(buf, static_cast<std::size_t>(n));
            }
            OPENSSL_cleanse(buf, sizeof buf);
            got_ = req.find(kSecret) != std::string::npos ? "credential" : "no credential";
            if (pause_) pause_(1);
            std::string body = echo_ ? req : std::string("ok");
            std::string resp;
            resp.reserve(body.size() + 128);
            resp += "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
            resp += body;
            SSL_write(ssl, resp.data(), static_cast<int>(resp.size()));
            SSL_shutdown(ssl);
            for (std::string* s : {&req, &body, &resp}) {
                s->resize(s->capacity());
                if (!s->empty()) OPENSSL_cleanse(&(*s)[0], s->size());
            }
        } else {
            got_ = "no handshake";
        }
        SSL_free(ssl);
        close_sock(c);
    }

    Pause pause_;
    bool echo_;
    SSL_CTX* ctx_ = nullptr;
    Sock fd_{};
    std::uint16_t port_ = 0;
    std::thread thread_;
    std::string got_;
};

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

class OneSecret final : public ob::SecretSource {
public:
    bool lease(std::string_view, std::string_view, nexus::app::vault::SecretBytes& out, std::string&) override {
        out.assign_utf8(kSecret);
        return true;
    }
};

ob::HttpsAnswer call(ob::TlsBackend& backend, std::uint16_t port, bool with_credential,
                     const std::string& host = "localhost") {
    OneSecret secrets;
    ob::HttpsClient client(backend, &secrets, steady_ms);
    ob::HttpsCall c;
    c.url = "https://" + host + ":" + std::to_string(port) + "/x";
    c.timeout_ms = 10000;
    if (with_credential) {
        ob::Credential cred;
        cred.seat = "emma";
        cred.name = "TEST_TOKEN";
        cred.prefix = "Bearer ";
        c.credential = cred;
    }
    std::atomic<bool> cancel{false};
    return client.call(c, cancel);
}

// The test's clock: only the server's pauses move it. Each pause then waits until the client has looked at the clock
// again (twice: the first look may have begun before the move), so a client that gives up at that time has done so.
struct TestClock {
    std::atomic<std::uint64_t> now{1000};
    std::atomic<std::uint64_t> looks{0};
    ob::ClockMsFn fn() {
        return [this] {
            looks.fetch_add(1);
            return now.load();
        };
    }
    void pass(std::uint64_t ms) {
        now.fetch_add(ms);
        const std::uint64_t from = looks.load();
        for (int i = 0; i < 1000 && looks.load() < from + 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
};

// Connecting held to 10 s, as the Claude renewal holds it; the exchange keeps the call's own deadline.
class TenSecondConnect final : public ob::TlsBackend {
public:
    TenSecondConnect(ob::TlsBackend& inner, ob::ClockMsFn clock) : inner_(inner), clock_(std::move(clock)) {}
    const char* name() const override { return inner_.name(); }
    std::unique_ptr<ob::TlsStream> connect(const ob::TlsDial& dial, std::string& why) override {
        ob::TlsDial d = dial;
        d.budget_ms = 10000;
        d.deadline_ms = clock_() + 10000;
        return inner_.connect(d, why);
    }
    std::unique_ptr<ob::TlsStream> connect_plain(const ob::TlsDial&, std::string&) override { return nullptr; }

private:
    ob::TlsBackend& inner_;
    ob::ClockMsFn clock_;
};

// One call of 40 s in all over a connect of at most 10 s, to a server that lets `connect_ms` pass before the handshake
// and `answer_ms` before its answer.
ob::HttpsAnswer timed_call(ob::TlsBackend& backend, const Cert& cert, std::uint64_t connect_ms, std::uint64_t answer_ms,
                           std::string& received, std::uint64_t& ended_at) {
    TestClock clock;
    ob::HttpsAnswer a;
    {
        Server s(cert, "X25519MLKEM768", false,
                 [&](int step) { clock.pass(step == 0 ? connect_ms : answer_ms); });
        TenSecondConnect bounded(backend, clock.fn());
        OneSecret secrets;
        ob::HttpsClient client(bounded, &secrets, clock.fn());
        ob::HttpsCall c;
        c.url = "https://localhost:" + std::to_string(s.port()) + "/x";
        c.timeout_ms = 40000;
        ob::Credential cred;
        cred.seat = "emma";
        cred.name = "TEST_TOKEN";
        c.credential = cred;
        const std::atomic<bool> cancel{false};
        a = client.call(c, cancel);
        ended_at = clock.now.load() - 1000;
        received = s.received();
    }
    return a;
}

void test_each_step_its_own_deadline(ob::TlsBackend& backend, const Cert& cert) {
    std::string received;
    std::uint64_t at = 0;
    ob::HttpsAnswer a = timed_call(backend, cert, 8000, 12000, received, at);
    CHECK_MSG(a.outcome == ob::Outcome::ok && a.status == 200 && a.body == "ok", a.error);
    CHECK(received == "credential" && at == 20000);
    // No answer within the call's 40 s: the read ends at its deadline, never later.
    a = timed_call(backend, cert, 8000, 32000, received, at);
    CHECK_MSG(a.outcome == ob::Outcome::timed_out, a.error);
    CHECK(received == "credential");
    // The handshake past the connect's 10 s: ended there, with nothing sent.
    a = timed_call(backend, cert, 10000, 0, received, at);
    CHECK_MSG(a.outcome == ob::Outcome::failed && a.error.find("timed out") != std::string::npos, a.error);
    CHECK(received == "no handshake");
}

// The same of a connection without TLS, and of a dial that carries no clock: its budget ends its reads.
void test_plain_deadlines(ob::TlsBackend& backend) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(fd, 4) == 0 &&
          ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) == 0);
    const std::atomic<bool> cancel{false};
    TestClock clock;
    ob::TlsDial dial;
    dial.host = "127.0.0.1";
    dial.port = ntohs(a.sin_port);
    dial.clock = clock.fn();
    dial.deadline_ms = 11000;
    dial.budget_ms = 10000;
    dial.cancel = &cancel;
    std::string why;
    std::uint8_t byte = 0;
    if (auto stream = backend.connect_plain(dial, why)) {
        const int c = ::accept(fd, nullptr, nullptr);
        std::thread later([&] {
            clock.pass(20000);  // past the connect's end, before the read's
            CHECK(::send(c, "x", 1, 0) == 1);
        });
        const ob::IoResult r = stream->read(&byte, 1, 41000, cancel);
        later.join();
        CHECK_MSG(r.io == ob::Io::ok && byte == 'x', r.error);
        std::thread never([&] { clock.pass(20000); });
        CHECK(stream->read(&byte, 1, 41000, cancel).io == ob::Io::timed_out);
        clock.looks.fetch_add(2);  // nobody looks any more
        never.join();
        ::close(c);
    } else {
        CHECK_MSG(false, why);
    }
    dial.clock = nullptr;
    dial.budget_ms = 200;
    if (auto stream = backend.connect_plain(dial, why)) {
        CHECK(stream->read(&byte, 1, ~std::uint64_t{0}, cancel).io == ob::Io::timed_out);
    } else {
        CHECK_MSG(false, why);
    }
    ::close(fd);
}

}  // namespace
#endif

int main() {
#if defined(NEXUS_OUTBOUND_OPENSSL)
    // As the engine does: a write to a connection the other side closed is an error, never a signal.
    std::signal(SIGPIPE, SIG_IGN);
    // Before OpenSSL allocates anything.
    CHECK(CRYPTO_set_mem_functions(scan_malloc, scan_realloc, scan_free) == 1);
    Ca ca;
    const Cert local = ca.leaf("localhost");
    std::string why;
    auto backend = ob::make_test_tls_backend(ca.pem(), why);
    CHECK(backend != nullptr);
    if (!backend) {
        std::fprintf(stderr, "outbound_functional: %s\n", why.c_str());
        return check::finish("outbound_functional_test");
    }
    // The CA trusted: verified, for the host dialled.
    {
        Server s(local, "X25519MLKEM768", false);
        const ob::HttpsAnswer a = call(*backend, s.port(), false);
        CHECK_MSG(a.outcome == ob::Outcome::ok && a.status == 200 && a.body == "ok", a.error);
        CHECK(a.tls.kex == "X25519MLKEM768" && a.tls.tls_version == "TLSv1.3" && a.tls.peer_verified);
        CHECK(a.tls.verified_name == "localhost");
        CHECK(a.tls.cipher == "TLS_AES_256_GCM_SHA384" || a.tls.cipher == "TLS_CHACHA20_POLY1305_SHA256");
    }
    // The CA not trusted (the platform's roots alone): refused by its certificate, nothing sent.
    {
        std::string swhy;
        auto system = ob::make_system_tls_backend(swhy);
        CHECK_MSG(system != nullptr, swhy);
        if (system) {
            Server s(local, "X25519MLKEM768", false);
            const ob::HttpsAnswer a = call(*system, s.port(), true);
            CHECK_MSG(a.outcome == ob::Outcome::failed && a.error.find("certificate") != std::string::npos, a.error);
            CHECK(s.received() != "credential");
        }
    }
    // An address, verified by the certificate's IP entry: OpenSSL reports no peer name for one (nor the host for a
    // wildcard), so this catches the name checked against the certificate's own entry instead of the host verified.
    {
        const Cert address = ca.leaf("127.0.0.1");
        std::string awhy;
        auto trusting = ob::make_test_tls_backend(ca.pem(), awhy);
        CHECK_MSG(trusting != nullptr, awhy);
        if (trusting) {
            Server s(address, "X25519MLKEM768", false);
            const ob::HttpsAnswer a = call(*trusting, s.port(), false, "127.0.0.1");
            CHECK_MSG(a.outcome == ob::Outcome::ok && a.tls.verified_name == "127.0.0.1", a.error);
        }
    }
    {
        Server s(local, "X25519", false);
        const ob::HttpsAnswer a = call(*backend, s.port(), true);
        CHECK_MSG(a.outcome == ob::Outcome::failed && a.error.find("handshake") != std::string::npos, a.error);
        CHECK(s.received() != "credential");
    }
    test_each_step_its_own_deadline(*backend, local);
    test_plain_deadlines(*backend);
    // A certificate from the trusted CA, for another name.
    {
        const Cert other = ca.leaf("other.example");
        Server s(other, "X25519MLKEM768", false);
        const ob::HttpsAnswer a = call(*backend, s.port(), true);
        CHECK_MSG(a.outcome == ob::Outcome::failed && a.error.find("certificate") != std::string::npos, a.error);
        CHECK(s.received() != "credential");
    }
    {
        const long before = g_hits.load();
        {
            Server s(local, "X25519MLKEM768", true);
            const ob::HttpsAnswer a = call(*backend, s.port(), true);
            CHECK_MSG(a.outcome == ob::Outcome::ok && a.body.find("<TEST_TOKEN>") != std::string::npos, a.error);
            CHECK(a.body.find(kSecret) == std::string::npos);
            CHECK(s.received() == "credential");
        }
        backend.reset();
        CHECK_MSG(g_hits.load() - before == 0,
                  std::to_string(g_hits.load() - before) + " freed OpenSSL block(s) held the credential");
    }
    return check::finish("outbound_functional_test");
#else
    std::string why;
    const auto backend = ob::make_system_tls_backend(why);
    std::printf("outbound_functional: EXPECTED TO FAIL: no TLS backend: %s\n", why.c_str());
    return backend ? 0 : 1;
#endif
}
