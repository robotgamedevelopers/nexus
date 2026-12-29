// A Claude account's verified sign-in: its record and the endpoint's answer (claude_grant.h).
#include "app/engine/claude_grant.h"

#include "app/migration/v1_json.h"
#include "app/outbound/connection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>

namespace nexus::app::engine {
namespace {

using vault::SecretBytes;

constexpr int kMaxDepth = 32;
constexpr std::size_t kMaxToken = 32767;  // v1 token(): under 32768 characters

struct Member {
    std::string_view key;    // between its quotes, as written
    std::string_view value;  // the value's whole text
};

// Walks JSON text without copying any of it: every result is a view into the wiped buffer.
class Walker {
public:
    explicit Walker(std::string_view text) : text_(text) {}

    // The whole text is one object: its members.
    bool object(std::vector<Member>& out) {
        out.clear();
        space();
        if (!object_at(&out, 0)) return false;
        space();
        return at_ == text_.size();
    }

    // The whole text is one array: its elements' texts.
    bool array(std::vector<std::string_view>& out) {
        out.clear();
        space();
        if (!array_at(&out, 0)) return false;
        space();
        return at_ == text_.size();
    }

private:
    void space() {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r'))
            ++at_;
    }
    bool take(char c) {
        if (at_ >= text_.size() || text_[at_] != c) return false;
        ++at_;
        return true;
    }
    bool string_at() {
        if (!take('"')) return false;
        while (at_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[at_++]);
            if (c == '"') return true;
            if (c < 0x20u) return false;
            if (c != '\\') continue;
            if (at_ >= text_.size()) return false;
            const char e = text_[at_++];
            if (e == 'u') {
                for (int i = 0; i < 4; ++i, ++at_) {
                    if (at_ >= text_.size() || !std::strchr("0123456789abcdefABCDEF", text_[at_]) || text_[at_] == '\0')
                        return false;
                }
            } else if (e == '\0' || std::strchr("\"\\/bfnrt", e) == nullptr) {
                return false;
            }
        }
        return false;
    }
    bool digits() {
        const std::size_t from = at_;
        while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') ++at_;
        return at_ > from;
    }
    bool number_at() {
        (void)take('-');
        const std::size_t from = at_;
        if (!digits() || (text_[from] == '0' && at_ - from > 1)) return false;
        if (take('.') && !digits()) return false;
        if (take('e') || take('E')) {
            if (!take('+')) (void)take('-');
            if (!digits()) return false;
        }
        return true;
    }
    bool word(std::string_view w) {
        if (text_.substr(at_, w.size()) != w) return false;
        at_ += w.size();
        return true;
    }
    bool value_at(int depth) {
        if (depth > kMaxDepth || at_ >= text_.size()) return false;
        switch (text_[at_]) {
            case '"': return string_at();
            case '{': return object_at(nullptr, depth);
            case '[': return array_at(nullptr, depth);
            case 't': return word("true");
            case 'f': return word("false");
            case 'n': return word("null");
            default: return number_at();
        }
    }
    bool object_at(std::vector<Member>* out, int depth) {
        if (!take('{')) return false;
        space();
        if (take('}')) return true;
        for (;;) {
            space();
            const std::size_t key = at_;
            if (!string_at()) return false;
            const std::string_view name = text_.substr(key + 1, at_ - key - 2);
            space();
            if (!take(':')) return false;
            space();
            const std::size_t value = at_;
            if (!value_at(depth + 1)) return false;
            if (out != nullptr) out->push_back({name, text_.substr(value, at_ - value)});
            space();
            if (take('}')) return true;
            if (!take(',')) return false;
        }
    }
    bool array_at(std::vector<std::string_view>* out, int depth) {
        if (!take('[')) return false;
        space();
        if (take(']')) return true;
        for (;;) {
            space();
            const std::size_t value = at_;
            if (!value_at(depth + 1)) return false;
            if (out != nullptr) out->push_back(text_.substr(value, at_ - value));
            space();
            if (take(']')) return true;
            if (!take(',')) return false;
        }
    }

