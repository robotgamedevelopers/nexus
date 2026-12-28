// nexus application: one outbound post-quantum TLS connection (connection.h).
#include "app/outbound/connection.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <string_view>
#include <utility>

#include "app/broker/policy.h"

namespace nexus::app::outbound {

std::size_t json_escaped_size(const std::uint8_t* s, std::size_t n) {
    std::size_t out = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t c = s[i];
        if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t' || c == '\b' || c == '\f') out += 2;
        else if (c < 0x20u) out += 6;
        else out += 1;
    }
    return out;
}

std::uint8_t* json_escape_into(std::uint8_t* at, const std::uint8_t* s, std::size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t c = s[i];
        auto put2 = [&](char b) { *at++ = '\\'; *at++ = static_cast<std::uint8_t>(b); };
        switch (c) {
            case '"': put2('"'); break;
            case '\\': put2('\\'); break;
            case '\n': put2('n'); break;
            case '\r': put2('r'); break;
            case '\t': put2('t'); break;
            case '\b': put2('b'); break;
            case '\f': put2('f'); break;
            default:
                if (c < 0x20u) {
                    *at++ = '\\'; *at++ = 'u'; *at++ = '0'; *at++ = '0';
                    *at++ = static_cast<std::uint8_t>(kHex[c >> 4]);
                    *at++ = static_cast<std::uint8_t>(kHex[c & 0x0Fu]);
                } else {
                    *at++ = c;
                }
        }
    }
    return at;
}

vault::SecretBytes base64_secret(const std::uint8_t* s, std::size_t n) {
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    vault::SecretBytes out(((n + 2) / 3) * 4);
    std::size_t o = 0;
    for (std::size_t i = 0; i < n; i += 3) {
        const std::uint32_t v = (std::uint32_t(s[i]) << 16) | (i + 1 < n ? std::uint32_t(s[i + 1]) << 8 : 0u) |
                                (i + 2 < n ? std::uint32_t(s[i + 2]) : 0u);
        out.data()[o++] = static_cast<std::uint8_t>(kB64[(v >> 18) & 63u]);
        out.data()[o++] = static_cast<std::uint8_t>(kB64[(v >> 12) & 63u]);
        out.data()[o++] = static_cast<std::uint8_t>(i + 1 < n ? kB64[(v >> 6) & 63u] : '=');
        out.data()[o++] = static_cast<std::uint8_t>(i + 2 < n ? kB64[v & 63u] : '=');
    }
    return out;
}

Connection::Connection(TlsBackend& backend, SecretSource* secrets, const ClockMsFn& clock,
                       const HttpsClient::Observer& observer, const std::atomic<bool>& cancel,
                       std::uint64_t timeout_ms, std::size_t max_bytes, const std::optional<Credential>& credential)
    : backend_(backend),
      secrets_(secrets),
      clock_(clock),
      observer_(observer),
      cancel_(cancel),
      timeout_ms_(timeout_ms),
      max_bytes_(max_bytes),
      credential_(credential) {
    state_.bound = max_bytes;
}

Connection::~Connection() { wipe(); }

const std::string& Connection::credential_name() const {
    static const std::string none;
    return credential_ ? credential_->name : none;
}

std::optional<Stop> Connection::stopped() const {
    if (cancel_.load(std::memory_order_acquire)) return Stop{Outcome::cancelled, stop_words(Outcome::cancelled)};
    if ((clock_ ? clock_() : 0) >= deadline_) return Stop{Outcome::timed_out, stop_words(Outcome::timed_out)};
    return std::nullopt;
}

std::string Connection::stop_words(Outcome o) const {
    if (o == Outcome::cancelled) return "cancelled";
    return "timed out after " + std::to_string(timeout_ms_) + " ms";
}

void Connection::step(const char* name, Phase phase) {
    state_.step = name;
    state_.phase = phase;
    // Read from the buffers themselves, not a flag the code sets: what the model calls secretHeld.
    state_.secret_held = !secret_.empty() || !forms_.empty();
    if (observer_) observer_(state_);
}

bool is_loopback(std::string_view host) { return host == "127.0.0.1" || host == "::1"; }

