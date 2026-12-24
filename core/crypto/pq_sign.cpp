#include "crypto/pq_sign.h"
#include "crypto/internal.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

extern "C" {
#include "api.h"
#include "fips202.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

int PQCLEAN_randombytes(std::uint8_t* output, std::size_t n);
}

namespace nexus::core::crypto {

using platform::Code;
using platform::Status;

namespace {

struct PqRngState {
    internal::PqRngMode mode = internal::PqRngMode::Disabled;
    const std::uint8_t* seed = nullptr;
    std::size_t calls = 0;
    bool active = false, faulted = false;
    internal::PqRngFault fault = internal::PqRngFault::None;
};
thread_local PqRngState g_pq_rng{};

int pq_rng_draw(std::uint8_t* output, std::size_t n) noexcept {
    if (output != nullptr && n > 0) std::memset(output, 0, n);
    ++g_pq_rng.calls;
    if (!g_pq_rng.active || g_pq_rng.faulted || g_pq_rng.calls != 1 || output == nullptr || n != kMlDsa65SeedBytes) {
        g_pq_rng.faulted = true;
        return -1;
    }
    switch (g_pq_rng.mode) {
        case internal::PqRngMode::Disabled:
            g_pq_rng.faulted = true;
            return -1;
        case internal::PqRngMode::SeededKeygen32:
            if (g_pq_rng.seed == nullptr) { g_pq_rng.faulted = true; return -1; }
            std::memcpy(output, g_pq_rng.seed, kMlDsa65SeedBytes);
            g_pq_rng.seed = nullptr;
            return 0;
        case internal::PqRngMode::DeterministicSign32:
            return 0;
    }
    g_pq_rng.faulted = true;
    return -1;
}

inline std::uint32_t load_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}
inline void store_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v >> 24); p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8); p[3] = static_cast<std::uint8_t>(v);
}
inline void store_be64(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
}
inline std::uint32_t rotr32(std::uint32_t x, unsigned n) noexcept { return (x >> n) | (x << (32 - n)); }

class Sha256State {
public: Sha256State() = default;
    Sha256State(const Sha256State&) = delete;
    Sha256State& operator=(const Sha256State&) = delete;
    // The chaining value and buffered block may come from key material (HMAC): wiped before the state goes away.
    ~Sha256State() { ::crypto_wipe(h_.data(), sizeof h_); ::crypto_wipe(buf_.data(), buf_.size()); }
    void update(const std::uint8_t* data, std::size_t len) {
        total_ += len;
        std::size_t off = 0;
        if (buf_len_ > 0) {
            const std::size_t take = std::min<std::size_t>(64 - buf_len_, len);
            std::memcpy(buf_.data() + buf_len_, data, take);
            buf_len_ += take; off += take;
            if (buf_len_ == 64) { compress(buf_.data()); buf_len_ = 0; }
        }
        while (off + 64 <= len) { compress(data + off); off += 64; }
        if (off < len) { buf_len_ = len - off; std::memcpy(buf_.data(), data + off, buf_len_); }
    }
    Bytes finish() {
        buf_[buf_len_++] = 0x80u;
        if (buf_len_ > 56) { while (buf_len_ < 64) buf_[buf_len_++] = 0; compress(buf_.data()); buf_len_ = 0; }
        while (buf_len_ < 56) buf_[buf_len_++] = 0;
        store_be64(buf_.data() + 56, total_ * 8u);
        compress(buf_.data());
        Bytes out(32);
        for (int i = 0; i < 8; ++i) store_be32(out.data() + i * 4, h_[i]);
        return out;
    }

private: void compress(const std::uint8_t* blk) noexcept {
        static constexpr std::array<std::uint32_t, 64> K = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) w[i] = load_be32(blk + i * 4);
        for (int i = 16; i < 64; ++i) w[i] = w[i - 16] + (rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] + (rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10));
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t t1 = h + (rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25)) + ((e & f) ^ (~e & g)) + K[static_cast<std::size_t>(i)] + w[i];
            const std::uint32_t t2 = (rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
        ::crypto_wipe(w, sizeof w);  // the message schedule may come from key material (HMAC)
    }

    std::array<std::uint32_t, 8> h_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                       0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_ = 0;
};

