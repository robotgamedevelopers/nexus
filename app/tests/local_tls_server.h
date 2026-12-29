// A TLS server on the loopback for a test: a CA and a certificate made at run time (no key in the tree), TLS 1.3 with
// X25519MLKEM768 or the groups named, and one answer for each request, from the test's own function. A thread and real
// sockets, each wait bounded. POSIX, and only with OpenSSL linked. The certificates are
// app/outbound/tests/outbound_functional_test.cpp's.
#pragma once

#include <atomic>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <utility>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

namespace local_tls {

struct Cert {
    std::string cert_pem, key_pem;
};

inline std::string pem_of(X509* x) {
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(b, x);
    char* data = nullptr;
    const long len = BIO_get_mem_data(b, &data);
    std::string out(data, static_cast<std::size_t>(len));
    BIO_free(b);
    return out;
}

inline std::string pem_of(EVP_PKEY* key) {
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr);
    char* data = nullptr;
    const long len = BIO_get_mem_data(b, &data);
    std::string out(data, static_cast<std::size_t>(len));
    BIO_free(b);
    return out;
}

inline void add_ext(X509* x, X509* issuer, int nid, const std::string& value) {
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
                                   reinterpret_cast<const unsigned char*>("nexus local test CA"), -1, -1, 0);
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

class Server {
public:
    // `answer`: the whole HTTP answer to a whole request. Called on the server's thread.
    Server(const Cert& cert, std::function<std::string(const std::string& request)> answer, const char* groups = "X25519MLKEM768")
        : answer_(std::move(answer)) {
        ctx_ = SSL_CTX_new(TLS_server_method());
        SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION);
        SSL_CTX_set1_groups_list(ctx_, groups);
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
        ::listen(fd_, 4);
        socklen_t len = sizeof a;
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len);
        port_ = ntohs(a.sin_port);
        thread_ = std::thread([this] {
            while (!stop_.load()) {
                pollfd p{fd_, POLLIN, 0};
                if (::poll(&p, 1, 50) > 0) one();
            }
        });
    }
    ~Server() {
        stop_.store(true);
        thread_.join();
        ::close(fd_);
        SSL_CTX_free(ctx_);
    }
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    std::string at(const std::string& path) const { return "https://localhost:" + std::to_string(port_) + path; }

private:
    static bool whole(const std::string& req) {
        const auto head = req.find("\r\n\r\n");
        if (head == std::string::npos) return false;
        for (const char* name : {"Content-Length: ", "content-length: "}) {
            if (const auto at = req.find(name); at != std::string::npos && at < head)
                return req.size() >= head + 4 + static_cast<std::size_t>(std::atol(req.c_str() + at + 16));
        }
        return true;
    }
    void one() {
        const int c = ::accept(fd_, nullptr, nullptr);
        if (c < 0) return;
        const timeval tv{5, 0};
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        SSL* ssl = SSL_new(ctx_);
        SSL_set_fd(ssl, c);
        if (SSL_accept(ssl) == 1) {
            std::string req;
            char buf[4096];
            while (!whole(req)) {
                const int n = SSL_read(ssl, buf, sizeof buf);
                if (n <= 0) break;
                req.append(buf, static_cast<std::size_t>(n));
            }
            const std::string answer = whole(req) ? answer_(req) : std::string();
            if (!answer.empty()) SSL_write(ssl, answer.data(), static_cast<int>(answer.size()));
            SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        ::close(c);
    }

    std::function<std::string(const std::string&)> answer_;
    std::atomic<bool> stop_{false};
    SSL_CTX* ctx_ = nullptr;
    int fd_ = -1;
    unsigned port_ = 0;
    std::thread thread_;
};

}  // namespace local_tls