namespace {
// A plain stream whose every operation first asks whether the call has ended.
class HeldPlain final : public PlainStream {
public:
    HeldPlain(PlainStream& inner, std::function<std::optional<Stop>()> stopped)
        : inner_(inner), stopped_(std::move(stopped)) {}
    IoResult write(const std::uint8_t* data, std::size_t size, std::uint64_t deadline,
                   const std::atomic<bool>& cancel) override {
        if (auto stop = stopped_()) return ended(*stop);
        return inner_.write(data, size, deadline, cancel);
    }
    IoResult read(std::uint8_t* out, std::size_t capacity, std::uint64_t deadline,
                  const std::atomic<bool>& cancel) override {
        if (auto stop = stopped_()) return ended(*stop);
        return inner_.read(out, capacity, deadline, cancel);
    }

private:
    static IoResult ended(const Stop& stop) {
        return IoResult{stop.outcome == Outcome::cancelled ? Io::cancelled : Io::timed_out, 0, stop.why};
    }
    PlainStream& inner_;
    std::function<std::optional<Stop>()> stopped_;
};

bool same_host(std::string_view a, std::string_view b) {
    if (a.size() != b.size() || a.empty()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}
}  // namespace

bool is_offered_group(std::string_view kex) {
    for (const auto& g : offered_groups()) {
        if (same_host(g, kex)) return true;
    }
    return false;
}

std::optional<Stop> Connection::open(const std::string& host, std::uint16_t port, const std::string& host_label,
                                     BeforeTls before_tls, bool plaintext) {
    if (plaintext && !is_loopback(host)) {
        return Stop{Outcome::refused, "refused: a connection without TLS may go only to 127.0.0.1 or ::1, not " +
                                          host_label};
    }
    deadline_ = (clock_ ? clock_() : 0) + timeout_ms_;
    step("dial", Phase::dialing);

    TlsDial dial;
    dial.host = host;
    dial.port = port;
    dial.groups = offered_groups();
    dial.ciphers = offered_ciphers();
    dial.clock = clock_;
    dial.deadline_ms = deadline_;
    dial.budget_ms = timeout_ms_;
    dial.cancel = &cancel_;
    if (before_tls) {
        // The exchange before the handshake is held to the call's deadline and cancel at every operation, as every one
        // after it is: a peer that never stops sending would otherwise never let it end.
        dial.before_tls = [this, inner = std::move(before_tls)](PlainStream& plain, std::uint64_t deadline,
                                                                const std::atomic<bool>& cancel, std::string& why) {
            HeldPlain held(plain, [this] { return stopped(); });
            return inner(held, deadline, cancel, why);
        };
    }
    std::string why;
    stream_ = plaintext ? backend_.connect_plain(dial, why) : backend_.connect(dial, why);
    if (auto late = stopped()) return late;
    if (!stream_) return Stop{Outcome::failed, "connect to " + host_label + " failed: " + why};

    std::string pq_why;
    if (plaintext) {
        tls_ = PqTlsSessionInfo{"none", "none", "none", false, ""};
        state_.pq_ok = true;  // the loopback, checked above
    } else {
        tls_ = stream_->negotiated();
        state_.pq_ok = broker::verify_pq_tls(tls_, pq_why);
        if (state_.pq_ok && !is_offered_group(tls_.kex)) {
            state_.pq_ok = false;
            pq_why = "PQ-TLS refused: key exchange '" + tls_.kex + "' was not offered (offered: hybrid only)";
        }
        if (state_.pq_ok && !same_host(tls_.verified_name, host)) {
            state_.pq_ok = false;
            pq_why = "PQ-TLS refused: the certificate was verified for '" + tls_.verified_name + "', not '" + host + "'";
        }
    }
    state_.handshook = true;
    if (!state_.pq_ok) {
        step("handshake", Phase::dialing);
        return Stop{Outcome::refused, pq_why + " (" + host_label + ")"};
    }
    step("handshake", Phase::verified);

    if (credential_) {
        if (auto late = stopped()) return late;
        std::string lease_why;
        if (secrets_ == nullptr) return Stop{Outcome::failed, "no secret source for credential '" + credential_->name + "'"};
        if (!secrets_->lease(credential_->seat, credential_->name, secret_, lease_why) || secret_.empty()) {
            secret_.clear();
            return Stop{Outcome::failed, "credential '" + credential_->name + "' unavailable: " +
                                             (lease_why.empty() ? "empty" : lease_why)};
        }
        forms_.clear();
        forms_.emplace_back(secret_.data(), secret_.size());
        forms_.push_back(base64_secret(secret_.data(), secret_.size()));
        const std::size_t jn = json_escaped_size(secret_.data(), secret_.size());
        if (jn != secret_.size()) {
            vault::SecretBytes json(jn);
            json_escape_into(json.data(), secret_.data(), secret_.size());
            forms_.push_back(std::move(json));
        }
        step("lease", Phase::leased);
    }
    return std::nullopt;
}

std::optional<Stop> Connection::send(const std::uint8_t* data, std::size_t size, bool last) {
    std::size_t off = 0;
    while (off < size) {
        if (auto late = stopped()) return late;
        IoResult r = stream_->write(data + off, size - off, deadline_, cancel_);
        scrub(r.error);
        if (auto late = stopped()) return late;
        if (r.io != Io::ok || r.bytes == 0) {
            const Outcome o = r.io == Io::timed_out ? Outcome::timed_out
                              : r.io == Io::cancelled ? Outcome::cancelled
                                                      : Outcome::failed;
            return Stop{o, "sending failed: " + (r.error.empty() ? std::string("no progress") : r.error)};
        }
        off += std::min(r.bytes, size - off);
        state_.sent_any = true;
        state_.sent_all = last && off == size;
        step("send", state_.sent_all ? Phase::reading : Phase::sending);
    }
    return std::nullopt;
}

std::optional<Stop> Connection::read(std::uint8_t* out, std::size_t capacity, IoResult& result) {
    if (auto late = stopped()) return late;
    result = stream_->read(out, capacity, deadline_, cancel_);
    scrub(result.error);
    if (auto late = stopped()) return late;
    if (result.io == Io::ok && result.bytes == 0) return Stop{Outcome::failed, "reading failed: no progress"};
    if (result.io == Io::ok || result.io == Io::closed) {
        result.bytes = std::min(result.bytes, capacity);
        return std::nullopt;
    }
    const Outcome o = result.io == Io::timed_out ? Outcome::timed_out
                      : result.io == Io::cancelled ? Outcome::cancelled
                                                   : Outcome::failed;
    return Stop{o, "reading failed: " + (result.error.empty() ? std::string("failed") : result.error)};
}

void Connection::kept(std::size_t bytes) {
    state_.received = bytes;
    step("read", Phase::reading);
}

void wipe_all(std::string& s) {
    s.resize(s.capacity());
    if (!s.empty()) vault::wipe_memory(&s[0], s.size());
    s.clear();
}

// Every occurrence is wiped where it lies before the text is rebuilt, so the buffer the text gives up holds none.
void Connection::scrub(std::string& text) const {
    if (!credential_ || forms_.empty()) return;
    std::vector<std::pair<std::size_t, std::size_t>> hits;  // [begin, end)
    for (const auto& form : forms_) {
        if (form.empty()) continue;
        const std::string_view needle = form.view_utf8();
        for (std::size_t at = 0; (at = std::string_view(text).find(needle, at)) != std::string_view::npos; ++at) {
            hits.emplace_back(at, at + needle.size());
        }
    }
    if (hits.empty()) return;
    std::sort(hits.begin(), hits.end());
    std::vector<std::pair<std::size_t, std::size_t>> merged;
    for (const auto& h : hits) {
        if (!merged.empty() && h.first <= merged.back().second) {
            merged.back().second = std::max(merged.back().second, h.second);
        } else {
            merged.push_back(h);
        }
    }
    for (const auto& m : merged) vault::wipe_memory(&text[m.first], m.second - m.first);
    const std::string label = "<" + credential_->name + ">";
    std::string out;
    out.reserve(text.size() + merged.size() * label.size());
    std::size_t from = 0;
    for (const auto& m : merged) {
        out.append(text, from, m.first - from);
        out += label;
        from = m.second;
    }
    out.append(text, from, std::string::npos);
    text.swap(out);
    wipe_all(out);
}

void Connection::wipe() {
    secret_.clear();
    forms_.clear();
    stream_.reset();
}

void Connection::finish(Outcome outcome, std::string& error, std::vector<std::string*> texts) {
    scrub(error);
    for (std::string* t : texts) {
        if (t != nullptr) scrub(*t);
    }
    wipe();
    state_.outcome = outcome;
    state_.error = error;
    step("finish", Phase::done);
}

}  // namespace nexus::app::outbound