bool ed_point_canonical_ok(const std::uint8_t p[32]) noexcept {
    if ((p[31] & 0x7fu) == 0x7fu) {
        bool ff = true;
        for (int i = 1; i < 31; ++i) if (p[i] != 0xffu) { ff = false; break; }
        if (ff && p[0] >= 0xedu) return false;
    }
    static constexpr std::uint8_t kNegZero[32] = {1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x80u};
    static constexpr std::uint8_t kNegM1[32] = {0xecu,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
                                                0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
    return std::memcmp(p, kNegZero, 32) != 0 && std::memcmp(p, kNegM1, 32) != 0;
}

std::string_view trim_ws(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

std::vector<std::string_view> split_ws(std::string_view s) {
    std::vector<std::string_view> out;
    for (std::size_t pos = 0; pos < s.size();) {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
        if (pos >= s.size()) break;
        const std::size_t end = s.find_first_of(" \t", pos);
        out.push_back(end == std::string_view::npos ? s.substr(pos) : s.substr(pos, end - pos));
        pos = (end == std::string_view::npos) ? s.size() : end;
    }
    return out;
}

}  // namespace

bool valid_key_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64 || id == "-") return false;
    for (unsigned char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return false;
    }
    return true;
}

void wipe_bytes(void* data, std::size_t len) noexcept {
    if (data != nullptr && len > 0) {
        ::crypto_wipe(data, len);
    }
}

std::string trusted_keys_fingerprint_hex(const std::vector<TrustedKey>& keys) {
    Sha256State st;
    for (const auto& k : keys) {
        st.update(reinterpret_cast<const std::uint8_t*>(k.id.data()), k.id.size());
        const std::uint8_t sep = 0;
        st.update(&sep, 1);
        st.update(k.ed25519_pk.data(), k.ed25519_pk.size());
        if (!k.mldsa65_pk.empty()) {
            st.update(k.mldsa65_pk.data(), k.mldsa65_pk.size());
        }
        const std::uint8_t nl = '\n';
        st.update(&nl, 1);
    }
    const Bytes d = st.finish();
    return bytes_to_hex(d.data(), d.size());
}

