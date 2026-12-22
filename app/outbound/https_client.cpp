// nexus application: the outbound HTTPS client (outbound.h). Its steps are OutboundCall.tla's actions.
#include "app/outbound/outbound.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "app/broker/policy.h"

namespace nexus::app::outbound {
namespace {

bool is_tchar(unsigned char c) {
    if (std::isalnum(c)) return true;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*': case '+': case '-': case '.':
        case '^': case '_': case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool is_token(std::string_view s) {
    if (s.empty()) return false;
    for (const unsigned char c : s) if (!is_tchar(c)) return false;
    return true;
}

// A header value: no CR, LF or NUL, and no control but tab.
bool is_header_value(std::string_view s) {
    for (const unsigned char c : s) {
        if ((c < 0x20u && c != '\t') || c == 0x7Fu) return false;
    }
    return true;
}

bool ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

struct Target {
    std::string host;       // as dialled (no brackets)
    std::string host_header;
    std::uint16_t port = 443;
    std::string path;       // origin-form: /path?query
};

bool parse_url(std::string_view url, Target& t, std::string& why) {
    constexpr std::string_view kScheme = "https://";
    if (url.substr(0, kScheme.size()) != kScheme) {
        why = "PQ-TLS refused: an outbound call must use https://";
        return false;
    }
    std::string_view rest = url.substr(kScheme.size());
    const std::size_t end = rest.find_first_of("/?#");
    std::string_view authority = rest.substr(0, end);
    std::string_view tail = end == std::string_view::npos ? std::string_view() : rest.substr(end);
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        why = "invalid https URL: no host, or user information in it";
        return false;
    }
    std::string_view host = authority, port_text;
    bool bracketed = false;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) { why = "invalid https URL: unclosed [ in host"; return false; }
        host = authority.substr(1, close - 1);
        bracketed = true;
        const std::string_view after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') { why = "invalid https URL: junk after ]"; return false; }
            port_text = after.substr(1);
        }
        for (const unsigned char c : host) {
            if (!std::isxdigit(c) && c != ':' && c != '.') { why = "invalid https URL: bad IPv6 host"; return false; }
        }
    } else {
        const std::size_t colon = authority.find(':');
        if (colon != std::string_view::npos) {
            host = authority.substr(0, colon);
            port_text = authority.substr(colon + 1);
        }
        for (const unsigned char c : host) {
            if (!std::isalnum(c) && c != '-' && c != '.') { why = "invalid https URL: bad host"; return false; }
        }
    }
    if (host.empty()) { why = "invalid https URL: no host"; return false; }
    t.port = 443;
    if (!port_text.empty() || (authority.back() == ':')) {
        if (port_text.empty() || port_text.size() > 5) { why = "invalid https URL: bad port"; return false; }
        unsigned value = 0;
        for (const char c : port_text) {
            if (c < '0' || c > '9') { why = "invalid https URL: bad port"; return false; }
            value = value * 10u + static_cast<unsigned>(c - '0');
        }
        if (value == 0 || value > 65535u) { why = "invalid https URL: port out of range"; return false; }
        t.port = static_cast<std::uint16_t>(value);
    }
    if (!tail.empty() && tail.front() == '#') tail = std::string_view();
    if (tail.find('#') != std::string_view::npos) tail = tail.substr(0, tail.find('#'));
    for (const unsigned char c : tail) {
        if (c <= 0x20u || c >= 0x7Fu) { why = "invalid https URL: a space or control in its path"; return false; }
    }
    t.host = std::string(host);
    t.host_header = bracketed ? "[" + t.host + "]" : t.host;
    if (t.port != 443) t.host_header += ":" + std::to_string(t.port);
    if (tail.empty()) t.path = "/";
    else if (tail.front() == '?') t.path = "/" + std::string(tail);
    else t.path = std::string(tail);
    return true;
}

// JSON string escaping of a secret, without a copy outside the buffer it is written to.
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

