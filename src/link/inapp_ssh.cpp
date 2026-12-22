#include "link/inapp_ssh.h"

#include "link/device_file.h"

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

#include <libssh2.h>
#include <openssl/bio.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <openssl/pem.h>

namespace nexus::link {

// libssh2_session_init's allocator is malloc, and ssh2_userauth_publickey frees this buffer with it.
// *abstract is the PqDeviceKey* stored in the void* passed to libssh2_userauth_publickey as void**.
extern "C" {
static int pqSignCallback(LIBSSH2_SESSION*, unsigned char** sig, size_t* sigLen, const unsigned char* data,
                          size_t dataLen, void** abstract) {
    if (sig == nullptr || sigLen == nullptr || abstract == nullptr || *abstract == nullptr) return -1;
    unsigned char* mem = nullptr;
    std::size_t n = 0;
    std::string why;
    if (!pqSignAlloc(*static_cast<const PqDeviceKey*>(*abstract), data, dataLen, &mem, &n, &why)) return -1;
    *sig = mem;
    *sigLen = n;
    return 0;
}
}


namespace {

constexpr std::size_t kMlDsaPublicBytes = 1312;
constexpr std::size_t kMlDsaSignatureBytes = 2420;
constexpr std::size_t kEd25519PublicBytes = 32;
constexpr std::size_t kEd25519SignatureBytes = 64;
constexpr std::size_t kPqSignatureBytes = kMlDsaSignatureBytes + kEd25519SignatureBytes;
constexpr std::size_t kPqBlobBytes = 4 + 19 + 4 + kMlDsaPublicBytes + kEd25519PublicBytes;
constexpr char kPqMethod[] = "ssh-mldsa44-ed25519";
static_assert(kPqBlobBytes == 1371);
static_assert(kPqSignatureBytes == 2484);
static_assert(sizeof kPqMethod - 1 == 19);


const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64(const std::uint8_t* data, std::size_t size) {
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        std::uint32_t n = std::uint32_t(data[i]) << 16;
        if (i + 1 < size) n |= std::uint32_t(data[i + 1]) << 8;
        if (i + 2 < size) n |= data[i + 2];
        out += kBase64[(n >> 18) & 63];
        out += kBase64[(n >> 12) & 63];
        out += i + 1 < size ? kBase64[(n >> 6) & 63] : '=';
        out += i + 2 < size ? kBase64[n & 63] : '=';
    }
    return out;
}

void putString(std::vector<std::uint8_t>& out, const std::uint8_t* data, std::size_t size) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(std::uint8_t(size >> shift));
    out.insert(out.end(), data, data + size);
}