Bytes sha256(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr && len > 0) return {};
    Sha256State st; if (len > 0) st.update(data, len); return st.finish();
}
Bytes hmac_sha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* msg, std::size_t msg_len) {
    if ((key == nullptr && key_len > 0) || (msg == nullptr && msg_len > 0)) return {};
    std::array<std::uint8_t, 64> k{}, pad{};
    if (key_len > k.size()) {
        Sha256State kh_state; kh_state.update(key, key_len);
        Bytes kh = kh_state.finish();
        std::memcpy(k.data(), kh.data(), kh.size());
        ::crypto_wipe(kh.data(), kh.size());
    } else if (key_len > 0) {
        std::memcpy(k.data(), key, key_len);
    }
    for (std::size_t i = 0; i < pad.size(); ++i) pad[i] = static_cast<std::uint8_t>(k[i] ^ 0x36u);
    Sha256State inner; inner.update(pad.data(), pad.size()); if (msg_len > 0) inner.update(msg, msg_len);
    Bytes ih = inner.finish();
    for (std::size_t i = 0; i < pad.size(); ++i) pad[i] = static_cast<std::uint8_t>(k[i] ^ 0x5cu);
    Sha256State outer; outer.update(pad.data(), pad.size()); outer.update(ih.data(), ih.size());
    Bytes out = outer.finish();
    ::crypto_wipe(k.data(), k.size()); ::crypto_wipe(pad.data(), pad.size()); ::crypto_wipe(ih.data(), ih.size());
    return out;
}
Bytes sha256(std::string_view s) { return sha256(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()); }
std::string sha256_hex(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr && len > 0) return {};
    const Bytes d = sha256(data, len); return bytes_to_hex(d.data(), d.size());
}
struct Sha256Stream::State {
    Sha256State st;
};
Sha256Stream::Sha256Stream() : state_(std::make_unique<State>()) {}
Sha256Stream::~Sha256Stream() = default;
void Sha256Stream::update(const std::uint8_t* data, std::size_t len) {
    if (finished_ || len == 0) return;
    if (data == nullptr) {
        failed_ = true;
        return;
    }
    state_->st.update(data, len);
}
Bytes Sha256Stream::finish() {
    if (finished_) return {};
    finished_ = true;
    if (failed_) return {};
    return state_->st.finish();
}
std::string Sha256Stream::finish_hex() {
    const Bytes d = finish();
    return d.empty() ? std::string() : bytes_to_hex(d.data(), d.size());
}
Bytes sha512(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr && len > 0) return {};
    static constexpr std::uint8_t kEmpty = 0; Bytes out(kSha512Bytes);
    ::crypto_sha512(out.data(), len > 0 ? data : &kEmpty, len); return out;
}
Bytes shake128(const std::uint8_t* data, std::size_t len, std::size_t out_len) {
    if (data == nullptr && len > 0) return {};
    static constexpr std::uint8_t kEmpty = 0; Bytes out(out_len);
    if (out_len > 0) ::shake128(out.data(), out_len, len > 0 ? data : &kEmpty, len);
    return out;
}
Bytes shake256(const std::uint8_t* data, std::size_t len, std::size_t out_len) {
    if (data == nullptr && len > 0) return {};
    static constexpr std::uint8_t kEmpty = 0; Bytes out(out_len);
    if (out_len > 0) ::shake256(out.data(), out_len, len > 0 ? data : &kEmpty, len);
    return out;
}
Bytes sha3_256(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr && len > 0) return {};
    static constexpr std::uint8_t kEmpty = 0; Bytes out(32);
    ::sha3_256(out.data(), len > 0 ? data : &kEmpty, len); return out;
}
Bytes sha3_512(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr && len > 0) return {};
    static constexpr std::uint8_t kEmpty = 0; Bytes out(64);
    ::sha3_512(out.data(), len > 0 ? data : &kEmpty, len); return out;
}

Shake::Shake(Kind kind) : kind_(kind) {
    if (kind_ == Kind::Shake128) { shake128incctx c{}; ::shake128_inc_init(&c); state_ = c.ctx; }
    else { shake256incctx c{}; ::shake256_inc_init(&c); state_ = c.ctx; }
}
Shake::~Shake() {
    if (state_ == nullptr) return;
    ::crypto_wipe(state_, PQC_SHAKEINCCTX_BYTES);
    if (kind_ == Kind::Shake128) { shake128incctx c{state_}; ::shake128_inc_ctx_release(&c); }
    else { shake256incctx c{state_}; ::shake256_inc_ctx_release(&c); }
    state_ = nullptr;
}
void Shake::absorb(const std::uint8_t* data, std::size_t len) {
    if (finalized_ || data == nullptr || len == 0) return;
    if (kind_ == Kind::Shake128) { shake128incctx c{state_}; ::shake128_inc_absorb(&c, data, len); }
    else { shake256incctx c{state_}; ::shake256_inc_absorb(&c, data, len); }
}
void Shake::squeeze(std::uint8_t* out, std::size_t len) {
    if (kind_ == Kind::Shake128) {
        shake128incctx c{state_};
        if (!finalized_) { ::shake128_inc_finalize(&c); finalized_ = true; }
        if (out != nullptr && len > 0) ::shake128_inc_squeeze(out, len, &c);
    } else {
        shake256incctx c{state_};
        if (!finalized_) { ::shake256_inc_finalize(&c); finalized_ = true; }
        if (out != nullptr && len > 0) ::shake256_inc_squeeze(out, len, &c);
    }
}