    std::string_view text_;
    std::size_t at_ = 0;
};

// The last member of that name, as JSON readers take one named twice; null when there is none.
const Member* find(const std::vector<Member>& in, std::string_view key) {
    const auto it = std::find_if(in.rbegin(), in.rend(), [&](const Member& m) { return m.key == key; });
    return it == in.rend() ? nullptr : &*it;
}

bool named_twice(const std::vector<Member>& in) {
    for (std::size_t i = 0; i < in.size(); ++i) {
        // A name with an escape in it could be another's twin: none of a record's names has one.
        if (in[i].key.find('\\') != std::string_view::npos) return true;
        for (std::size_t j = i + 1; j < in.size(); ++j) {
            if (in[i].key == in[j].key) return true;
        }
    }
    return false;
}

// v1's token(): a JSON string of 1 to 32767 printable ASCII characters, none a space.
bool token_of(std::string_view value, SecretBytes& out) {
    out.clear();
    if (value.size() < 3 || value.front() != '"') return false;
    const std::string_view body = value.substr(1, value.size() - 2);
    SecretBytes made(body.size());
    std::size_t n = 0;
    for (std::size_t i = 0; i < body.size(); ++i) {
        unsigned c = static_cast<unsigned char>(body[i]);
        if (c == '\\') {
            const char e = body[++i];
            if (e == 'u') {
                c = 0;
                for (int k = 0; k < 4; ++k) {
                    const char h = body[++i];
                    c = c * 16u + static_cast<unsigned>(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                }
            } else {
                c = static_cast<unsigned char>(e);
                if (std::strchr("bfnrt", e) != nullptr) return false;  // a control character
            }
        }
        if (c <= 32u || c >= 127u) return false;
        made.data()[n++] = static_cast<std::uint8_t>(c);
    }
    if (n == 0 || n > kMaxToken) return false;
    out = SecretBytes(made.data(), n);
    return true;
}

// A plain JSON string's text; only for members that hold no secret.
std::optional<std::string> text_of(std::string_view value) {
    if (value.size() < 2 || value.front() != '"') return std::nullopt;
    migration::JsonValue v;
    const std::string doc = "[" + std::string(value) + "]";
    if (!migration::parse_json(doc, v).ok() || !v.is_array() || v.arr.size() != 1 || !v.arr[0].is_string()) {
        return std::nullopt;
    }
    return v.arr[0].s;
}

std::optional<double> number_of(std::string_view value) {
    if (value.empty() || !(value.front() == '-' || (value.front() >= '0' && value.front() <= '9')) || value.size() > 64) {
        return std::nullopt;
    }
    const double d = std::strtod(std::string(value).c_str(), nullptr);
    if (!std::isfinite(d)) return std::nullopt;
    return d;
}

// v1's address(): 1 to 254 bytes, no space and no control character.
bool is_address(const std::string& s) {
    return !s.empty() && s.size() <= 254 && std::none_of(s.begin(), s.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return u < 33u || u == 127u;
    });
}

// Pieces of a record, put together in one wiped buffer sized once.
class Pieces {
public:
    void add(std::string_view s) { parts_.push_back(s); }
    // Text with no secret in it, kept here.
    void add_own(std::string s) {
        own_.push_back(std::move(s));
        parts_.push_back(own_.back());
    }
    void add_string(const SecretBytes& secret) {
        SecretBytes quoted(outbound::json_escaped_size(secret.data(), secret.size()) + 2);
        quoted.data()[0] = '"';
        std::uint8_t* end = outbound::json_escape_into(quoted.data() + 1, secret.data(), secret.size());
        *end = '"';
        secrets_.push_back(std::move(quoted));
        parts_.push_back(secrets_.back().view_utf8());
    }
    void member(std::string_view key) {
        parts_.push_back(first_ ? "\"" : ",\"");
        first_ = false;
        parts_.push_back(key);
        parts_.push_back("\":");
    }
    void open() {
        parts_.push_back("{");
        first_ = true;
    }
    void close() {
        parts_.push_back("}");
        first_ = false;
    }
    SecretBytes done() const {
        std::size_t total = 0;
        for (const std::string_view p : parts_) total += p.size();
        SecretBytes out(total);
        std::uint8_t* at = out.data();
        for (const std::string_view p : parts_) {
            if (!p.empty()) std::memcpy(at, p.data(), p.size());
            at += p.size();
        }
        return out;
    }

private:
    std::vector<std::string_view> parts_;
    std::deque<std::string> own_;       // a deque: its elements never move
    std::deque<SecretBytes> secrets_;
    bool first_ = true;
};

std::string whole_ms(double ms) { return std::to_string(static_cast<long long>(ms)); }

}  // namespace