void putString(std::vector<std::uint8_t>& out, const std::string& s) {
    putString(out, reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

bool readFile(const std::string& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream s;
    s << in.rdbuf();
    *out = s.str();
    return true;
}

// OpenSSL's last error on this thread, as text, and the queue emptied.
std::string opensslError() {
    const unsigned long code = ERR_get_error();
    char text[256] = "";
    if (code != 0) ERR_error_string_n(code, text, sizeof text);
    ERR_clear_error();
    return text;
}

// No passphrase is ever asked for: the device's key has none, and OpenSSL's default would read a terminal.
int noPassphrase(char*, int, int, void*) {
    return 0;
}

// The public line of the key in `pem`. False, with why.
bool publicLineOf(const std::string& pem, const std::string& comment, std::string* line, std::string* why) {
    BIO* in = BIO_new_mem_buf(pem.data(), int(pem.size()));
    EVP_PKEY* pk = in != nullptr ? PEM_read_bio_PrivateKey(in, nullptr, noPassphrase, nullptr) : nullptr;
    BIO_free(in);
    char group[64] = "";
    std::size_t groupLength = 0;
    std::vector<std::uint8_t> point(65);
    std::size_t length = 0;
    const bool ok = pk != nullptr && EVP_PKEY_is_a(pk, "EC") == 1 &&
        EVP_PKEY_get_utf8_string_param(pk, OSSL_PKEY_PARAM_GROUP_NAME, group, sizeof group, &groupLength) == 1 &&
        std::string(group) == "prime256v1" &&
        EVP_PKEY_get_octet_string_param(pk, OSSL_PKEY_PARAM_ENCODED_PUBLIC_KEY, point.data(), point.size(),
            &length) == 1 && length == 65;
    EVP_PKEY_free(pk);
    if (ok) *line = ecdsaPublicLine(point, comment);
    if (!ok || line->empty()) {
        const std::string text = opensslError();
        *why = std::string("the device's ssh key does not read as an ECDSA P-256 key") + (text.empty() ? "" : ": ") +
            text;
        return false;
    }
    return true;
}

// A new P-256 key as SEC1 PEM (`EC PRIVATE KEY`, its curve named), the form the device's key has always been kept in.
bool makeKey(std::string* pem, std::string* why) {
    EVP_PKEY* pk = EVP_EC_gen("P-256");
    BIO* out = BIO_new(BIO_s_mem());
    char* data = nullptr;
    const bool ok = pk != nullptr && out != nullptr &&
        PEM_write_bio_PrivateKey_traditional(out, pk, nullptr, nullptr, 0, nullptr, nullptr) == 1;
    const long size = ok ? BIO_get_mem_data(out, &data) : 0;
    if (ok && size > 0) pem->assign(data, std::size_t(size));
    BIO_free(out);
    EVP_PKEY_free(pk);
    if (!ok || size <= 0) {
        *why = "making the device's ssh key failed: " + opensslError();
        return false;
    }
    return true;
}

std::mutex& fileLock() {
    static std::mutex m;
    return m;
}

const char* hostKeyType(int type) {
    switch (type) {
    case LIBSSH2_HOSTKEY_TYPE_RSA: return "ssh-rsa";
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return "ecdsa-sha2-nistp256";
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return "ecdsa-sha2-nistp384";
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return "ecdsa-sha2-nistp521";
    case LIBSSH2_HOSTKEY_TYPE_ED25519: return "ssh-ed25519";
    default: return "unknown";
    }
}

std::string sshError(LIBSSH2_SESSION* session) {
    char* message = nullptr;
    int length = 0;
    libssh2_session_last_error(session, &message, &length, 0);
    return message != nullptr ? std::string(message, std::size_t(length)) : std::string("unknown error");
}

void initLibssh2() {
    static std::once_flag initialized;
    std::call_once(initialized, [] { libssh2_init(0); });
}

// The session offers the post-quantum key exchange alone, and the host keys in the order the device has always asked
// for them (inapp_ssh.h). False, with why, if libssh2 takes either list only in part or not at all.
bool offerMethods(LIBSSH2_SESSION* session, std::string* why) {
    if (libssh2_session_method_pref(session, LIBSSH2_METHOD_KEX, kInAppSshKex) != 0) {
        *why = std::string("this build's ssh has no ") + kInAppSshKex + " key exchange: " + sshError(session);
        return false;
    }
    if (libssh2_session_method_pref(session, LIBSSH2_METHOD_HOSTKEY, kInAppSshHostKeys) != 0) {
        *why = "this build's ssh takes none of the host keys " + std::string(kInAppSshHostKeys) + ": " +
            sshError(session);
        return false;
    }
    // libssh2 keeps the names it has and drops the others without a word: each must be there, every one.
    const char* const kinds[] = {kInAppSshKex, kInAppSshHostKeys};
    const int methods[] = {LIBSSH2_METHOD_KEX, LIBSSH2_METHOD_HOSTKEY};
    for (int i = 0; i < 2; ++i) {
        const char** names = nullptr;
        const int count = libssh2_session_supported_algs(session, methods[i], &names);
        std::string supported = ",";
        for (int n = 0; n < count; ++n) supported += std::string(names[n]) + ",";
        if (count > 0) libssh2_free(session, names);
        std::istringstream wanted(kinds[i]);
        std::string name;
        while (std::getline(wanted, name, ','))
            if (supported.find("," + name + ",") == std::string::npos) {
                *why = "this build's ssh has no " + name;
                return false;
            }
    }
    return true;
}

CommandResult failed(int code, std::string err, const char* line = "Could not open the server link.") {
    CommandResult r;
    r.end = CommandResult::End::Exited;
    r.code = code;
    r.err = std::move(err);
    r.failureLine = line;
    return r;
}

// A TCP connection to host:port within `timeoutMs`; -1, with why.
int dial(const std::string& host, int port, int timeoutMs, std::string* why) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    const int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found);
    if (rc != 0 || found == nullptr) {
        *why = "cannot resolve " + host + ": " + gai_strerror(rc);
        return -1;
    }
    int fd = -1;
    std::string last = "no address";
    for (const addrinfo* a = found; a != nullptr && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        int r = connect(fd, a->ai_addr, a->ai_addrlen);
        if (r != 0 && errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            r = poll(&p, 1, timeoutMs) == 1 ? 0 : -1;
            int error = r == 0 ? 0 : ETIMEDOUT;
            socklen_t size = sizeof error;
            if (r == 0) getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size);
            if (error != 0) {
                errno = error;
                r = -1;
            }
        }
        if (r != 0) {
            last = std::strerror(errno);
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(found);
    if (fd < 0) {
        *why = "cannot connect to " + host + " port " + std::to_string(port) + ": " + last;
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    return fd;
}

CommandResult runOver(const InAppSshOptions& o, const SshCall& call, int timeoutSeconds) {
    initLibssh2();
    const std::string where = call.user + "@" + call.host;
    if (call.user.empty())
        return failed(255, "no user in `" + call.host + "`: the server is named `user@host` in the client config "
            "(server user@host), since this device has no ssh config to take the user from", "Enter the server as user@host.");
    DeviceKey key;
    PqDeviceKey pq;
    std::string why;
    const std::string* publicLine = nullptr;
    if (o.postQuantum) {
        if (!pqDeviceKey(o.dir, o.comment, &pq, &why))
            return failed(255, why, "Could not prepare this device's key.");
        publicLine = &pq.publicLine;
    } else if (!deviceKey(o.dir, o.comment, o.keyStore.get(), &key, &why)) {
        return failed(255, why, "Could not prepare this device's key.");
    } else {
        publicLine = &key.publicLine;
    }
    if (!o.publicCopy.empty()) {
        std::string held;
        if (!readFile(o.publicCopy, &held) || held != *publicLine + "\n")
            if (!writeFile(o.publicCopy, *publicLine + "\n", 0644, &why))
                std::fprintf(stderr, "nexus: %s\n", why.c_str());
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
    const int fd = dial(call.host, o.port, 10000, &why);
    if (fd < 0) return failed(255, why, "Could not reach the server.");
    LIBSSH2_SESSION* session = libssh2_session_init();
    LIBSSH2_CHANNEL* channel = nullptr;
    CommandResult result;
    auto finish = [&](CommandResult r) {
        if (channel != nullptr) libssh2_channel_free(channel);
        libssh2_session_disconnect(session, "done");
        libssh2_session_free(session);
        close(fd);
        return r;
    };
    libssh2_session_set_blocking(session, 1);
    libssh2_session_set_timeout(session, long(timeoutSeconds) * 1000);
    if (!offerMethods(session, &why)) return finish(failed(255, "ssh to " + where + ": " + why));
    if (libssh2_session_handshake(session, fd) != 0) {
        const int code = libssh2_session_last_errno(session);
        auto failure = failed(255, handshakeFailure(where, code, sshError(session)), handshakeLine(code));
        failure.failureCode = code;
        return finish(std::move(failure));
    }

    // The host key, trusted on first use.
    std::size_t keyLength = 0;
    int keyType = 0;
    const char* hostKey = libssh2_session_hostkey(session, &keyLength, &keyType);
    if (hostKey == nullptr)
        return finish(failed(255, "ssh to " + where + ": the server showed no host key"));
    const std::string type = hostKeyType(keyType);
    const std::string encoded = base64(reinterpret_cast<const std::uint8_t*>(hostKey), keyLength);
    // As OpenSSH names it in known_hosts: the host, or [host]:port off port 22.
    const std::string hostId = o.port == 22 ? call.host : "[" + call.host + "]:" + std::to_string(o.port);
    {
        std::lock_guard<std::mutex> lock(fileLock());
        const std::string knownPath = o.dir + "/known_hosts";
        std::string known;
        readFile(knownPath, &known);
        switch (checkHostKey(known, hostId, type, encoded)) {
        case HostKeyCheck::Known:
            break;
        case HostKeyCheck::New:
            if (!known.empty() && known.back() != '\n') known += '\n';
            if (!writeFile(knownPath, known + knownHostLine(hostId, type, encoded) + "\n", 0600, &why))
                return finish(failed(255, why));
            break;
        case HostKeyCheck::Changed:
            return finish(failed(255, "ssh to " + where + ": the server's " + type + " host key is not the one kept "
                "for it in " + knownPath + ". If its keys were made again, remove its line there; otherwise "
                "something stands between this device and the server", "The server identity has changed."));
        }
    }

    auto refuse = [&] {
        return finish(failed(255, "ssh to " + where + ": the server did not take this device's key (" +
            sshError(session) + "). Add this line to " + call.user + "'s ~/.ssh/authorized_keys on " + call.host +
            " (it is also in this app's Documents, nexus-ssh-key.pub): " + *publicLine,
            "The server refused this device's key."));
    };
    if (o.postQuantum) {
        if (pq.publicBlob.size() != kPqBlobBytes)
            return finish(failed(255, "ssh to " + where + ": the device's post-quantum key has no public blob"));
        // The void** libssh2 hands the callback is this slot, so *abstract is the key.
        void* slot = &pq;
        if (libssh2_userauth_publickey(session, call.user.c_str(), pq.publicBlob.data(), pq.publicBlob.size(),
                pqSignCallback, &slot) != 0)
            return refuse();
    } else if (libssh2_userauth_publickey_frommemory(session, call.user.c_str(), call.user.size(),
                   key.publicLine.c_str(), key.publicLine.size(), key.privatePem.c_str(), key.privatePem.size(),
                   nullptr) != 0) {
        return refuse();
    }

    channel = libssh2_channel_open_session(session);
    if (channel == nullptr)
        return finish(failed(255, "ssh to " + where + ": no session channel: " + sshError(session)));
    if (libssh2_channel_exec(channel, call.line.c_str()) != 0)
        return finish(failed(255, "ssh to " + where + ": the command did not start: " + sshError(session)));

    // Both streams until the end, without blocking on one while the other fills.
    libssh2_session_set_blocking(session, 0);
    char buffer[16384];
    for (;;) {
        bool moved = false;
        ssize_t n;
        while ((n = libssh2_channel_read(channel, buffer, sizeof buffer)) > 0) {
            result.out.append(buffer, std::size_t(n));
            moved = true;
        }
        const ssize_t outEnd = n;
        while ((n = libssh2_channel_read_stderr(channel, buffer, sizeof buffer)) > 0) {
            result.err.append(buffer, std::size_t(n));
            moved = true;
        }
        if ((outEnd < 0 && outEnd != LIBSSH2_ERROR_EAGAIN) || (n < 0 && n != LIBSSH2_ERROR_EAGAIN))
            return finish(failed(255, "ssh to " + where + ": reading the command's output failed: " +
                sshError(session)));
        if (libssh2_channel_eof(channel)) break;
        if (moved) continue;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
            std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            result.end = CommandResult::End::TimedOut;
            return finish(result);
        }
        const int directions = libssh2_session_block_directions(session);
        pollfd p{fd, short(((directions & LIBSSH2_SESSION_BLOCK_INBOUND) ? POLLIN : 0) |
            ((directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) ? POLLOUT : 0)), 0};
        if (p.events == 0) p.events = POLLIN;
        poll(&p, 1, int(std::min<long long>(left, 1000)));
    }
    while (libssh2_channel_close(channel) == LIBSSH2_ERROR_EAGAIN) {
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 1000) <= 0) break;
    }
    char* signal = nullptr;
    libssh2_channel_get_exit_signal(channel, &signal, nullptr, nullptr, nullptr, nullptr, nullptr);
    if (signal != nullptr) {
        result.end = CommandResult::End::Signaled;
        libssh2_free(session, signal);
    } else {
        result.end = CommandResult::End::Exited;
        result.code = libssh2_channel_get_exit_status(channel);
    }
    return finish(result);
}

