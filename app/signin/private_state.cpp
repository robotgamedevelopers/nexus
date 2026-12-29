#include "private_state.h"

#include <algorithm>
#include <utility>

namespace nexus::app::signin {

namespace {

constexpr std::uint8_t kStateFormat = 1;
constexpr std::uint8_t kActionFormat = 2;

void wipe_bytes(std::vector<std::uint8_t>& b) {
    b.resize(b.capacity());
    volatile std::uint8_t* p = b.data();
    for (std::size_t i = 0; i < b.size(); ++i) p[i] = 0;
    b.clear();
}

class In {
public:
    In(const std::uint8_t* data, std::size_t size) : p_(data), left_(size) {}
    bool ok() const { return ok_; }
    bool done() const { return ok_ && left_ == 0; }
    std::uint8_t u8() {
        if (left_ < 1) { ok_ = false; return 0; }
        const std::uint8_t v = *p_;
        ++p_;
        --left_;
        return v;
    }
    std::uint32_t u32() { return static_cast<std::uint32_t>(number(4)); }
    std::uint64_t u64() { return number(8); }
    // A view into the input, never a copy: what is made of it is the caller's (a name, or a SecretValue).
    std::string_view text(std::size_t most) {
        const std::uint32_t n = u32();
        if (!ok_ || n > most || n > left_) { ok_ = false; return {}; }
        const std::string_view out(reinterpret_cast<const char*>(p_), n);
        p_ += n;
        left_ -= n;
        return out;
    }
    bool flag() {
        const std::uint8_t v = u8();
        if (v > 1) ok_ = false;
        return v == 1;
    }
    // A list's length: refused when it could not fit in what is left, so a length alone allocates nothing.
    std::uint32_t count(std::size_t least_each) {
        const std::uint32_t n = u32();
        if (!ok_ || n > left_ / least_each) { ok_ = false; return 0; }
        return n;
    }

private:
    std::uint64_t number(std::size_t n) {
        if (left_ < n) { ok_ = false; return 0; }
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < n; ++i) v |= static_cast<std::uint64_t>(p_[i]) << (8 * i);
        p_ += n;
        left_ -= n;
        return v;
    }
    const std::uint8_t* p_;
    std::size_t left_;
    bool ok_ = true;
};

constexpr std::size_t kRequestLeast = 8 + 4 + 4 + 8 + 4 + 4 + 4;
constexpr std::size_t kOfferLeast = 8 + 4 * 5 + 2 + 4;

std::size_t state_size(const PrivateState& s) {
    std::size_t n = 1 + 4 + s.self.size() + 4 + 4;
    for (const SecretRequest& r : s.requests) {
        n += kRequestLeast + r.account.size() + r.what.size() + r.askerName.size() + r.why.size() +
             r.own.size();
    }
    for (const SignInOffer& o : s.offers) {
        n += kOfferLeast + o.account.size() + o.provider.size() + o.opener.size() + o.host.size() + o.url.size() +
             o.pasteUrl.size();
    }
    return n;
}

}  // namespace

PrivateBytes& PrivateBytes::operator=(PrivateBytes&& other) noexcept {
    if (this != &other) {
        wipe();
        bytes_ = std::move(other.bytes_);
        other.bytes_.clear();
    }
    return *this;
}

bool PrivateBytes::put(const void* data, std::size_t size) {
    if (size > bytes_.capacity() - bytes_.size()) return false;
    const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
    bytes_.insert(bytes_.end(), p, p + size);
    return true;
}

bool PrivateBytes::u32(std::uint32_t v) {
    std::uint8_t b[4];
    for (std::size_t i = 0; i < sizeof b; ++i) b[i] = static_cast<std::uint8_t>(v >> (8 * i));
    return put(b, sizeof b);
}

bool PrivateBytes::u64(std::uint64_t v) {
    std::uint8_t b[8];
    for (std::size_t i = 0; i < sizeof b; ++i) b[i] = static_cast<std::uint8_t>(v >> (8 * i));
    return put(b, sizeof b);
}

bool PrivateBytes::text(std::string_view s) {
    return u32(static_cast<std::uint32_t>(s.size())) && put(s.data(), s.size());
}

void PrivateBytes::wipe() { wipe_bytes(bytes_); }

std::string describe(const PrivateAction& action) {
    const char* kind = "an action";
    switch (action.kind) {
        case PrivateActionKind::SecretAnswer: kind = "a secret's answer"; break;
        case PrivateActionKind::SecretCancel: kind = "a secret's cancel"; break;
        case PrivateActionKind::SignInClaim: kind = "a sign-in's claim"; break;
        case PrivateActionKind::SignInOpened: kind = "a sign-in's page opened"; break;
        case PrivateActionKind::SignInCallback: kind = "a sign-in's callback"; break;
        case PrivateActionKind::SignInCancel: kind = "a sign-in's cancel"; break;
        case PrivateActionKind::SignInCode: kind = "a sign-in's code"; break;
        case PrivateActionKind::VaultNames: kind = "a vault's names"; break;
        case PrivateActionKind::VaultShow: kind = "a vault's entry shown"; break;
        case PrivateActionKind::VaultSet: kind = "a vault's entry set"; break;
    }
    return std::string(kind) + " (" + std::to_string(action.num) + ") for request " + std::to_string(action.request);
}

