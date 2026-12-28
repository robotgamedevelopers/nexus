// An in-process TLS backend for the outbound tests: no sockets, no clock of its own. A script says what the handshake
// negotiates and what the server answers; a hook runs at the start of every backend operation, where a test moves its
// clock or sets the cancel flag.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/outbound/outbound.h"

namespace fake {

using nexus::app::outbound::Io;
using nexus::app::outbound::IoResult;
using nexus::app::outbound::PqTlsSessionInfo;
using nexus::app::outbound::TlsBackend;
using nexus::app::outbound::TlsDial;
using nexus::app::outbound::TlsStream;

// verified_name "=" stands for the host the client dialled (as a real backend reports it); a test sets another to
// make the certificate name someone else.
inline PqTlsSessionInfo hybrid_tls() {
    return PqTlsSessionInfo{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true, "="};
}

struct Script {
    bool connect_ok = true;
    std::string connect_error = "connection refused";
    PqTlsSessionInfo tls = hybrid_tls();
    std::string response;                 // what the server sends
    std::vector<std::string> responses;   // if set: what it sends on the first, second, ... connection
    bool close_at_end = true;             // after the response: closed (close_notify); else the read times out
    std::vector<std::size_t> read_sizes;  // the most bytes each read gives, cycled; empty: as many as asked
    std::size_t write_max = 0;            // the most bytes a write takes; 0: all
    Io write_io = Io::ok;                 // anything else: every write fails so
    Io read_io = Io::ok;                  // anything else: every read fails so, with read_error
    std::string read_error;
    // Called at the start of every operation: "connect", "write", "read".
    std::function<void(const char* op)> on_op;
    // What the server sends on the plain connection before the handshake (STARTTLS), when the dial asks for that.
    std::string plain_response;
    std::string plain_endless;                // after plain_response, sent again and again, never blocking
    std::function<void()> on_plain_read;  // called at the start of every plain read
};

// What the server was sent, kept in a buffer reserved once and wiped when it goes (the secret-scan test reads it).
class Sent {
public:
    Sent() { bytes_.reserve(1u << 16); }
    ~Sent() { wipe(); }
    void append(const std::uint8_t* d, std::size_t n) {
        if (bytes_.size() + n > bytes_.capacity()) n = bytes_.capacity() - bytes_.size();
        bytes_.append(reinterpret_cast<const char*>(d), n);
    }
    const std::string& str() const { return bytes_; }
    void wipe() {
        if (!bytes_.empty()) nexus::app::vault::wipe_memory(&bytes_[0], bytes_.size());
        bytes_.clear();
    }

private:
    std::string bytes_;
};

class Stream final : public TlsStream {
public:
    Stream(Script& script, const std::string& response, Sent& sent, int& reads, std::string host = {})
        : script_(script), response_(response), sent_(sent), reads_(reads), host_(std::move(host)) {}

    void extend(std::uint64_t) override {}  // it keeps no clock

    PqTlsSessionInfo negotiated() const override {
        PqTlsSessionInfo t = script_.tls;
        if (t.verified_name == "=") t.verified_name = t.peer_verified ? host_ : std::string();
        return t;
    }

    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t, const std::atomic<bool>&) override {
        if (script_.on_op) script_.on_op("write");
        if (script_.write_io != Io::ok) return IoResult{script_.write_io, 0, "write refused by the fake"};
        const std::size_t n = script_.write_max == 0 ? size : std::min(size, script_.write_max);
        sent_.append(data, n);
        return IoResult{Io::ok, n, {}};
    }

    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t, const std::atomic<bool>&) override {
        if (script_.on_op) script_.on_op("read");
        ++reads_;
        if (script_.read_io != Io::ok) return IoResult{script_.read_io, 0, script_.read_error};
        if (at_ >= response_.size()) {
            return script_.close_at_end ? IoResult{Io::closed, 0, {}} : IoResult{Io::timed_out, 0, "no answer"};
        }
        std::size_t n = std::min(capacity, response_.size() - at_);
        if (!script_.read_sizes.empty()) n = std::min(n, script_.read_sizes[next_++ % script_.read_sizes.size()]);
        std::copy(response_.begin() + static_cast<std::ptrdiff_t>(at_),
                  response_.begin() + static_cast<std::ptrdiff_t>(at_ + n), out);
        at_ += n;
        return IoResult{Io::ok, n, {}};
    }