struct OwnedKey {
    EVP_PKEY* p = nullptr;
    ~OwnedKey() { EVP_PKEY_free(p); }
    OwnedKey() = default;
    OwnedKey(const OwnedKey&) = delete;
    OwnedKey& operator=(const OwnedKey&) = delete;
};

bool readPrivate(const std::string& pem, OwnedKey* out) {
    if (pem.empty() || pem.size() > 1024 * 1024) return false;
    BIO* in = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    out->p = in != nullptr ? PEM_read_bio_PrivateKey(in, nullptr, noPassphrase, nullptr) : nullptr;
    BIO_free(in);
    return out->p != nullptr;
}

bool writePem(EVP_PKEY* key, std::string* pem) {
    BIO* out = BIO_new(BIO_s_mem());
    char* data = nullptr;
    const bool ok = key != nullptr && out != nullptr &&
        PEM_write_bio_PrivateKey(out, key, nullptr, nullptr, 0, nullptr, nullptr) == 1;
    const long size = ok ? BIO_get_mem_data(out, &data) : 0;
    if (ok && size > 0) pem->assign(data, std::size_t(size));
    BIO_free(out);
    return ok && size > 0;
}

bool rawPublic(EVP_PKEY* key, std::size_t expect, std::vector<std::uint8_t>* out) {
    std::size_t len = 0;
    if (key == nullptr || EVP_PKEY_get_raw_public_key(key, nullptr, &len) != 1 || len != expect) return false;
    out->assign(len, 0);
    return EVP_PKEY_get_raw_public_key(key, out->data(), &len) == 1 && len == expect;
}

