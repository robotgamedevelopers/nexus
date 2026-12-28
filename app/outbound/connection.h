// nexus application: one outbound post-quantum TLS connection, step by step (OutboundCall.tla's actions). The HTTPS
// client (https_client.cpp) and the mail sessions (mail_session.cpp) are its two users: each opens it, sends and reads
// through it, and finishes it; it owns the deadline, the cancel flag, the post-quantum check, the credential's lease and
// its wiping, the bound on what is kept, and the scrub of every error.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/outbound/outbound.h"

namespace nexus::app::outbound {

// A step that could not go on: how the call ends and why.
struct Stop {
    Outcome outcome = Outcome::failed;
    std::string why;
};

class Connection {
public:
    Connection(TlsBackend& backend, SecretSource* secrets, const ClockMsFn& clock, const HttpsClient::Observer& observer,
               const std::atomic<bool>& cancel, std::uint64_t timeout_ms, std::size_t max_bytes,
               const std::optional<Credential>& credential);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Dial, handshake, the post-quantum check, and the credential's lease if the call has one. The deadline starts here
    // (the clock now plus the timeout). `host_label` names the peer in errors.
    // `plaintext`: no TLS, allowed only toward 127.0.0.1 or ::1 (refused at once otherwise, before any dial). A
    // plaintext connection to the loopback passes the connection's check in place of the post-quantum one.
    std::optional<Stop> open(const std::string& host, std::uint16_t port, const std::string& host_label,
                             BeforeTls before_tls = {}, bool plaintext = false);

    // The leased credential (empty without one); valid until finish.
    const vault::SecretBytes& secret() const noexcept { return secret_; }
    bool has_credential() const noexcept { return credential_.has_value(); }
    const std::string& credential_name() const;

    // Sends all of `data`; `last` says whether it is the last of what this exchange sends (the model's Send(all)).
    std::optional<Stop> send(const std::uint8_t* data, std::size_t size, bool last);
    // One read of at most `capacity` bytes. A closed peer is io closed. A stop (deadline, cancel, failure) is a Stop.
    std::optional<Stop> read(std::uint8_t* out, std::size_t capacity, IoResult& result);
    // Reports what is kept of the answer so far after a read (the model's ReadTo).
    void kept(std::size_t bytes);

    // The bound on what is kept of the answers; 0: none (nexus_mail, as v1).
    std::size_t max_bytes() const noexcept { return max_bytes_; }
    const PqTlsSessionInfo& tls() const noexcept { return tls_; }
    std::optional<Stop> stopped() const;
    std::string stop_words(Outcome o) const;
    // Moves the deadline: the call waited `ms` for the server's own memory (RoomWait).
    void extend(std::uint64_t ms) {
        deadline_ += ms;
        if (stream_) stream_->extend(ms);
    }

    // Ends the call: scrubs every form of the credential from `error` and each text in `texts`, wipes the credential
    // and every buffer, and reports the finish step.
    void finish(Outcome outcome, std::string& error, std::vector<std::string*> texts);

    // Scrubs every form of the credential from `text` (as finish does), for a text built before the end.
    void scrub(std::string& text) const;
    // One more form of the credential to scrub (SASL PLAIN's base64 of "\0user\0password"); wiped with the rest.
    void also_scrub(vault::SecretBytes form) { forms_.push_back(std::move(form)); }

private:
    void step(const char* name, Phase phase);
    void wipe();

    TlsBackend& backend_;
    SecretSource* secrets_;
    const ClockMsFn& clock_;
    const HttpsClient::Observer& observer_;
    const std::atomic<bool>& cancel_;
    std::uint64_t timeout_ms_;
    std::size_t max_bytes_;
    const std::optional<Credential>& credential_;
    std::uint64_t deadline_ = 0;
    std::unique_ptr<TlsStream> stream_;
    PqTlsSessionInfo tls_;
    vault::SecretBytes secret_;
    std::vector<vault::SecretBytes> forms_;
    CallState state_;
};

// Wipes all a string ever held in its present buffer (its whole capacity), then empties it.
void wipe_all(std::string& s);

// The loopback addresses a plaintext connection may go to.
bool is_loopback(std::string_view host);

// Helpers that write a secret only into wiped buffers.
std::size_t json_escaped_size(const std::uint8_t* s, std::size_t n);
std::uint8_t* json_escape_into(std::uint8_t* at, const std::uint8_t* s, std::size_t n);
vault::SecretBytes base64_secret(const std::uint8_t* s, std::size_t n);

}  // namespace nexus::app::outbound