// Forms of a secret the scrub replaces: itself, its base64 (Basic and SASL PLAIN carry it so), its JSON escaping.
// Each is built in a wiped buffer.
void secret_forms(const vault::SecretBytes& secret, std::vector<vault::SecretBytes>& forms) {
    forms.clear();
    forms.emplace_back(secret.data(), secret.size());
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const std::size_t n = secret.size();
    vault::SecretBytes b64(((n + 2) / 3) * 4);
    const std::uint8_t* s = secret.data();
    std::size_t o = 0;
    for (std::size_t i = 0; i < n; i += 3) {
        const std::uint32_t v = (std::uint32_t(s[i]) << 16) | (i + 1 < n ? std::uint32_t(s[i + 1]) << 8 : 0u) |
                                (i + 2 < n ? std::uint32_t(s[i + 2]) : 0u);
        b64.data()[o++] = static_cast<std::uint8_t>(kB64[(v >> 18) & 63u]);
        b64.data()[o++] = static_cast<std::uint8_t>(kB64[(v >> 12) & 63u]);
        b64.data()[o++] = static_cast<std::uint8_t>(i + 1 < n ? kB64[(v >> 6) & 63u] : '=');
        b64.data()[o++] = static_cast<std::uint8_t>(i + 2 < n ? kB64[v & 63u] : '=');
    }
    forms.push_back(std::move(b64));
    const std::size_t jn = json_escaped_size(s, n);
    if (jn != n) {
        vault::SecretBytes json(jn);
        json_escape_into(json.data(), s, n);
        forms.push_back(std::move(json));
    }
}

// Wipes all a string ever held in its present buffer (its whole capacity), then empties it.
void wipe_all(std::string& s) {
    s.resize(s.capacity());
    if (!s.empty()) vault::wipe_memory(&s[0], s.size());
    s.clear();
}