// OpenSSL copies the octets into the signing context before this returns.
bool setContext(EVP_PKEY_CTX* pctx, const std::uint8_t* context, std::size_t contextLen) {
    std::vector<unsigned char> bytes(contextLen == 0 ? 1 : contextLen);
    if (context != nullptr && contextLen > 0) std::memcpy(bytes.data(), context, contextLen);
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_octet_string(OSSL_SIGNATURE_PARAM_CONTEXT_STRING, bytes.data(), contextLen),
        OSSL_PARAM_construct_end(),
    };
    return pctx != nullptr && EVP_PKEY_CTX_set_params(pctx, params) == 1;
}

bool digestSign(EVP_PKEY* key, const std::uint8_t* data, std::size_t len, bool context,
                std::vector<std::uint8_t>* out) {
    if (data == nullptr && len != 0) return false;
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    const unsigned char dummy = 0;
    const unsigned char* bytes = data != nullptr ? data : &dummy;
    const bool ready = md != nullptr &&
        EVP_DigestSignInit_ex(md, &pctx, nullptr, nullptr, nullptr, key, nullptr) == 1 &&
        (!context || setContext(pctx, nullptr, 0));
    std::size_t sigLen = 0;
    const bool sized = ready && EVP_DigestSign(md, nullptr, &sigLen, bytes, len) == 1 && sigLen > 0;
    if (sized) out->assign(sigLen, 0);
    std::size_t wrote = sigLen;
    const bool ok = sized && EVP_DigestSign(md, out->data(), &wrote, bytes, len) == 1;
    EVP_MD_CTX_free(md);
    if (!ok) return false;
    out->resize(wrote);
    return true;
}