std::string verified_claude_secret_name(std::string_view account) {
    return migration::canonical_vault_secret_name(account, kVerifiedClaudeFile);
}

std::string_view renewal_phase_name(RenewalPhase phase) noexcept {
    switch (phase) {
        case RenewalPhase::rest: return "rest";
        case RenewalPhase::sending: return "sending";
        case RenewalPhase::resending: return "resending";
        case RenewalPhase::revoked: return "revoked";
    }
    return "rest";
}

bool read_claude_sign_in(const SecretBytes& record, ClaudeSignIn& out, std::string& why) {
    out = ClaudeSignIn{};
    const auto refuse = [&](const char* what) {
        out = ClaudeSignIn{};
        why = what;
        return false;
    };
    if (record.empty() || record.size() > kMaxClaudeRecordBytes) return refuse("the stored sign-in is empty or too large");
    std::vector<Member> top;
    if (!Walker(record.view_utf8()).object(top) || named_twice(top)) return refuse("the stored sign-in is not one JSON record");
    const Member* version = find(top, "version");
    if (version == nullptr || version->value != "1") return refuse("the stored sign-in is of another version");
    const Member* email = find(top, "email");
    const auto address = email != nullptr ? text_of(email->value) : std::nullopt;
    if (!address || !is_address(*address)) return refuse("the stored sign-in names no email");
    const Member* credential = find(top, "credential");
    std::vector<Member> grant;
    if (credential == nullptr || !Walker(credential->value).object(grant) || named_twice(grant)) {
        return refuse("the stored sign-in holds no credential");
    }
    const Member* access = find(grant, "accessToken");
    const Member* refresh = find(grant, "refreshToken");
    if (access == nullptr || refresh == nullptr || !token_of(access->value, out.access_token) ||
        !token_of(refresh->value, out.refresh_token)) {
        return refuse("the stored sign-in holds no usable tokens");
    }
    const Member* expires = find(grant, "expiresAt");
    const auto end = expires != nullptr ? number_of(expires->value) : std::nullopt;
    if (!end || *end <= 0) return refuse("the stored sign-in says no end");
    const Member* scopes = find(grant, "scopes");
    std::vector<std::string_view> list;
    if (scopes == nullptr || !Walker(scopes->value).array(list)) return refuse("the stored sign-in names no scopes");
    for (const std::string_view s : list) {
        const auto scope = text_of(s);
        if (!scope) return refuse("the stored sign-in names no scopes");
        out.scopes.push_back(*scope);
    }
    if (std::find(out.scopes.begin(), out.scopes.end(), "user:inference") == out.scopes.end()) {
        return refuse("the stored sign-in has no scope for inference");
    }
    if (const Member* phase = find(top, "renewal"); phase != nullptr) {
        if (phase->value == "\"sending\"") out.phase = RenewalPhase::sending;
        else if (phase->value == "\"resending\"") out.phase = RenewalPhase::resending;
        else if (phase->value == "\"revoked\"") out.phase = RenewalPhase::revoked;
        else return refuse("the stored sign-in's renewal is in no state this server knows");
    }
    if (const Member* obtained = find(top, "obtainedAt"); obtained != nullptr) {
        out.obtained_at_ms = number_of(obtained->value);
    }
    out.expires_at_ms = *end;
    out.email = *address;
    out.record = record;
    return true;
}

