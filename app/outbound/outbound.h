// nexus application: the outbound HTTPS client that nexus_mail, nexus_bsky and nexus_discord share (roadmap row 1.11).
//
// One call is one connection: dial, handshake, check what the handshake negotiated, take the credential from the
// vault, send, read, close. What it insists on:
//   - TLS 1.3 with a hybrid post-quantum key exchange (X25519MLKEM768 and its kin). A server that negotiates a
//     classical group is refused by name (broker::verify_pq_tls), before any byte of the request is sent and before the
//     credential is taken from the vault.
//   - The peer's certificate chain verified against the system's roots and naming the host (the backend's duty; a
//     session it reports unverified is refused).
//   - A deadline: every step checks the call's clock against it, and the backend is handed it.
//   - A bound on the answer: the body kept is at most max_response_bytes + 1 bytes, and a larger answer is refused
//     (too_large); the head is at most kMaxHeadBytes.
//   - The credential is leased from the vault at the moment of use, written into one wiped buffer with the request,
//     and wiped when the call ends, whatever its outcome. No copy of it is left in freed memory (the test
//     outbound_secret_scan_test scans every freed block for it).
//   - The credential is scrubbed from every error and from the answer's body (but one that is itself a credential,
//     HttpsCall::answer_is_credential).
//
// The call blocks the thread it runs on. It never runs on the engine's loop: make_https_job hands it to the async job
// coordinator (app/engine/async_jobs.h), whose worker runs it and whose loop delivers the answer.
//
// The TLS library is a seam (TlsBackend): OpenSSL 3.5, the system's or, on macOS and older Linux, the pinned one built
// from source. Where none is linked (Windows) make_system_tls_backend() answers null and says why.
// The model OutboundCall.tla (app/outbound/models) describes one call's steps; outbound_walk binds it to this code.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/broker/traits.h"
#include "app/engine/async_jobs.h"
#include "nexus/vault/types.h"

namespace nexus::app::vault {
class VaultStore;
class WrapKeyStore;
}

namespace nexus::app::outbound {

using broker::PqTlsSessionInfo;
using ClockMsFn = std::function<std::uint64_t()>;

// The key exchange groups a connection offers, in order of preference: hybrid post-quantum only. A backend that
// negotiates anything else is refused by name after the handshake.
inline const std::vector<std::string>& offered_groups() {
    static const std::vector<std::string> groups = {"X25519MLKEM768", "SecP256r1MLKEM768", "SecP384r1MLKEM1024"};
    return groups;
}
// The TLS 1.3 suites a connection offers: 256-bit AEADs only (broker::verify_pq_tls).
inline const std::vector<std::string>& offered_ciphers() {
    static const std::vector<std::string> ciphers = {"TLS_AES_256_GCM_SHA384", "TLS_CHACHA20_POLY1305_SHA256"};
    return ciphers;
}

// The most bytes a response's status line and headers may take. v1's tools read answers with Python's http.client
// (src/server/bsky_call.cpp, discord_call.cpp at v1.0.80), which refuses a header line over 65536 bytes.
inline constexpr std::size_t kMaxHeadBytes = 65536;
// v1's per-request timeout for an HTTP call (bsky_call.cpp TIMEOUT = 25).
inline constexpr std::uint64_t kDefaultTimeoutMs = 25000;
// v1's Bluesky bound on one answer (bsky_call.cpp MAX_BYTES = 262144); Discord's is 1 MiB (discord_call.cpp MAX_RESP).
inline constexpr std::size_t kDefaultMaxResponseBytes = 262144;

enum class Io : std::uint8_t { ok, closed, timed_out, cancelled, failed };

struct IoResult {
    Io io = Io::failed;
    std::size_t bytes = 0;
    std::string error;
};

// The connection before its TLS handshake, for a protocol's plain words ahead of it (SMTP's STARTTLS on port 587).
// Nothing secret is ever written to it.
class PlainStream {
public:
    virtual ~PlainStream() = default;
    virtual IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t deadline_ms,
                           const std::atomic<bool>& cancel) = 0;
    virtual IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t deadline_ms,
                          const std::atomic<bool>& cancel) = 0;
};

// Run by the backend on the plain connection before the handshake; false (with why) ends the connection.
using BeforeTls = std::function<bool(PlainStream& plain, std::uint64_t deadline_ms, const std::atomic<bool>& cancel,
                                     std::string& why)>;