void x25519_public_key(const std::uint8_t sk[kX25519Bytes], std::uint8_t pk_out[kX25519Bytes]) {
    ::crypto_x25519_public_key(pk_out, sk);
}
bool x25519(const std::uint8_t sk[kX25519Bytes], const std::uint8_t peer_pk[kX25519Bytes],
            std::uint8_t shared_out[kX25519Bytes]) {
    ::crypto_x25519(shared_out, sk, peer_pk);
    std::uint8_t any = 0;
    for (std::size_t i = 0; i < kX25519Bytes; ++i) any = static_cast<std::uint8_t>(any | shared_out[i]);
    return any != 0;
}

std::string bytes_to_hex(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr && len > 0) return {};
    static constexpr char kHex[] = "0123456789abcdef"; std::string out; out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) { out.push_back(kHex[data[i] >> 4]); out.push_back(kHex[data[i] & 0x0Fu]); }
    return out;
}

bool hex_to_bytes(std::string_view hex, Bytes& out) {
    if (hex.size() % 2 != 0) return false;
    out.clear(); out.reserve(hex.size() / 2);
    auto nib = [](char c, int& v) noexcept {
        if (c >= '0' && c <= '9') { v = c - '0'; return true; }
        if (c >= 'a' && c <= 'f') { v = 10 + c - 'a'; return true; }
        if (c >= 'A' && c <= 'F') { v = 10 + c - 'A'; return true; }
        return false;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = 0, lo = 0;
        if (!nib(hex[i], hi) || !nib(hex[i + 1], lo)) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

void ed25519_keypair_from_seed(const std::array<std::uint8_t, kEd25519SeedBytes>& seed,
                               std::array<std::uint8_t, kEd25519PublicKeyBytes>& pk,
                               std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk) {
    auto seed_copy = seed;
    ::crypto_ed25519_key_pair(sk.data(), pk.data(), seed_copy.data());
    ::crypto_wipe(seed_copy.data(), seed_copy.size());
}

Bytes ed25519_sign(const std::uint8_t* msg, std::size_t msg_len, const std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk) {
    if (msg == nullptr && msg_len > 0) return {};
    static constexpr std::uint8_t kEmpty = 0; Bytes sig(kEd25519SignatureBytes);
    ::crypto_ed25519_sign(sig.data(), sk.data(), msg_len > 0 ? msg : &kEmpty, msg_len); return sig;
}
bool ed25519_verify(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len) {
    if ((msg == nullptr && msg_len > 0) || sig == nullptr || pk == nullptr || sig_len != kEd25519SignatureBytes || pk_len != kEd25519PublicKeyBytes) return false;
    static constexpr std::uint8_t kEmpty = 0;
    return ed_point_canonical_ok(pk) && ed_point_canonical_ok(sig) && ::crypto_ed25519_check(sig, pk, msg_len > 0 ? msg : &kEmpty, msg_len) == 0;
}

namespace internal {

ScopedPqRngMode::ScopedPqRngMode(PqRngMode mode, const std::uint8_t* seed) noexcept {
    if (g_pq_rng.active) { nested_ = true; g_pq_rng.faulted = true; return; }
    g_pq_rng.active = true; g_pq_rng.mode = mode; g_pq_rng.seed = seed; g_pq_rng.calls = 0;
    g_pq_rng.faulted = (mode == PqRngMode::SeededKeygen32) ? (seed == nullptr) : (seed != nullptr);
}
ScopedPqRngMode::~ScopedPqRngMode() {
    if (!nested_) { g_pq_rng.mode = PqRngMode::Disabled; g_pq_rng.seed = nullptr; g_pq_rng.calls = 0; g_pq_rng.active = g_pq_rng.faulted = false; }
}
bool ScopedPqRngMode::ok(std::size_t expected_calls) const noexcept {
    return !nested_ && g_pq_rng.active && !g_pq_rng.faulted && g_pq_rng.calls == expected_calls;
}
ScopedPqRngFault::ScopedPqRngFault(PqRngFault fault) noexcept { g_pq_rng.fault = fault; }
ScopedPqRngFault::~ScopedPqRngFault() { g_pq_rng.fault = PqRngFault::None; }

}  // namespace internal

namespace {
// PQClean's ML-DSA-65 keygen and sign leave the secret polynomials (s1, s2, t0), the key, rnd and rho' in their stack
// frames. After each call, the same depth of stack is overwritten with zeros, so they do not outlive the call. 128 KiB
// is above the deepest of the two frames (about 70 KiB for signing).
constexpr std::size_t kPqStackScrubBytes = std::size_t(128) << 10;
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void scrub_pq_stack() noexcept {
    std::uint8_t burn[kPqStackScrubBytes];
    ::crypto_wipe(burn, sizeof burn);
}
}  // namespace

platform::Status mldsa65_keypair_from_seed(const std::array<std::uint8_t, kMlDsa65SeedBytes>& xi, Bytes& pk_out, Bytes& sk_out) {
    pk_out.assign(kMlDsa65PublicKeyBytes, 0);
    sk_out.assign(kMlDsa65SecretKeyBytes, 0);
    internal::ScopedPqRngMode rng(internal::PqRngMode::SeededKeygen32, xi.data());
    const bool made = ::PQCLEAN_MLDSA65_CLEAN_crypto_sign_keypair(pk_out.data(), sk_out.data()) == 0;
    scrub_pq_stack();
    if (!made || !rng.ok(1)) {
        ::crypto_wipe(sk_out.data(), sk_out.size()); sk_out.clear();
        ::crypto_wipe(pk_out.data(), pk_out.size()); pk_out.clear();
        return {Code::invalid, 0, "mldsa65_keypair_from_seed failed"};
    }
    return Status{};
}

platform::Status mldsa65_sign_deterministic(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sk, std::size_t sk_len, Bytes& sig_out) {
    if ((msg == nullptr && msg_len > 0) || sk == nullptr || sk_len != kMlDsa65SecretKeyBytes) { sig_out.clear(); return {Code::invalid, 0, "invalid ML-DSA-65 sign input"}; }
    static constexpr std::uint8_t kEmpty = 0; sig_out.assign(kMlDsa65SignatureBytes, 0); std::size_t siglen = 0;
    internal::ScopedPqRngMode rng(internal::PqRngMode::DeterministicSign32, nullptr);
    const bool signed_ok = ::PQCLEAN_MLDSA65_CLEAN_crypto_sign_signature(sig_out.data(), &siglen, msg_len > 0 ? msg : &kEmpty, msg_len, sk) == 0;
    scrub_pq_stack();
    if (!signed_ok || siglen != kMlDsa65SignatureBytes || !rng.ok(1)) {
        ::crypto_wipe(sig_out.data(), sig_out.size()); sig_out.clear(); return {Code::invalid, 0, "mldsa65_sign_deterministic failed"};
    }
    return Status{};
}
platform::Status mldsa65_sign_with_rnd(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sk,
                                       std::size_t sk_len, const std::array<std::uint8_t, kMlDsa65SeedBytes>& rnd,
                                       Bytes& sig_out) {
    if ((msg == nullptr && msg_len > 0) || sk == nullptr || sk_len != kMlDsa65SecretKeyBytes) { sig_out.clear(); return {Code::invalid, 0, "invalid ML-DSA-65 sign input"}; }
    static constexpr std::uint8_t kEmpty = 0; sig_out.assign(kMlDsa65SignatureBytes, 0); std::size_t siglen = 0;
    // The one-draw seed mode (as keygen uses it): signing draws its 32 random bytes exactly once, and gets rnd.
    internal::ScopedPqRngMode rng(internal::PqRngMode::SeededKeygen32, rnd.data());
    const bool signed_ok = ::PQCLEAN_MLDSA65_CLEAN_crypto_sign_signature(sig_out.data(), &siglen, msg_len > 0 ? msg : &kEmpty, msg_len, sk) == 0;
    scrub_pq_stack();
    if (!signed_ok || siglen != kMlDsa65SignatureBytes || !rng.ok(1)) {
        ::crypto_wipe(sig_out.data(), sig_out.size()); sig_out.clear(); return {Code::invalid, 0, "mldsa65_sign_with_rnd failed"};
    }
    return Status{};
}

platform::Status mldsa65_sign_hedged(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sk,
                                     std::size_t sk_len, Bytes& sig_out) {
    std::array<std::uint8_t, kMlDsa65SeedBytes> rnd{};
    if (const platform::Status rs = platform::random_bytes(rnd.data(), rnd.size()); !rs.ok()) {
        ::crypto_wipe(rnd.data(), rnd.size()); sig_out.clear();
        return {Code::os, rs.os_error, "mldsa65_sign_hedged: no random bytes: " + rs.what};
    }
    const platform::Status s = mldsa65_sign_with_rnd(msg, msg_len, sk, sk_len, rnd, sig_out);
    ::crypto_wipe(rnd.data(), rnd.size());
    return s;
}
bool mldsa65_verify(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len) {
    if ((msg == nullptr && msg_len > 0) || pk == nullptr || sig == nullptr || pk_len != kMlDsa65PublicKeyBytes || sig_len != kMlDsa65SignatureBytes) return false;
    static constexpr std::uint8_t kEmpty = 0; internal::ScopedPqRngMode rng(internal::PqRngMode::Disabled, nullptr);
    return ::PQCLEAN_MLDSA65_CLEAN_crypto_sign_verify(sig, sig_len, msg_len > 0 ? msg : &kEmpty, msg_len, pk) == 0 && rng.ok(0);
}

platform::Status parse_trusted_keys(const std::string& text, const std::string& source, std::vector<TrustedKey>& out) {
    out.clear();
    if (text.size() > kMaxTrustedKeysBytes) return {Code::too_long, 0, source + ": trusted_keys exceeds limit"};
    std::vector<TrustedKey> parsed;
    for (std::size_t pos = 0, ln = 1; pos < text.size(); ++ln) {
        const std::size_t nl = text.find('\n', pos);
        std::string_view line(text.data() + pos, (nl == std::string::npos ? text.size() : nl) - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;
        line = trim_ws(line);
        if (line.empty() || line[0] == '#') continue;
        const auto parts = split_ws(line);
        if (parts.size() != 3 || !valid_key_id(parts[0])) return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": expected '<key_id> <ed25519_hex> <mldsa65_hex>'"};
        Bytes ed_pk, pq_pk;
        if (!hex_to_bytes(parts[1], ed_pk) || ed_pk.size() != kEd25519PublicKeyBytes) return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": bad Ed25519 public key"};
        if (!hex_to_bytes(parts[2], pq_pk) || pq_pk.size() != kMlDsa65PublicKeyBytes) return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": bad ML-DSA-65 public key"};
        for (const auto& existing : parsed) if (existing.id == parts[0]) return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": duplicate key_id '" + std::string(parts[0]) + "'"};
        TrustedKey tk; tk.id = std::string(parts[0]);
        std::memcpy(tk.ed25519_pk.data(), ed_pk.data(), kEd25519PublicKeyBytes);
        tk.mldsa65_pk = std::move(pq_pk);
        parsed.push_back(std::move(tk));
    }
    if (parsed.empty()) return {Code::invalid, 0, source + ": trusted_keys contains no keys"};
    out = std::move(parsed);
    return Status{};
}