private:
    Script& script_;
    const std::string& response_;
    Sent& sent_;
    int& reads_;
    std::string host_;
    std::size_t at_ = 0;
    std::size_t next_ = 0;
};

// The plain connection before the handshake: the script's plain_response, and what was written to it.
class Plain final : public nexus::app::outbound::PlainStream {
public:
    Plain(const Script& script, std::string& sent) : script_(script), response_(script.plain_response), sent_(sent) {}
    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t, const std::atomic<bool>&) override {
        sent_.append(reinterpret_cast<const char*>(data), size);
        return IoResult{Io::ok, size, {}};
    }
    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t, const std::atomic<bool>&) override {
        if (script_.on_plain_read) script_.on_plain_read();
        if (at_ >= response_.size()) {
            const std::string& more = script_.plain_endless;
            if (more.empty() || capacity < more.size()) return IoResult{Io::closed, 0, {}};
            std::copy(more.begin(), more.end(), out);
            return IoResult{Io::ok, more.size(), {}};
        }
        const std::size_t n = std::min(capacity, response_.size() - at_);
        std::copy(response_.begin() + static_cast<std::ptrdiff_t>(at_),
                  response_.begin() + static_cast<std::ptrdiff_t>(at_ + n), out);
        at_ += n;
        return IoResult{Io::ok, n, {}};
    }

private:
    const Script& script_;
    const std::string& response_;
    std::string& sent_;
    std::size_t at_ = 0;
};

class Backend final : public TlsBackend {
public:
    Script script;
    Sent sent;
    std::string plain_sent;
    TlsDial last_dial;
    int connects = 0;
    int reads = 0;

    const char* name() const override { return "fake"; }

    std::unique_ptr<TlsStream> connect(const TlsDial& dial, std::string& why) override {
        if (script.on_op) script.on_op("connect");
        ++connects;
        last_dial = dial;
        if (!script.connect_ok) {
            why = script.connect_error;
            return nullptr;
        }
        if (dial.before_tls) {
            Plain plain(script, plain_sent);
            if (!dial.before_tls(plain, dial.deadline_ms, *dial.cancel, why)) return nullptr;
        }
        return stream(false, dial.host);
    }

    std::unique_ptr<TlsStream> connect_plain(const TlsDial& dial, std::string& why) override {
        if (script.on_op) script.on_op("connect");
        ++connects;
        ++plain_connects;
        last_dial = dial;
        if (!script.connect_ok) {
            why = script.connect_error;
            return nullptr;
        }
        return stream(true, dial.host);
    }

    int plain_connects = 0;

private:
    std::unique_ptr<TlsStream> stream(bool, const std::string& host) {
        const std::size_t index = static_cast<std::size_t>(connects - 1);
        const std::string& response = index < script.responses.size() ? script.responses[index] : script.response;
        return std::make_unique<Stream>(script, response, sent, reads, host);
    }
};

// A secret source holding one secret per name, copied into the lease's buffer at the moment of use.
class Secrets final : public nexus::app::outbound::SecretSource {
public:
    std::string seat = "emma";
    std::string name = "DISCORD_TOKEN";
    const char* value = nullptr;  // not owned (a test keeps it outside the heap)
    std::string fail_why;
    int leases = 0;

    bool lease(std::string_view s, std::string_view n, nexus::app::vault::SecretBytes& out, std::string& why) override {
        ++leases;
        if (!fail_why.empty()) {
            why = fail_why;
            return false;
        }
        if (s != seat || n != name || value == nullptr) {
            why = "no such secret";
            return false;
        }
        out.assign_utf8(value);
        return true;
    }
};

inline std::string ok_response(const std::string& body, const std::string& status = "200 OK") {
    return "HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + body;
}

}  // namespace fake