bool digestVerify(EVP_PKEY* key, const std::uint8_t* data, std::size_t len, const std::uint8_t* sig, std::size_t sigLen,
                  const std::uint8_t* context, std::size_t contextLen, bool withContext) {
    if (data == nullptr && len != 0) return false;
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    const unsigned char dummy = 0;
    const unsigned char* bytes = data != nullptr ? data : &dummy;
    const bool ready = md != nullptr &&
        EVP_DigestVerifyInit_ex(md, &pctx, nullptr, nullptr, nullptr, key, nullptr) == 1 &&
        (!withContext || setContext(pctx, context, contextLen));
    const bool ok = ready && sig != nullptr && EVP_DigestVerify(md, sig, sigLen, bytes, len) == 1;
    EVP_MD_CTX_free(md);
    return ok;
}

bool loadPq(const PqDeviceKey& key, OwnedKey* mldsa, OwnedKey* ed) {
    return readPrivate(key.mldsaPem, mldsa) && readPrivate(key.ed25519Pem, ed) &&
        EVP_PKEY_is_a(mldsa->p, "ML-DSA-44") == 1 && EVP_PKEY_is_a(ed->p, "ED25519") == 1;
}

bool signRaw(const PqDeviceKey& key, const std::uint8_t* data, std::size_t len, std::vector<std::uint8_t>* out,
             std::string* why) {
    OwnedKey mldsa, ed;
    std::vector<std::uint8_t> mlSig, edSig;
    const bool ok = loadPq(key, &mldsa, &ed) && digestSign(mldsa.p, data, len, true, &mlSig) &&
        mlSig.size() == kMlDsaSignatureBytes && digestSign(ed.p, data, len, false, &edSig) &&
        edSig.size() == kEd25519SignatureBytes;
    if (!ok) {
        if (why != nullptr) *why = "signing with the device's post-quantum ssh key failed: " + opensslError();
        return false;
    }
    out->clear();
    out->insert(out->end(), mlSig.begin(), mlSig.end());
    out->insert(out->end(), edSig.begin(), edSig.end());
    return out->size() == kPqSignatureBytes;
}

} // namespace