// Replaces every form of the secret in `text` with <name>. Every occurrence is wiped where it lies before the text is
// rebuilt, so the buffer the text gives up holds none of them.
void scrub(std::string& text, const std::vector<vault::SecretBytes>& forms, std::string_view name) {
    std::vector<std::pair<std::size_t, std::size_t>> hits;  // [begin, end)
    for (const auto& form : forms) {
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
        if (!merged.empty() && h.first <= merged.back().second) merged.back().second = std::max(merged.back().second, h.second);
        else merged.push_back(h);
    }
    for (const auto& m : merged) vault::wipe_memory(&text[m.first], m.second - m.first);
    const std::string label = "<" + std::string(name) + ">";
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

bool is_controlled_header(std::string_view name) {
    return ieq(name, "host") || ieq(name, "content-length") || ieq(name, "transfer-encoding") ||
           ieq(name, "connection") || ieq(name, "accept-encoding");
}

// Decodes a chunked body as it arrives, keeping at most `cap` decoded bytes in `out`. The framing is bounded by
// kMaxHeadBytes per size line and trailer.
class ChunkedDecoder {
public:
    enum class Feed { more, done, bad };

    ChunkedDecoder() = default;
    ChunkedDecoder(const ChunkedDecoder&) = delete;
    ChunkedDecoder& operator=(const ChunkedDecoder&) = delete;
    // A trailer line may carry what the server echoed: its buffer never grows (reserved once) and is wiped.
    ~ChunkedDecoder() { wipe_all(line_); }

    Feed feed(std::string_view in, std::string& out, std::size_t cap, std::size_t& decoded_total) {
        for (std::size_t i = 0; i < in.size();) {
            switch (state_) {
                case State::size_line: {
                    const char c = in[i++];
                    if (c == '\n') {
                        if (!parse_size()) return Feed::bad;
                        line_.clear();
                        state_ = remaining_ == 0 ? State::trailer : State::data;
                    } else {
                        if (line_.capacity() < kMaxHeadBytes + 1) line_.reserve(kMaxHeadBytes + 1);
                        line_.push_back(c);
                        if (line_.size() > 1024) return Feed::bad;
                    }
                    break;
                }
                case State::data: {
                    const std::size_t take = static_cast<std::size_t>(
                        std::min<std::uint64_t>(remaining_, static_cast<std::uint64_t>(in.size() - i)));
                    keep(in.substr(i, take), out, cap, decoded_total);
                    i += take;
                    remaining_ -= take;
                    if (remaining_ == 0) state_ = State::data_end;
                    break;
                }
                case State::data_end: {
                    const char c = in[i++];
                    if (c == '\r') break;
                    if (c != '\n') return Feed::bad;
                    state_ = State::size_line;
                    break;
                }
                case State::trailer: {
                    const char c = in[i++];
                    if (c == '\n') {
                        const bool empty = line_.empty() || line_ == "\r";
                        vault::wipe_memory(line_.data(), line_.size());
                        line_.clear();
                        if (empty) { state_ = State::finished; return Feed::done; }
                    } else {
                        if (line_.capacity() < kMaxHeadBytes + 1) line_.reserve(kMaxHeadBytes + 1);
                        line_.push_back(c);
                        if (line_.size() > kMaxHeadBytes) return Feed::bad;
                    }
                    break;
                }
                case State::finished:
                    return Feed::done;
            }
        }
        return state_ == State::finished ? Feed::done : Feed::more;
    }

private:
    enum class State : std::uint8_t { size_line, data, data_end, trailer, finished };

    static void keep(std::string_view part, std::string& out, std::size_t cap, std::size_t& decoded_total) {
        decoded_total += part.size();
        const std::size_t room = cap > out.size() ? cap - out.size() : 0;
        out.append(part.data(), std::min(room, part.size()));
    }

    bool parse_size() {
        std::string_view s(line_);
        if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
        const std::size_t semi = s.find(';');
        if (semi != std::string_view::npos) s = s.substr(0, semi);
        s = trim(s);
        if (s.empty() || s.size() > 15) return false;
        std::uint64_t v = 0;
        for (const char c : s) {
            const int d = (c >= '0' && c <= '9') ? c - '0'
                        : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                        : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            v = v * 16u + static_cast<std::uint64_t>(d);
        }
        remaining_ = v;
        return true;
    }

    State state_ = State::size_line;
    std::string line_;
    std::uint64_t remaining_ = 0;
};

// One call's run: the steps, each reported to the observer as the model's action.
class Run {
public:
    Run(TlsBackend& backend, SecretSource* secrets, const ClockMsFn& clock, const HttpsClient::Observer& observer,
        const HttpsCall& call, const std::atomic<bool>& cancel)
        : backend_(backend), secrets_(secrets), clock_(clock), observer_(observer), call_(call), cancel_(cancel) {
        state_.bound = call.max_response_bytes;
    }

    ~Run() { wipe(); }

    HttpsAnswer go() {
        std::string why;
        Target target;
        if (!check_request(target, why)) return finish(Outcome::refused, why);
        deadline_ = now() + call_.timeout_ms;
        step("dial", Phase::dialing);

        TlsDial dial;
        dial.host = target.host;
        dial.port = target.port;
        dial.groups = offered_groups();
        dial.ciphers = offered_ciphers();
        dial.deadline_ms = deadline_;
        dial.cancel = &cancel_;
        stream_ = backend_.connect(dial, why);
        if (const auto late = stopped()) return finish(*late, stop_words(*late));
        if (!stream_) return finish(Outcome::failed, "connect to " + target.host_header + " failed: " + why);

        answer_.tls = stream_->negotiated();
        state_.handshook = true;
        std::string pq_why;
        state_.pq_ok = broker::verify_pq_tls(answer_.tls, pq_why);
        if (!state_.pq_ok) {
            step("handshake", Phase::dialing);
            return finish(Outcome::refused, pq_why + " (" + target.host_header + ")");
        }
        step("handshake", Phase::verified);

        if (call_.credential) {
            if (const auto late = stopped()) return finish(*late, stop_words(*late));
            if (!lease(why)) return finish(Outcome::failed, why);
            step("lease", Phase::leased);
        }

        if (!build_wire(target, why)) return finish(Outcome::failed, why);
        if (const auto r = send(); r) return *r;
        if (const auto r = receive(); r) return *r;
        return finish(Outcome::ok, {});
    }

private:
    std::uint64_t now() const { return clock_ ? clock_() : 0; }

    std::optional<Outcome> stopped() const {
        if (cancel_.load(std::memory_order_acquire)) return Outcome::cancelled;
        if (now() >= deadline_) return Outcome::timed_out;
        return std::nullopt;
    }

    std::string stop_words(Outcome o) const {
        if (o == Outcome::cancelled) return "cancelled";
        return "timed out after " + std::to_string(call_.timeout_ms) + " ms";
    }

    void step(const char* name, Phase phase) {
        state_.step = name;
        state_.phase = phase;
        if (observer_) observer_(state_);
    }

    bool check_request(Target& target, std::string& why) {
        if (!is_token(call_.method)) { why = "invalid HTTP method"; return false; }
        if (call_.timeout_ms == 0) { why = "a call needs a timeout"; return false; }
        if (!parse_url(call_.url, target, why)) return false;
        for (const auto& [name, value] : call_.headers) {
            if (!is_token(name) || !is_header_value(value)) {
                why = "invalid header '" + (is_token(name) ? name : std::string("?")) + "'";
                return false;
            }
            if (is_controlled_header(name)) { why = "header '" + name + "' is the client's own"; return false; }
        }
        if (call_.credential) {
            const Credential& c = *call_.credential;
            if (secrets_ == nullptr) { why = "no secret source for credential '" + c.name + "'"; return false; }
            if (c.seat.empty() || c.name.empty()) { why = "a credential needs a seat and a name"; return false; }
            if (c.into == Credential::Into::header) {
                if (!is_token(c.header) || !is_header_value(c.prefix) || is_controlled_header(c.header)) {
                    why = "invalid credential header";
                    return false;
                }
            } else {
                const std::size_t first = c.body_marker.empty() ? std::string::npos : call_.body.find(c.body_marker);
                if (first == std::string::npos ||
                    call_.body.find(c.body_marker, first + c.body_marker.size()) != std::string::npos) {
                    why = "the credential's marker is not in the body exactly once";
                    return false;
                }
            }
        }
        return true;
    }

    bool lease(std::string& why) {
        const Credential& c = *call_.credential;
        std::string lease_why;
        if (!secrets_->lease(c.seat, c.name, secret_, lease_why) || secret_.empty()) {
            secret_.clear();
            why = "credential '" + c.name + "' unavailable: " + (lease_why.empty() ? "empty" : lease_why);
            return false;
        }
        state_.secret_held = true;
        secret_forms(secret_, forms_);
        if (c.into == Credential::Into::header) {
            for (std::size_t i = 0; i < secret_.size(); ++i) {
                const std::uint8_t b = secret_.data()[i];
                if (b < 0x20u || b == 0x7Fu) {
                    why = "credential '" + c.name + "' holds a character a header cannot carry";
                    return false;
                }
            }
        }
        return true;
    }

    // The request, credential and all, in one buffer sized once and wiped when the call ends.
    bool build_wire(const Target& target, std::string& why) {
        const Credential* cred = call_.credential ? &*call_.credential : nullptr;
        const bool in_body = cred != nullptr && cred->into == Credential::Into::json_body;
        const std::size_t marker_at = in_body ? call_.body.find(cred->body_marker) : std::string::npos;
        const std::size_t body_size =
            in_body ? call_.body.size() - cred->body_marker.size() + json_escaped_size(secret_.data(), secret_.size())
                    : call_.body.size();
        const bool has_body = body_size > 0 || call_.method == "POST" || call_.method == "PUT" ||
                              call_.method == "PATCH";

        std::string head = call_.method + " " + target.path + " HTTP/1.1\r\nHost: " + target.host_header + "\r\n";
        bool has_agent = false;
        for (const auto& header : call_.headers) has_agent = has_agent || ieq(header.first, "user-agent");
        if (!has_agent) head += "User-Agent: nexus\r\n";
        head += "Accept-Encoding: identity\r\nConnection: close\r\n";
        if (has_body) head += "Content-Length: " + std::to_string(body_size) + "\r\n";
        for (const auto& header : call_.headers) head += header.first + ": " + header.second + "\r\n";
        std::string cred_head;
        if (cred != nullptr && !in_body) cred_head = cred->header + ": " + cred->prefix;

        const std::size_t total = head.size() +
                                  (cred != nullptr && !in_body ? cred_head.size() + secret_.size() + 2 : 0) + 2 +
                                  body_size;
        if (total > (std::size_t(1) << 30)) { why = "request too large"; return false; }
        wire_ = vault::SecretBytes(total);
        std::uint8_t* at = wire_.data();
        auto put = [&](std::string_view s) { std::memcpy(at, s.data(), s.size()); at += s.size(); };
        put(head);
        if (cred != nullptr && !in_body) {
            put(cred_head);
            std::memcpy(at, secret_.data(), secret_.size());
            at += secret_.size();
            put("\r\n");
        }
        put("\r\n");
        if (in_body) {
            put(std::string_view(call_.body).substr(0, marker_at));
            at = json_escape_into(at, secret_.data(), secret_.size());
            put(std::string_view(call_.body).substr(marker_at + cred->body_marker.size()));
        } else {
            put(call_.body);
        }
        return static_cast<std::size_t>(at - wire_.data()) == total;
    }

    std::optional<HttpsAnswer> send() {
        std::size_t off = 0;
        while (off < wire_.size()) {
            if (const auto late = stopped()) return finish(*late, stop_words(*late));
            IoResult r = stream_->write(wire_.data() + off, wire_.size() - off, deadline_, cancel_);
            scrub_now(r.error);
            if (const auto late = stopped()) return finish(*late, stop_words(*late));
            if (r.io != Io::ok || r.bytes == 0) return finish(io_outcome(r.io), "sending failed: " + io_words(r));
            off += std::min(r.bytes, wire_.size() - off);
            state_.sent_any = true;
            state_.sent_all = off == wire_.size();
            step("send", state_.sent_all ? Phase::reading : Phase::sending);
        }
        wire_.clear();
        return std::nullopt;
    }

    static Outcome io_outcome(Io io) {
        switch (io) {
            case Io::timed_out: return Outcome::timed_out;
            case Io::cancelled: return Outcome::cancelled;
            case Io::ok:
            case Io::closed:
            case Io::failed: return Outcome::failed;
        }
        return Outcome::failed;
    }

    static std::string io_words(const IoResult& r) {
        if (!r.error.empty()) return r.error;
        switch (r.io) {
            case Io::ok: return "no progress";
            case Io::closed: return "the peer closed the connection";
            case Io::timed_out: return "timed out";
            case Io::cancelled: return "cancelled";
            case Io::failed: return "failed";
        }
        return "failed";
    }

    // Parses the head in head_; true when complete (or bad, with why set).
    enum class Head { more, done, bad };
    Head parse_head(std::string& why, std::size_t& body_from) {
        for (;;) {
            const std::size_t end = head_.find("\r\n\r\n", head_scan_);
            if (end == std::string::npos) {
                head_scan_ = head_.size() > 3 ? head_.size() - 3 : 0;
                if (head_.size() > kMaxHeadBytes) { why = "response head larger than " + std::to_string(kMaxHeadBytes) + " bytes"; return Head::bad; }
                return Head::more;
            }
            if (end + 4 > kMaxHeadBytes) { why = "response head larger than " + std::to_string(kMaxHeadBytes) + " bytes"; return Head::bad; }
            const std::string_view head(head_.data(), end);
            const std::size_t line_end = head.find("\r\n");
            const std::string_view status_line = head.substr(0, line_end);
            if (status_line.size() < 12 || status_line.substr(0, 7) != "HTTP/1." || status_line[8] != ' ' ||
                !std::isdigit(static_cast<unsigned char>(status_line[9])) ||
                !std::isdigit(static_cast<unsigned char>(status_line[10])) ||
                !std::isdigit(static_cast<unsigned char>(status_line[11]))) {
                why = "malformed status line";
                return Head::bad;
            }
            const int status = (status_line[9] - '0') * 100 + (status_line[10] - '0') * 10 + (status_line[11] - '0');
            if (status >= 100 && status < 200) {  // an interim answer: the real one follows
                head_.erase(0, end + 4);
                head_scan_ = 0;
                continue;
            }
            answer_.status = status;
            answer_.headers.clear();
            std::size_t pos = line_end == std::string_view::npos ? head.size() : line_end + 2;
            while (pos < head.size()) {
                std::size_t eol = head.find("\r\n", pos);
                if (eol == std::string_view::npos) eol = head.size();
                const std::string_view line = head.substr(pos, eol - pos);
                pos = eol + 2;
                const std::size_t colon = line.find(':');
                if (colon == std::string_view::npos || colon == 0 || !is_token(line.substr(0, colon))) {
                    why = "malformed response header";
                    return Head::bad;
                }
                std::string value(trim(line.substr(colon + 1)));
                scrub_now(value);
                answer_.headers.emplace_back(lower(line.substr(0, colon)), std::move(value));
            }
            body_from = end + 4;
            return Head::done;
        }
    }

    bool frame_body(std::string& why) {
        bool chunked = false;
        bool have_length = false;
        std::uint64_t length = 0;
        for (const auto& [name, value] : answer_.headers) {
            if (name == "transfer-encoding") {
                const std::string v = lower(value);
                const std::size_t comma = v.rfind(',');
                chunked = trim(comma == std::string::npos ? std::string_view(v) : std::string_view(v).substr(comma + 1)) == "chunked";
                if (!chunked) { why = "unsupported transfer-encoding '" + value + "'"; return false; }
            } else if (name == "content-length") {
                const std::string_view v = trim(value);
                std::uint64_t parsed = 0;
                if (v.empty() || v.size() > 18) { why = "malformed content-length"; return false; }
                for (const char c : v) {
                    if (c < '0' || c > '9') { why = "malformed content-length"; return false; }
                    parsed = parsed * 10u + static_cast<std::uint64_t>(c - '0');
                }
                if (have_length && parsed != length) { why = "conflicting content-length"; return false; }
                have_length = true;
                length = parsed;
            }
        }
        if (chunked && have_length) { why = "both content-length and chunked"; return false; }
        const bool empty = call_.method == "HEAD" || answer_.status == 204 || answer_.status == 304;
        framing_ = empty ? Framing::none : chunked ? Framing::chunked : have_length ? Framing::length : Framing::close;
        length_ = empty ? 0 : length;
        return true;
    }

    // Takes body bytes as they arrive; keeps at most bound + 1 (outbound.h).
    void take_body(std::string_view part, bool& complete, bool& bad) {
        const std::size_t cap = call_.max_response_bytes + 1;
        switch (framing_) {
            case Framing::none:
                complete = true;
                return;
            case Framing::length: {
                const std::uint64_t left = length_ - body_seen_;
                const std::size_t use = static_cast<std::size_t>(std::min<std::uint64_t>(left, part.size()));
                body_seen_ += use;
                const std::size_t room = cap > answer_.body.size() ? cap - answer_.body.size() : 0;
                answer_.body.append(part.data(), std::min(room, use));
                complete = body_seen_ == length_;
                return;
            }
            case Framing::chunked: {
                std::size_t total = static_cast<std::size_t>(body_seen_);
                const auto f = chunked_.feed(part, answer_.body, cap, total);
                body_seen_ = total;
                complete = f == ChunkedDecoder::Feed::done;
                bad = f == ChunkedDecoder::Feed::bad;
                return;
            }
            case Framing::close: {
                body_seen_ += part.size();
                const std::size_t room = cap > answer_.body.size() ? cap - answer_.body.size() : 0;
                answer_.body.append(part.data(), std::min(room, part.size()));
                return;
            }
        }
    }

    std::optional<HttpsAnswer> receive() {
        std::string why;
        bool head_done = false, complete = false;
        // What the server sends may echo the credential: the read buffer is wiped, and the head and the body are
        // reserved once at their bounds so that they never move (a move would free a copy unwiped).
        vault::SecretBytes buf(16384);
        head_.reserve(kMaxHeadBytes + buf.size());
        for (;;) {
            if (const auto late = stopped()) return finish(*late, stop_words(*late));
            // Before the head is in, room for the rest of the head; after, for the rest of the bound.
            std::size_t want = buf.size();
            if (head_done && framing_ != Framing::chunked) {
                const std::size_t cap = call_.max_response_bytes + 1;
                want = std::min(want, cap > answer_.body.size() ? cap - answer_.body.size() : std::size_t(1));
            }
            IoResult r = stream_->read(buf.data(), want, deadline_, cancel_);
            scrub_now(r.error);
            if (const auto late = stopped()) return finish(*late, stop_words(*late));
            if (r.io == Io::closed) {
                if (!head_done) return finish(Outcome::failed, "the peer closed before a complete response head");
                if (framing_ == Framing::close) complete = true;
                if (!complete) return finish(Outcome::failed, "the response ended early (truncated)");
                if (answer_.body.size() > call_.max_response_bytes) return too_large();
                return std::nullopt;
            }
            if (r.io != Io::ok || r.bytes == 0) return finish(io_outcome(r.io), "reading failed: " + io_words(r));
            const std::string_view got(reinterpret_cast<const char*>(buf.data()), std::min(r.bytes, want));
            bool bad = false;
            if (!head_done) {
                head_.append(got.data(), got.size());
                std::size_t body_from = 0;
                const Head h = parse_head(why, body_from);
                if (h == Head::bad) return finish(Outcome::failed, why);
                if (h == Head::done) {
                    head_done = true;
                    if (!frame_body(why)) return finish(Outcome::failed, why);
                    answer_.body.reserve(call_.max_response_bytes + 1);
                    take_body(std::string_view(head_).substr(body_from), complete, bad);
                    wipe_all(head_);
                    if (framing_ == Framing::length && length_ > call_.max_response_bytes) {
                        state_.received = answer_.body.size();
                        step("read", Phase::reading);
                        return too_large();
                    }
                }
            } else {
                take_body(got, complete, bad);
            }
            if (bad) return finish(Outcome::failed, "malformed chunked body");
            state_.received = answer_.body.size();
            step("read", Phase::reading);
            if (answer_.body.size() > call_.max_response_bytes) return too_large();
            if (complete) return std::nullopt;
        }
    }

    // Scrubs the leased credential from a text as soon as it arrives, before anything copies it.
    void scrub_now(std::string& text) const {
        if (call_.credential && !forms_.empty()) scrub(text, forms_, call_.credential->name);
    }

    HttpsAnswer too_large() {
        return finish(Outcome::too_large,
                      "response larger than " + std::to_string(call_.max_response_bytes) + " bytes");
    }

    void wipe() {
        wire_.clear();
        secret_.clear();
        forms_.clear();
        wipe_all(head_);
        state_.secret_held = false;
        stream_.reset();
    }

    HttpsAnswer finish(Outcome outcome, std::string why) {
        answer_.outcome = outcome;
        if (outcome == Outcome::ok) {
            answer_.error.clear();
        } else {
            answer_.error = std::move(why);
            wipe_all(answer_.body);  // a call that is not ok has no answer to read
        }
        if (call_.credential) {
            scrub(answer_.error, forms_, call_.credential->name);
            scrub(answer_.body, forms_, call_.credential->name);
            for (auto& header : answer_.headers) scrub(header.second, forms_, call_.credential->name);
        }
        wipe();
        state_.outcome = outcome;
        state_.error = answer_.error;
        step("finish", Phase::done);
        return std::move(answer_);
    }

    enum class Framing : std::uint8_t { none, length, chunked, close };

    TlsBackend& backend_;
    SecretSource* secrets_;
    const ClockMsFn& clock_;
    const HttpsClient::Observer& observer_;
    const HttpsCall& call_;
    const std::atomic<bool>& cancel_;
    std::uint64_t deadline_ = 0;
    std::unique_ptr<TlsStream> stream_;
    vault::SecretBytes secret_;
    std::vector<vault::SecretBytes> forms_;
    vault::SecretBytes wire_;
    std::string head_;
    std::size_t head_scan_ = 0;
    Framing framing_ = Framing::close;
    std::uint64_t length_ = 0;
    std::uint64_t body_seen_ = 0;
    ChunkedDecoder chunked_;
    HttpsAnswer answer_;
    CallState state_;
};

}  // namespace