// What a backend dials: the host, the groups and suites to offer, and when to give up.
struct TlsDial {
    std::string host;
    std::uint16_t port = 443;
    std::vector<std::string> groups;
    std::vector<std::string> ciphers;
    // The clock every deadline of this connection is counted on. The backend keeps a copy for the stream it returns.
    // Empty: the backend's own, and budget_ms then bounds the whole connection.
    ClockMsFn clock;
    std::uint64_t deadline_ms = 0;  // on `clock`
    // How long connecting may take, `before_tls` and the handshake included. Never more than connecting: each write and
    // read after it has the deadline it is given.
    std::uint64_t budget_ms = 0;
    const std::atomic<bool>* cancel = nullptr;
    BeforeTls before_tls;  // empty: TLS from the first byte
};

// One TLS connection, handshake done.
class TlsStream {
public:
    virtual ~TlsStream() = default;
    // What the handshake negotiated: the version ("TLSv1.3"), the key exchange group, the suite, and whether the
    // peer's chain verified against the system's roots and named the host.
    virtual PqTlsSessionInfo negotiated() const = 0;
    // Writes some of `data` (ok with bytes > 0), or says why not. Gives up at `deadline_ms` or when `cancel` is set.
    virtual IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t deadline_ms,
                           const std::atomic<bool>& cancel) = 0;
    // Reads at most `capacity` bytes into `out` (ok with bytes > 0), or closed at the peer's close_notify.
    virtual IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t deadline_ms,
                          const std::atomic<bool>& cancel) = 0;
};

// A TLS library: connects, runs `dial.before_tls` on the plain connection if there is one, completes the handshake
// offering only `dial.groups` and `dial.ciphers`, and verifies the peer's chain against the system's roots.
class TlsBackend {
public:
    virtual ~TlsBackend() = default;
    virtual const char* name() const = 0;
    // Null, with why, when it cannot connect or the handshake fails.
    virtual std::unique_ptr<TlsStream> connect(const TlsDial& dial, std::string& why) = 0;
    // A connection without TLS, as v1's mail client made toward a local bridge (tls=false). The client asks for one
    // only toward the loopback address (127.0.0.1 or ::1) and refuses every other host itself.
    virtual std::unique_ptr<TlsStream> connect_plain(const TlsDial& dial, std::string& why) = 0;
};

// The TLS library this build links (OpenSSL 3.5, openssl_backend.cpp), or null (with why) when it links none.
std::unique_ptr<TlsBackend> make_system_tls_backend(std::string& why);
// The same, also trusting one root (PEM) besides the system's: for the functional test's own local server only.
std::unique_ptr<TlsBackend> make_test_tls_backend(const std::string& root_pem, std::string& why);

// True when `kex` is one of the groups the client offers (any case): a backend that negotiated anything else, a pure
// ML-KEM group included, is refused.
bool is_offered_group(std::string_view kex);

// Where credentials come from, at the moment of use.
class SecretSource {
public:
    virtual ~SecretSource() = default;
    // Fills `out` with the secret `name` of `seat`, or says why not (never the secret).
    virtual bool lease(std::string_view seat, std::string_view name, vault::SecretBytes& out, std::string& why) = 0;
};

// Secrets from the server's vault at `root` (the engine's <state_dir>/vault): each lease opens the vault afresh on its
// own (VaultStore is not shared between threads; a job's worker never touches the engine's), and the seat's own
// identity (VaultStore::load_local_identity) unwraps the seat's own secret. `wrap_store` and `mas_owner` are the ones the
// engine opens its own store with: without the first a wrapped seat key does not open, without the second a registry
// with a _MAS key is refused. A lease changes nothing in the vault (VaultStore::load with recover false).
class VaultSecretSource final : public SecretSource {
public:
    explicit VaultSecretSource(std::string root, std::shared_ptr<vault::WrapKeyStore> wrap_store = {},
                               std::string mas_owner = {})
        : root_(std::move(root)), wrap_store_(std::move(wrap_store)), mas_owner_(std::move(mas_owner)) {}
    bool lease(std::string_view seat, std::string_view name, vault::SecretBytes& out, std::string& why) override;

private:
    std::string root_;
    std::shared_ptr<vault::WrapKeyStore> wrap_store_;
    std::string mas_owner_;
};

// Where a call's credential goes.
struct Credential {
    std::string seat;  // the calling AI's seat, as its connection names it; never a request's argument
    std::string name;  // the secret's name in that seat's vault, as the registry names it
    enum class Into : std::uint8_t { header, json_body } into = Into::header;
    std::string header = "Authorization";  // header: the header's name
    std::string prefix;                    // header: written before the secret ("Bot ", "Bearer ")
    std::string body_marker;               // json_body: the marker in the body that the JSON-escaped secret replaces
};

struct HttpsCall {
    std::string method = "GET";
    std::string url;  // https://host[:port][/path][?query]
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::optional<Credential> credential;
    std::uint64_t timeout_ms = kDefaultTimeoutMs;
    std::size_t max_response_bytes = kDefaultMaxResponseBytes;
    // The answer's body is itself a credential (a token endpoint's), which may be the one that was sent: it is handed
    // over as it came, and the caller wipes it. Errors and headers are scrubbed all the same.
    bool answer_is_credential = false;
};