platform::Status load_trusted_keys(const std::string& root, std::vector<TrustedKey>& out) {
    out.clear();
    if (root.empty()) return {Code::invalid, 0, "load_trusted_keys: empty root"};
    const std::string path = root + "/trusted_keys";
    std::string text;
    platform::Status s = platform::read_file(path, kMaxTrustedKeysBytes, text);
    if (!s.ok()) return s.code == Code::not_found ? Status{Code::not_found, s.os_error, "trusted_keys missing at " + path + "; refusing unsigned/unpinned builds"} : s;
    return parse_trusted_keys(text, path, out);
}

platform::Status format_trusted_key_from_seeds(const std::string& spec, std::string& out_line) {
    out_line.clear();
    const std::size_t c1 = spec.find(':');
    const std::size_t c2 = (c1 == std::string::npos) ? std::string::npos : spec.find(':', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos || c1 == 0) {
        return {Code::invalid, 0, "format_trusted_key_from_seeds expects KEY_ID:ED32_HEX:PQ32_HEX"};
    }
    const std::string_view key_id(spec.data(), c1);
    if (!valid_key_id(key_id)) {
        return {Code::invalid, 0, "format_trusted_key_from_seeds: invalid key_id"};
    }
    Bytes ed_b, pq_b;
    std::array<std::uint8_t, 32> ed_seed{}, pq_seed{};
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    Bytes pq_pk, pq_sk;
    struct WipeGuard {
        Bytes &eb, &pb, &psk;
        std::array<std::uint8_t, 32> &es, &ps;
        std::array<std::uint8_t, kEd25519SecretKeyBytes> &esk;
        ~WipeGuard() {
            wipe_bytes(eb.data(), eb.size());
            wipe_bytes(pb.data(), pb.size());
            wipe_bytes(psk.data(), psk.size());
            wipe_bytes(es.data(), es.size());
            wipe_bytes(ps.data(), ps.size());
            wipe_bytes(esk.data(), esk.size());
        }
    } wipe{ed_b, pq_b, pq_sk, ed_seed, pq_seed, ed_sk};
    if (!hex_to_bytes(std::string_view(spec.data() + c1 + 1, c2 - c1 - 1), ed_b) || ed_b.size() != 32 ||
        !hex_to_bytes(std::string_view(spec.data() + c2 + 1, spec.size() - c2 - 1), pq_b) || pq_b.size() != 32) {
        return {Code::invalid, 0, "format_trusted_key_from_seeds requires 32-byte hex seeds"};
    }
    std::memcpy(ed_seed.data(), ed_b.data(), 32);
    std::memcpy(pq_seed.data(), pq_b.data(), 32);
    ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    if (platform::Status s = mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk); !s.ok()) return s;
    out_line = std::string(key_id) + " " + bytes_to_hex(ed_pk.data(), ed_pk.size()) + " " +
               bytes_to_hex(pq_pk.data(), pq_pk.size()) + "\n";
    return Status{};
}