const char* outcome_name(Outcome outcome) noexcept {
    switch (outcome) {
        case Outcome::ok: return "ok";
        case Outcome::refused: return "refused";
        case Outcome::failed: return "failed";
        case Outcome::timed_out: return "timed_out";
        case Outcome::cancelled: return "cancelled";
        case Outcome::too_large: return "too_large";
    }
    return "failed";
}

const char* phase_name(Phase phase) noexcept {
    switch (phase) {
        case Phase::idle: return "idle";
        case Phase::dialing: return "dialing";
        case Phase::verified: return "verified";
        case Phase::leased: return "leased";
        case Phase::sending: return "sending";
        case Phase::reading: return "reading";
        case Phase::done: return "done";
    }
    return "done";
}

HttpsClient::HttpsClient(TlsBackend& backend, SecretSource* secrets, ClockMsFn clock)
    : backend_(backend), secrets_(secrets), clock_(std::move(clock)) {}

HttpsAnswer HttpsClient::call(const HttpsCall& call, const std::atomic<bool>& cancel) {
    Run run(backend_, secrets_, clock_, observer_, call, cancel);
    return run.go();
}

ProbeResult HttpsClient::probe(const std::string& host, std::uint16_t port, std::uint64_t timeout_ms,
                               const std::atomic<bool>& cancel) {
    ProbeResult out;
    Target target;
    std::string why;
    if (port == 0 || !parse_url("https://" + (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" +
                                    std::to_string(port) + "/",
                                target, why)) {
        out.error = why.empty() ? "invalid host or port" : why;
        return out;
    }
    if (timeout_ms == 0) {
        out.error = "a probe needs a timeout";
        return out;
    }
    const std::uint64_t start = clock_ ? clock_() : 0;
    TlsDial dial;
    dial.host = target.host;
    dial.port = target.port;
    dial.groups = offered_groups();
    dial.ciphers = offered_ciphers();
    dial.deadline_ms = start + timeout_ms;
    dial.cancel = &cancel;
    std::unique_ptr<TlsStream> stream = backend_.connect(dial, why);
    if (cancel.load(std::memory_order_acquire)) {
        out.error = "cancelled";
        return out;
    }
    if ((clock_ ? clock_() : 0) >= dial.deadline_ms) {
        out.error = "timed out after " + std::to_string(timeout_ms) + " ms";
        return out;
    }
    if (!stream) {
        out.error = "connect to " + target.host_header + " failed: " + why;
        return out;
    }
    out.tls = stream->negotiated();
    if (!broker::verify_pq_tls(out.tls, why)) out.error = why + " (" + target.host_header + ")";
    return out;
}

}  // namespace nexus::app::outbound