PrivateBytes encode_state(const PrivateState& state) {
    PrivateBytes out(state_size(state));
    out.u8(kStateFormat);
    out.text(state.self);
    out.u32(static_cast<std::uint32_t>(state.requests.size()));
    for (const SecretRequest& r : state.requests) {
        out.u64(r.id);
        out.text(r.account);
        out.text(r.what);
        out.u64(r.asker);
        out.text(r.askerName);
        out.text(r.why);
        out.text(r.own);
    }
    out.u32(static_cast<std::uint32_t>(state.offers.size()));
    for (const SignInOffer& o : state.offers) {
        out.u64(o.id);
        out.text(o.account);
        out.text(o.provider);
        out.text(o.opener);
        out.text(o.host);
        out.text(o.url.bytes());
        out.u8(o.codeWanted ? 1 : 0);
        out.u8(o.cancelSupported ? 1 : 0);
        out.text(o.pasteUrl.bytes());
    }
    return out;
}

bool decode_state(const std::uint8_t* data, std::size_t size, PrivateState& out) {
    out = PrivateState{};
    PrivateState s;
    In in(data, size);
    if (size > kPrivateStateBytes || in.u8() != kStateFormat) return false;
    s.self = std::string(in.text(kSignInTokenBytes));
    const std::uint32_t requests = in.count(kRequestLeast);
    s.requests.reserve(requests);
    for (std::uint32_t i = 0; in.ok() && i < requests; ++i) {
        SecretRequest r;
        r.id = in.u64();
        r.account = std::string(in.text(kPrivateNameBytes));
        r.what = std::string(in.text(kPrivateNameBytes));
        r.asker = in.u64();
        r.askerName = std::string(in.text(kPrivateNameBytes));
        r.why = std::string(in.text(4 * kPrivateNameBytes));
        r.own = std::string(in.text(kPrivateNameBytes));
        s.requests.push_back(std::move(r));
    }
    const std::uint32_t offers = in.count(kOfferLeast);
    s.offers.reserve(offers);
    for (std::uint32_t i = 0; in.ok() && i < offers; ++i) {
        SignInOffer o;
        o.id = in.u64();
        o.account = std::string(in.text(kPrivateNameBytes));
        o.provider = std::string(in.text(kPrivateNameBytes));
        o.opener = std::string(in.text(kSignInTokenBytes));
        o.host = std::string(in.text(kPrivateNameBytes));
        o.url = SecretValue(in.text(kSignInUrlBytes));
        o.codeWanted = in.flag();
        o.cancelSupported = in.flag();
        o.pasteUrl = SecretValue(in.text(kSignInUrlBytes));
        s.offers.push_back(std::move(o));
    }
    if (!in.done()) return false;
    out = std::move(s);
    return true;
}

PrivateBytes encode_action(const PrivateAction& a) {
    PrivateBytes out(1 + 8 + 1 + 8 + 8 + 4 + a.account.size() + 4 + a.ai.size() + 4 + a.name.size() + 2 + 4 + a.secret.size());
    out.u8(kActionFormat);
    out.u64(a.num);
    out.u8(static_cast<std::uint8_t>(a.kind));
    out.u64(a.request);
    out.u64(a.session);
    out.text(a.account);
    out.text(a.ai);
    out.text(a.name);
    out.u8(a.pastes_code ? 1 : 0);
    out.u8(a.off_machine ? 1 : 0);
    out.text(a.secret.bytes());
    return out;
}

bool decode_action(const std::uint8_t* data, std::size_t size, PrivateAction& out) {
    out = PrivateAction{};
    PrivateAction a;
    In in(data, size);
    if (size > kPrivateActionBytes || in.u8() != kActionFormat) return false;
    a.num = in.u64();
    const std::uint8_t kind = in.u8();
    if (kind < static_cast<std::uint8_t>(PrivateActionKind::SecretAnswer) ||
        kind > static_cast<std::uint8_t>(kLastPrivateActionKind)) {
        return false;
    }
    a.kind = static_cast<PrivateActionKind>(kind);
    a.request = in.u64();
    a.session = in.u64();
    a.account = std::string(in.text(kPrivateNameBytes));
    a.ai = std::string(in.text(kPrivateNameBytes));
    a.name = std::string(in.text(kPrivateNameBytes));
    a.pastes_code = in.flag();
    a.off_machine = in.flag();
    a.secret = SecretValue(in.text(kVaultValueBytes));
    if (!in.done() || a.num == 0) return false;
    out = std::move(a);
    return true;
}

}  // namespace nexus::app::signin