const char kInAppSshKex[] = "mlkem768x25519-sha256";
const char kInAppSshHostKeys[] =
    "ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256";

const char* handshakeLine(int code) {
    if (code == LIBSSH2_ERROR_KEX_FAILURE) return "The key exchange failed.";
    if (code == LIBSSH2_ERROR_TIMEOUT) return "The server took too long to answer.";
    if (code == LIBSSH2_ERROR_SOCKET_DISCONNECT) return "The server closed the connection.";
    return "The server handshake failed.";
}

std::string handshakeFailure(const std::string& where, int code, const std::string& message) {
    if (code == LIBSSH2_ERROR_KEX_FAILURE)
        return "ssh to " + where + ": the handshake failed: key exchange failed (offered " + kInAppSshKex + ")";
    return "ssh to " + where + ": the handshake failed: " + message;
}

bool inAppSshOffers(std::string* why) {
    initLibssh2();
    LIBSSH2_SESSION* session = libssh2_session_init();
    if (session == nullptr) {
        *why = "libssh2 made no session";
        return false;
    }
    const bool ok = offerMethods(session, why);
    libssh2_session_free(session);
    return ok;
}

bool parseSshCall(const Command& c, SshCall* out, std::string* why) {
    const auto& a = c.arguments;
    SshCall call;
    // The link's own two shapes (bootstrap.h): ssh -G -- HOST, and ssh OPTIONS -- HOST LINE.
    if (a.size() == 3 && a[0] == "-G" && a[1] == "--" && !a[2].empty() && a[2][0] != '-') {
        call.kind = SshCall::Kind::Resolve;
        call.host = a[2];
    } else {
        std::size_t dashes = 0;
        while (dashes < a.size() && a[dashes] != "--") ++dashes;
        if (dashes == 0 || dashes + 3 != a.size() || a[dashes + 1].empty() || a[dashes + 1][0] == '-' || a[0] == "-G") {
            *why = "the in-app ssh runs only the link's own commands, not `" + c.shown + "`";
            return false;
        }
        call.kind = SshCall::Kind::Run;
        call.host = a[dashes + 1];
        call.line = a[dashes + 2];
    }
    const auto at = call.host.rfind('@');
    if (at != std::string::npos) {
        call.user = call.host.substr(0, at);
        call.host = call.host.substr(at + 1);
    }
    if (call.host.empty()) {
        *why = "no host in `" + c.shown + "`";
        return false;
    }
    *out = call;
    return true;
}

std::string ecdsaPublicLine(const std::vector<std::uint8_t>& point, const std::string& comment) {
    if (point.size() != 65 || point[0] != 0x04) return {};
    std::vector<std::uint8_t> blob;
    putString(blob, "ecdsa-sha2-nistp256");
    putString(blob, "nistp256");
    putString(blob, point.data(), point.size());
    std::string line = "ecdsa-sha2-nistp256 " + base64(blob.data(), blob.size());
    if (!comment.empty()) line += " " + comment;
    return line;
}

HostKeyCheck checkHostKey(const std::string& text, const std::string& host, const std::string& type,
                          const std::string& base64Key) {
    std::istringstream lines(text);
    std::string line;
    bool seen = false;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string hosts, keptType, kept;
        if (!(words >> hosts >> keptType >> kept) || hosts[0] == '#') continue;
        bool named = false;
        std::istringstream names(hosts);
        std::string name;
        while (std::getline(names, name, ',')) named = named || name == host;
        if (!named) continue;
        seen = true;
        if (keptType == type && kept == base64Key) return HostKeyCheck::Known;
    }
    return seen ? HostKeyCheck::Changed : HostKeyCheck::New;
}

std::string knownHostLine(const std::string& host, const std::string& type, const std::string& base64Key) {
    return host + " " + type + " " + base64Key;
}