SecretBytes claude_record_in_phase(const ClaudeSignIn& signed_in, RenewalPhase phase) {
    std::vector<Member> top;
    if (!Walker(signed_in.record.view_utf8()).object(top)) return {};
    Pieces made;
    made.open();
    for (const Member& m : top) {
        if (m.key == "renewal") continue;
        made.member(m.key);
        made.add(m.value);
    }
    if (phase != RenewalPhase::rest) {
        made.member("renewal");
        made.add_own("\"" + std::string(renewal_phase_name(phase)) + "\"");
    }
    made.close();
    return made.done();
}

SecretBytes claude_record_granted(const ClaudeSignIn& old, const SecretBytes& answer, double now_ms) {
    std::vector<Member> reply;
    if (!Walker(answer.view_utf8()).object(reply)) return {};
    SecretBytes access;
    const Member* a = find(reply, "access_token");
    const bool has_access = a != nullptr && token_of(a->value, access);
    SecretBytes refresh;
    const Member* r = find(reply, "refresh_token");
    if (r == nullptr || r->value == "null") {
        if (!has_access) return {};
        refresh = old.refresh_token;  // as the Claude CLI takes it: no new refresh token keeps the old
    } else if (!token_of(r->value, refresh)) {
        return {};
    }
    const Member* life = find(reply, "expires_in");
    const auto seconds = life != nullptr ? number_of(life->value) : std::nullopt;
    const bool whole = has_access && seconds && *seconds > 0;
    const double end = now_ms + (whole ? std::min(*seconds, kMaxLifeSeconds) * 1000.0 : kShortLifeMs);
    std::vector<std::string> scopes = old.scopes;
    if (const Member* s = find(reply, "scope"); s != nullptr) {
        if (const auto text = text_of(s->value)) {
            std::vector<std::string> said;
            for (std::size_t at = 0; at < text->size();) {
                const std::size_t stop = std::min(text->find_first_of(" \t\r\n", at), text->size());
                if (stop > at) said.push_back(text->substr(at, stop - at));
                at = stop + 1;
            }
            if (std::find(said.begin(), said.end(), "user:inference") != said.end()) scopes = std::move(said);
        }
    }

    std::vector<Member> top;
    std::vector<Member> grant;
    if (!Walker(old.record.view_utf8()).object(top)) return {};
    const Member* credential = find(top, "credential");
    if (credential == nullptr || !Walker(credential->value).object(grant)) return {};
    Pieces made;
    made.open();
    for (const Member& m : top) {
        if (m.key == "renewal" || m.key == "obtainedAt" || m.key == "credential") continue;
        made.member(m.key);
        made.add(m.value);
    }
    made.member("credential");
    made.open();
    for (const Member& m : grant) {
        static constexpr std::array<std::string_view, 4> kNew{"accessToken", "refreshToken", "expiresAt", "scopes"};
        if (std::find(kNew.begin(), kNew.end(), m.key) != kNew.end()) continue;
        made.member(m.key);
        made.add(m.value);
    }
    made.member("accessToken");
    made.add_string(has_access ? access : old.access_token);
    made.member("refreshToken");
    made.add_string(refresh);
    made.member("expiresAt");
    made.add_own(whole_ms(end));
    made.member("scopes");
    made.add("[");
    for (std::size_t i = 0; i < scopes.size(); ++i) {
        if (i > 0) made.add(",");
        made.add_string(SecretBytes(std::string_view(scopes[i])));
    }
    made.add("]");
    made.close();
    made.member("obtainedAt");
    made.add_own(whole_ms(now_ms));
    made.close();
    SecretBytes out = made.done();
    if (out.size() > kMaxClaudeRecordBytes) return {};
    return out;
}

}  // namespace nexus::app::engine