enum class Outcome : std::uint8_t { ok, refused, failed, timed_out, cancelled, too_large };
const char* outcome_name(Outcome outcome) noexcept;

struct HttpsAnswer {
    Outcome outcome = Outcome::failed;
    int status = 0;
    std::string reason;  // the status line's words ("Too Many Requests"); may be empty
    std::vector<std::pair<std::string, std::string>> headers;  // names lowercased
    std::string body;
    PqTlsSessionInfo tls;
    std::string error;  // why it is not ok; never the credential
};

// One call's steps, in order (the model's phases).
enum class Phase : std::uint8_t { idle, dialing, verified, leased, sending, reading, done };
const char* phase_name(Phase phase) noexcept;

// What the client is, after each step: what outbound_walk records for TLC.
struct CallState {
    const char* step = "begin";  // the step just taken (the model's action)
    Phase phase = Phase::idle;
    bool pq_ok = false;         // the handshake passed verify_pq_tls
    bool handshook = false;     // a handshake completed (whatever it negotiated)
    bool secret_held = false;   // a leased credential is in this client's memory
    bool sent_any = false;      // a byte of the request went to the peer
    bool sent_all = false;
    std::size_t received = 0;   // body bytes kept
    std::size_t bound = 0;      // max_response_bytes
    Outcome outcome = Outcome::failed;  // meaningful at done
    std::string error;          // at done: the answer's error
};

// What a handshake-only probe of a host found.
struct ProbeResult {
    PqTlsSessionInfo tls;
    std::string error;  // empty when the handshake passed verify_pq_tls
};

class HttpsClient {
public:
    // `secrets` may be null for a client whose calls carry no credential. `clock` gives milliseconds on any monotonic
    // scale; the deadline is on it.
    HttpsClient(TlsBackend& backend, SecretSource* secrets, ClockMsFn clock);

    HttpsAnswer call(const HttpsCall& call, const std::atomic<bool>& cancel);

    // Dials `host`, completes the handshake and checks it as a call does, sends nothing, and closes.
    ProbeResult probe(const std::string& host, std::uint16_t port, std::uint64_t timeout_ms,
                      const std::atomic<bool>& cancel);

    // Called after every step with the client's state (the trace walk's view); none by default.
    using Observer = std::function<void(const CallState&)>;
    void set_observer(Observer observer) { observer_ = std::move(observer); }

private:
    TlsBackend& backend_;
    SecretSource* secrets_;
    ClockMsFn clock_;
    Observer observer_;
};

// broker::PqTlsTransport over an HttpsClient, for the broker's tool handlers (app/broker/social_services.cpp). It runs
// on the job's worker thread with that job's cancel flag. mail_session is not built yet (row 1.11 part 2).
class OutboundTlsTransport final : public broker::PqTlsTransport {
public:
    OutboundTlsTransport(HttpsClient& client, const std::atomic<bool>& cancel,
                         std::uint64_t timeout_ms = kDefaultTimeoutMs,
                         std::size_t max_response_bytes = kDefaultMaxResponseBytes)
        : client_(client), cancel_(cancel), timeout_ms_(timeout_ms), max_response_bytes_(max_response_bytes) {}

    bool check_pq_tls(const std::string& host, std::uint16_t port, PqTlsSessionInfo& out_tls,
                      std::string& out_error) override;
    broker::HttpResponse http_request(const broker::HttpRequest& req) override;
    bool mail_session(const std::string& protocol, const std::string& host, std::uint16_t port,
                      const std::vector<std::string>& commands, PqTlsSessionInfo& out_tls,
                      std::vector<std::string>& out_responses, std::string& out_error) override;

private:
    HttpsClient& client_;
    const std::atomic<bool>& cancel_;
    std::uint64_t timeout_ms_;
    std::size_t max_response_bytes_;
};

// Who a job is for, as the engine's connection names it.
struct JobOwner {
    std::string ai_name;
    std::string session_id = "0";
    engine::AsyncConnectionTag conn;
    std::string tool_name;
};

// The async job that runs one call off the engine's loop: its work runs `call` on the coordinator's worker with the
// job's cancel flag; its deadline is the call's (started_at_ms + timeout_ms); `on_answer` is called once, on the loop,
// with the answer, or with a timed_out / cancelled answer when the coordinator ends the job first. The job holds the
// client until its work is done.
engine::AsyncJobSpec make_https_job(std::shared_ptr<HttpsClient> client, HttpsCall call, JobOwner owner,
                                    std::uint64_t started_at_ms, std::function<void(HttpsAnswer)> on_answer);

}  // namespace nexus::app::outbound