std::vector<std::uint8_t> mldsaEd25519PublicBlob(const std::uint8_t* mldsa, std::size_t mldsaLen,
                                                 const std::uint8_t* ed25519, std::size_t ed25519Len) {
    if (mldsa == nullptr || ed25519 == nullptr || mldsaLen != kMlDsaPublicBytes || ed25519Len != kEd25519PublicBytes)
        return {};
    std::vector<std::uint8_t> combined;
    combined.reserve(kMlDsaPublicBytes + kEd25519PublicBytes);
    combined.insert(combined.end(), mldsa, mldsa + mldsaLen);
    combined.insert(combined.end(), ed25519, ed25519 + ed25519Len);
    std::vector<std::uint8_t> blob;
    blob.reserve(kPqBlobBytes);
    putString(blob, std::string(kPqMethod));
    putString(blob, combined.data(), combined.size());
    return blob;
}

std::string mldsaEd25519PublicLine(const std::vector<std::uint8_t>& blob, const std::string& comment) {
    if (blob.size() != kPqBlobBytes || blob[0] != 0 || blob[1] != 0 || blob[2] != 0 || blob[3] != 19) return {};
    if (std::string(reinterpret_cast<const char*>(blob.data() + 4), 19) != kPqMethod) return {};
    std::string line = std::string(kPqMethod) + " " + base64(blob.data(), blob.size());
    if (!comment.empty()) line += " " + comment;
    return line;
}

bool pqDeviceKey(const std::string& dir, const std::string& comment, PqDeviceKey* out, std::string* why) {
    std::lock_guard<std::mutex> lock(fileLock());
    const std::string mldsaPath = dir + "/" + kPqMldsaFile;
    const std::string edPath = dir + "/" + kPqEd25519File;
    const std::string pubPath = dir + "/" + kPqPublicFile;
    std::string mldsaPem;
    std::string edPem;
    const bool haveMl = readFile(mldsaPath, &mldsaPem);
    const bool haveEd = readFile(edPath, &edPem);
    if (haveMl != haveEd) {
        *why = "the device's post-quantum ssh key is incomplete (" + dir + ")";
        return false;
    }
    if (!haveMl) {
        EVP_PKEY* ml = EVP_PKEY_Q_keygen(nullptr, nullptr, "ML-DSA-44");
        EVP_PKEY* ed = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
        const bool made = writePem(ml, &mldsaPem) && writePem(ed, &edPem);
        EVP_PKEY_free(ml);
        EVP_PKEY_free(ed);
        if (!made) {
            *why = "making the device's post-quantum ssh key failed: " + opensslError();
            return false;
        }
        if (!writeFile(mldsaPath, mldsaPem, 0600, why) || !writeFile(edPath, edPem, 0600, why)) return false;
    }
    PqDeviceKey key;
    key.mldsaPem = std::move(mldsaPem);
    key.ed25519Pem = std::move(edPem);
    OwnedKey ml;
    OwnedKey ed;
    std::vector<std::uint8_t> mlPub;
    std::vector<std::uint8_t> edPub;
    if (!loadPq(key, &ml, &ed) || !rawPublic(ml.p, kMlDsaPublicBytes, &mlPub) ||
        !rawPublic(ed.p, kEd25519PublicBytes, &edPub)) {
        *why = "the device's post-quantum ssh key does not read as ML-DSA-44 and Ed25519 (" + dir + "): " +
            opensslError();
        return false;
    }
    key.publicBlob = mldsaEd25519PublicBlob(mlPub.data(), mlPub.size(), edPub.data(), edPub.size());
    key.publicLine = mldsaEd25519PublicLine(key.publicBlob, comment);
    if (key.publicBlob.size() != kPqBlobBytes || key.publicLine.empty()) {
        *why = "the device's post-quantum ssh key does not read as ML-DSA-44 and Ed25519 (" + dir + ")";
        return false;
    }
    std::string held;
    if (!readFile(pubPath, &held) || held != key.publicLine + "\n")
        if (std::string copy; !writeFile(pubPath, key.publicLine + "\n", 0644, &copy))
            std::fprintf(stderr, "nexus: %s\n", copy.c_str());
    *out = std::move(key);
    return true;
}

std::vector<std::uint8_t> pqSign(const PqDeviceKey& key, const std::uint8_t* data, std::size_t len, std::string* why) {
    std::vector<std::uint8_t> out;
    if (!signRaw(key, data, len, &out, why)) return {};
    return out;
}