Bytes build_app_signing_payload(std::string_view content_hash, std::uint32_t schema_major, std::uint32_t schema_minor,
                                std::uint64_t min_epoch, std::uint64_t cur_epoch, const Bytes& server_sha256, const Bytes& window_sha256) {
    Bytes out;
    auto push_z = [&](std::string_view sv) { out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(sv.data()), reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size()); out.push_back(0x00u); };
    auto push_u32 = [&](std::uint32_t v) { std::uint8_t b[4]{}; store_be32(b, v); out.insert(out.end(), b, b + 4); };
    auto push_u64 = [&](std::uint64_t v) { std::uint8_t b[8]{}; store_be64(b, v); out.insert(out.end(), b, b + 8); };
    push_z("nexus-core-app-v1"); push_z(content_hash); push_u32(schema_major); push_u32(schema_minor);
    push_u64(min_epoch); push_u64(cur_epoch);
    out.insert(out.end(), server_sha256.begin(), server_sha256.end());
    out.insert(out.end(), window_sha256.begin(), window_sha256.end());
    return out;
}

platform::Status sign_app_signature(std::string_view key_id, const Bytes& payload,
                                      const std::array<std::uint8_t, kEd25519SecretKeyBytes>& ed_sk,
                                      const Bytes& mldsa_sk, std::string& out_sig) {
    out_sig.clear();
    if (!valid_key_id(key_id)) return {Code::invalid, 0, "sign_app_signature: invalid key_id"};
    const Bytes ed_sig = ed25519_sign(payload.data(), payload.size(), ed_sk);
    Bytes pq_sig;
    platform::Status s = mldsa65_sign_deterministic(payload.data(), payload.size(), mldsa_sk.data(), mldsa_sk.size(), pq_sig);
    if (!s.ok()) return s;
    out_sig = "NXSIG1 " + std::string(key_id) + " " + bytes_to_hex(ed_sig.data(), ed_sig.size()) + " " + bytes_to_hex(pq_sig.data(), pq_sig.size());
    return Status{};
}