bool pqSignAlloc(const PqDeviceKey& key, const std::uint8_t* data, std::size_t len, unsigned char** out,
                 std::size_t* outLen, std::string* why) {
    if (out == nullptr || outLen == nullptr) return false;
    std::vector<std::uint8_t> raw;
    if (!signRaw(key, data, len, &raw, why) || raw.size() != kPqSignatureBytes) return false;
    void* mem = std::malloc(raw.size());
    if (mem == nullptr) {
        if (why != nullptr) *why = "signing with the device's post-quantum ssh key failed: out of memory";
        return false;
    }
    std::memcpy(mem, raw.data(), raw.size());
    *out = static_cast<unsigned char*>(mem);
    *outLen = raw.size();
    return true;
}

bool pqSignatureVerifies(const PqDeviceKey& key, const std::uint8_t* data, std::size_t dataLen, const std::uint8_t* sig,
                         std::size_t sigLen, const std::uint8_t* context, std::size_t contextLen) {
    if (sig == nullptr || sigLen != kPqSignatureBytes) return false;
    OwnedKey mldsa;
    OwnedKey ed;
    std::vector<std::uint8_t> mlPub;
    std::vector<std::uint8_t> edPub;
    if (!loadPq(key, &mldsa, &ed) || !rawPublic(mldsa.p, kMlDsaPublicBytes, &mlPub) ||
        !rawPublic(ed.p, kEd25519PublicBytes, &edPub))
        return false;
    // The published blob has to be these public keys. A signature for a different key must not pass.
    if (mldsaEd25519PublicBlob(mlPub.data(), mlPub.size(), edPub.data(), edPub.size()) != key.publicBlob) return false;
    return digestVerify(mldsa.p, data, dataLen, sig, kMlDsaSignatureBytes, context, contextLen, true) &&
        digestVerify(ed.p, data, dataLen, sig + kMlDsaSignatureBytes, kEd25519SignatureBytes, nullptr, 0, false);
}

bool deviceKey(const std::string& dir, const std::string& comment, DeviceKey* out, std::string* why) {
    return deviceKey(dir, comment, nullptr, out, why);
}

KeyCrypto deviceKeyCrypto(const std::string& comment) {
    KeyCrypto c;
    c.make = [](std::string* pem, std::string* why) { return makeKey(pem, why); };
    c.publicLine = [comment](const std::string& pem, std::string* line, std::string* why) {
        return publicLineOf(pem, comment, line, why);
    };
    return c;
}

bool deviceKey(const std::string& dir, const std::string& comment, SecretStore* store, DeviceKey* out,
               std::string* why) {
    std::lock_guard<std::mutex> lock(fileLock());
    const std::string path = dir + "/ssh-key";
    DeviceKey key;
    if (store != nullptr) {
        PosixKeyFile file(path);
        KeptKey kept;
        if (!keepDeviceKey(*store, file, deviceKeyCrypto(comment), &kept, why)) return false;
        if (!kept.warning.empty()) std::fprintf(stderr, "nexus: %s\n", kept.warning.c_str());
        key.privatePem = std::move(kept.privatePem);
        key.publicLine = std::move(kept.publicLine);
    } else {
        if (!readFile(path, &key.privatePem)) {
            if (!makeKey(&key.privatePem, why) || !writeFile(path, key.privatePem, 0600, why)) return false;
        }
        if (!publicLineOf(key.privatePem, comment, &key.publicLine, why)) {
            *why += " (" + path + ")";
            return false;
        }
    }
    std::string held;
    if (!readFile(path + ".pub", &held) || held != key.publicLine + "\n")
        if (std::string copy; !writeFile(path + ".pub", key.publicLine + "\n", 0644, &copy)) std::fprintf(stderr, "nexus: %s\n", copy.c_str());
    *out = std::move(key);
    return true;
}

CommandRunner inAppSsh(InAppSshOptions options) {
    return [options](const Command& c, int timeoutSeconds) {
        SshCall call;
        std::string why;
        if (!parseSshCall(c, &call, &why)) {
            CommandResult r;
            r.end = CommandResult::End::NotStarted;
            r.err = why;
            return r;
        }
        if (call.kind == SshCall::Kind::Resolve) {
            CommandResult r;
            r.end = CommandResult::End::Exited;
            r.out = "hostname " + call.host + "\n";
            return r;
        }
        return runOver(options, call, timeoutSeconds);
    };
}

} // namespace nexus::link