platform::Status verify_app_signature(const std::vector<TrustedKey>& keys, const Bytes& payload, std::string_view signature) {
    if (keys.empty()) return {Code::invalid, 0, "verify_app_signature: no trusted keys loaded"};
    const std::string_view trimmed = trim_ws(signature);
    if (trimmed.empty() || trimmed == "-") return {Code::invalid, 0, "verify_app_signature: unsigned package refused"};
    const auto parts = split_ws(trimmed);
    if (parts.size() != 4 || parts[0] != "NXSIG1") return {Code::invalid, 0, "verify_app_signature: malformed hybrid signature envelope (expected NXSIG1)"};
    const std::string_view key_id = parts[1];
    if (!valid_key_id(key_id)) return {Code::invalid, 0, "verify_app_signature: invalid key_id"};
    if (parts[2].empty() || parts[2] == "-") return {Code::invalid, 0, "verify_app_signature: missing Ed25519 signature (PQ-only refused)"};
    if (parts[3].empty() || parts[3] == "-") return {Code::invalid, 0, "verify_app_signature: missing ML-DSA-65 signature (classical-only refused)"};
    Bytes ed_sig, pq_sig;
    if (!hex_to_bytes(parts[2], ed_sig) || ed_sig.size() != kEd25519SignatureBytes) return {Code::invalid, 0, "verify_app_signature: malformed Ed25519 signature"};
    if (!hex_to_bytes(parts[3], pq_sig) || pq_sig.size() != kMlDsa65SignatureBytes) return {Code::invalid, 0, "verify_app_signature: malformed ML-DSA-65 signature (classical-only refused)"};
    const TrustedKey* matched = nullptr;
    for (const auto& k : keys) if (k.id == key_id) { matched = &k; break; }
    if (matched == nullptr) return {Code::invalid, 0, "verify_app_signature: untrusted key_id '" + std::string(key_id) + "'"};
    if (!ed25519_verify(payload.data(), payload.size(), ed_sig.data(), ed_sig.size(), matched->ed25519_pk.data(), matched->ed25519_pk.size())) {
        return {Code::invalid, 0, "verify_app_signature: Ed25519 verification failed"};
    }
    if (!mldsa65_verify(payload.data(), payload.size(), pq_sig.data(), pq_sig.size(), matched->mldsa65_pk.data(), matched->mldsa65_pk.size())) {
        return {Code::invalid, 0, "verify_app_signature: ML-DSA-65 verification failed"};
    }
    return Status{};
}

}  // namespace nexus::core::crypto

extern "C" int PQCLEAN_randombytes(std::uint8_t* output, std::size_t n) {
    using nexus::core::crypto::internal::PqRngFault;
    using nexus::core::crypto::internal::PqRngMode;
    auto& st = nexus::core::crypto::g_pq_rng;
    switch (st.fault) {
        case PqRngFault::None: return nexus::core::crypto::pq_rng_draw(output, n);
        case PqRngFault::DisabledOnCall: st.mode = PqRngMode::Disabled; st.seed = nullptr; return nexus::core::crypto::pq_rng_draw(output, n);
        case PqRngFault::WrongLength:
            if (output != nullptr && n > 0) std::memset(output, 0, n);
            return nexus::core::crypto::pq_rng_draw(output, n == 32 ? 31 : 32);
        case PqRngFault::ExtraCall:
            (void)nexus::core::crypto::pq_rng_draw(output, n);
            return nexus::core::crypto::pq_rng_draw(output, n);
        case PqRngFault::SuppressCall:
            if (output != nullptr && n > 0) std::memset(output, 0, n);
            return -1;
    }
    return -1;
}
