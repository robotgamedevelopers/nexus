#include "nexus/vault/crypto.h"

#include <array>
#include <cstring>

namespace nexus::app::vault::crypto {
namespace {

constexpr int kN = 256;
constexpr int kK = 6;
constexpr int kL = 5;
constexpr int kD = 13;
constexpr int kTau = 49;
constexpr int kEta = 4;
constexpr int kBeta = kTau * kEta; // 196
constexpr std::int32_t kGamma1 = 524288; // 2^19
constexpr std::int32_t kGamma2 = 261888; // (q - 1) / 32
constexpr int kOmega = 55;
constexpr std::size_t kCTildeBytes = 48;
constexpr std::uint32_t kQ = 8380417u;
constexpr std::uint32_t kNegQInv = 4236238847u; // (-q^-1) mod 2^32
constexpr std::uint32_t kRModQ = 4193792u;      // 2^32 mod q
constexpr std::uint32_t kR2ModQ = 2365951u;     // 2^64 mod q
constexpr std::uint32_t kInv256 = 8347681u;     // 256^-1 mod q

using Poly = std::array<std::uint32_t, kN>;

inline std::uint32_t add_mod(std::uint32_t a, std::uint32_t b) noexcept {
    const std::uint32_t s = a + b;
    const std::uint32_t d = s - kQ;
    const std::uint32_t mask = 0u - (d >> 31);
    return (s & mask) | (d & ~mask);
}

inline std::uint32_t sub_mod(std::uint32_t a, std::uint32_t b) noexcept {
    const std::uint32_t d = a - b;
    const std::uint32_t mask = 0u - (d >> 31);
    return d + (kQ & mask);
}

inline std::uint32_t mont_reduce(std::uint64_t a) noexcept {
    const std::uint32_t m = static_cast<std::uint32_t>(a) * kNegQInv;
    const std::uint32_t r = static_cast<std::uint32_t>((a + static_cast<std::uint64_t>(m) * kQ) >> 32);
    const std::uint32_t d = r - kQ;
    const std::uint32_t mask = 0u - (d >> 31);
    return (r & mask) | (d & ~mask);
}

inline std::uint32_t mul_mod(std::uint32_t a, std::uint32_t b) noexcept {
    return mont_reduce(static_cast<std::uint64_t>(mont_reduce(static_cast<std::uint64_t>(a) * b)) * kR2ModQ);
}

inline std::int32_t to_signed(std::uint32_t a) noexcept {
    // Canonical mod+- q in [-(q-1)/2, (q-1)/2]
    return (a > (kQ - 1) / 2) ? static_cast<std::int32_t>(a) - static_cast<std::int32_t>(kQ)
                              : static_cast<std::int32_t>(a);
}

inline std::uint32_t from_signed(std::int32_t a) noexcept {
    std::int32_t r = a % static_cast<std::int32_t>(kQ);
    if (r < 0) r += static_cast<std::int32_t>(kQ);
    return static_cast<std::uint32_t>(r);
}

std::uint8_t bitrev8(std::uint8_t x) noexcept {
    std::uint8_t r = 0;
    for (int i = 0; i < 8; ++i) r = static_cast<std::uint8_t>((r << 1) | ((x >> i) & 1u));
    return r;
}

std::uint32_t pow_mod_public(std::uint32_t base, int exp) noexcept {
    std::uint64_t res = 1;
    std::uint64_t b = base;
    for (int e = exp; e > 0; e >>= 1) {
        if (e & 1) res = (res * b) % kQ;
        b = (b * b) % kQ;
    }
    return static_cast<std::uint32_t>(res);
}

struct DsaTables {
    std::array<std::uint32_t, 256> zetas_mont{};
    std::uint32_t inv256_mont = 0;
    DsaTables() {
        for (int i = 0; i < 256; ++i) {
            const std::uint32_t z = pow_mod_public(1753u, bitrev8(static_cast<std::uint8_t>(i)));
            zetas_mont[i] = static_cast<std::uint32_t>((static_cast<std::uint64_t>(z) * kRModQ) % kQ);
        }
        inv256_mont = static_cast<std::uint32_t>((static_cast<std::uint64_t>(kInv256) * kRModQ) % kQ);
    }
};

const DsaTables& dsa_tables() {
    static const DsaTables t;
    return t;
}

void ntt(Poly& w) {
    const auto& z = dsa_tables().zetas_mont;
    std::size_t m = 0;
    for (std::size_t len = 128; len >= 1; len >>= 1) {
        for (std::size_t start = 0; start < 256; start += 2 * len) {
            const std::uint32_t zeta_m = z[++m];
            for (std::size_t j = start; j < start + len; ++j) {
                const std::uint32_t t = mont_reduce(static_cast<std::uint64_t>(zeta_m) * w[j + len]);
                w[j + len] = sub_mod(w[j], t);
                w[j] = add_mod(w[j], t);
            }
        }
    }
}

void inv_ntt(Poly& w) {
    const auto& z = dsa_tables().zetas_mont;
    std::size_t m = 256;
    for (std::size_t len = 1; len <= 128; len <<= 1) {
        for (std::size_t start = 0; start < 256; start += 2 * len) {
            const std::uint32_t neg_zeta_m = (z[--m] == 0) ? 0u : (kQ - z[m]);
            for (std::size_t j = start; j < start + len; ++j) {
                const std::uint32_t t = w[j];
                w[j] = add_mod(t, w[j + len]);
                w[j + len] = mont_reduce(static_cast<std::uint64_t>(neg_zeta_m) * sub_mod(t, w[j + len]));
            }
        }
    }
    const std::uint32_t f_m = dsa_tables().inv256_mont;
    for (int j = 0; j < kN; ++j) w[j] = mont_reduce(static_cast<std::uint64_t>(f_m) * w[j]);
}

void poly_add(Poly& dst, const Poly& src) {
    for (int i = 0; i < kN; ++i) dst[i] = add_mod(dst[i], src[i]);
}

void poly_sub(Poly& dst, const Poly& src) {
    for (int i = 0; i < kN; ++i) dst[i] = sub_mod(dst[i], src[i]);
}

Poly poly_mul_pointwise(const Poly& a, const Poly& b) {
    Poly c{};
    for (int i = 0; i < kN; ++i) c[i] = mul_mod(a[i], b[i]);
    return c;
}

std::int32_t inf_norm(const Poly& p) {
    std::int32_t m = 0;
    for (int i = 0; i < kN; ++i) {
        const std::int32_t v = to_signed(p[i]);
        const std::int32_t av = (v < 0) ? -v : v;
        if (av > m) m = av;
    }
    return m;
}

void power2_round(std::uint32_t r, std::uint32_t& r1, std::int32_t& r0) noexcept {
    const std::uint32_t rem = r & ((1u << kD) - 1u); // r mod 2^13
    r0 = (rem > (1u << (kD - 1))) ? static_cast<std::int32_t>(rem) - static_cast<std::int32_t>(1u << kD)
                                  : static_cast<std::int32_t>(rem);
    const std::int32_t diff = static_cast<std::int32_t>(r) - r0;
    r1 = static_cast<std::uint32_t>(diff >> kD);
}

void decompose(std::uint32_t r, std::uint32_t& r1, std::int32_t& r0) noexcept {
    constexpr std::int32_t kAlpha = 2 * kGamma2; // 523776
    const std::int32_t rp = static_cast<std::int32_t>(r);
    std::int32_t rem = rp % kAlpha;
    if (rem > kGamma2) rem -= kAlpha;
    if (rp - rem == static_cast<std::int32_t>(kQ - 1u)) {
        r1 = 0;
        r0 = rem - 1;
    } else {
        r1 = static_cast<std::uint32_t>((rp - rem) / kAlpha);
        r0 = rem;
    }
}

std::uint32_t high_bits(std::uint32_t r) noexcept {
    std::uint32_t r1 = 0;
    std::int32_t r0 = 0;
    decompose(r, r1, r0);
    return r1;
}

std::int32_t low_bits(std::uint32_t r) noexcept {
    std::uint32_t r1 = 0;
    std::int32_t r0 = 0;
    decompose(r, r1, r0);
    return r0;
}

bool make_hint(std::uint32_t z, std::uint32_t r) noexcept {
    const std::uint32_t r1 = high_bits(r);
    const std::uint32_t v1 = high_bits(add_mod(r, z));
    return r1 != v1;
}

std::uint32_t use_hint(bool h, std::uint32_t r) noexcept {
    std::uint32_t r1 = 0;
    std::int32_t r0 = 0;
    decompose(r, r1, r0);
    if (!h) return r1;
    constexpr std::uint32_t kM = 16; // (q - 1) / (2 * gamma2)
    return (r0 > 0) ? ((r1 + 1u) & 15u) : ((r1 + kM - 1u) & 15u);
}

Poly rej_ntt_poly(const std::uint8_t rho[32], std::uint8_t i_idx, std::uint8_t j_idx) {
    ShakeState st(168, 0x1F);
    st.absorb(rho, 32);
    const std::uint8_t coords[2] = {j_idx, i_idx};
    st.absorb(coords, 2);
    st.finalize();
    Poly p{};
    int cnt = 0;
    std::uint8_t buf[3]{};
    while (cnt < kN) {
        st.squeeze(buf, 3);
        const std::uint32_t d = static_cast<std::uint32_t>(buf[0]) | (static_cast<std::uint32_t>(buf[1]) << 8) |
                                (static_cast<std::uint32_t>(buf[2] & 0x7Fu) << 16);
        if (d < kQ) p[cnt++] = d;
    }
    return p;
}

Poly rej_bounded_poly(const std::uint8_t rho_prime[64], std::uint16_t ctr) {
    ShakeState st(136, 0x1F);
    st.absorb(rho_prime, 64);
    const std::uint8_t c_bytes[2] = {static_cast<std::uint8_t>(ctr & 0xFFu),
                                     static_cast<std::uint8_t>((ctr >> 8) & 0xFFu)};
    st.absorb(c_bytes, 2);
    st.finalize();
    Poly p{};
    int cnt = 0;
    std::uint8_t z = 0;
    while (cnt < kN) {
        st.squeeze(&z, 1);
        const std::uint8_t z0 = z & 0x0Fu;
        const std::uint8_t z1 = z >> 4;
        if (z0 < 9u) p[cnt++] = sub_mod(kEta, z0);
        if (z1 < 9u && cnt < kN) p[cnt++] = sub_mod(kEta, z1);
    }
    return p;
}

Poly sample_in_ball(const std::uint8_t* c_tilde) {
    ShakeState st(136, 0x1F);
    st.absorb(c_tilde, kCTildeBytes);
    st.finalize();
    std::uint8_t h_bytes[8]{};
    st.squeeze(h_bytes, 8);
    Poly c{};
    std::uint8_t j = 0;
    for (int i = kN - kTau; i < kN; ++i) {
        do {
            st.squeeze(&j, 1);
        } while (static_cast<int>(j) > i);
        c[i] = c[j];
        const int sign_idx = i + kTau - kN;
        const std::uint8_t bit = static_cast<std::uint8_t>((h_bytes[sign_idx >> 3] >> (sign_idx & 7)) & 1u);
        c[j] = bit ? (kQ - 1u) : 1u;
    }
    return c;
}

void simple_bit_pack(const Poly& w, int bits_per_coeff, std::uint8_t* out) {
    std::uint64_t acc = 0;
    int bits = 0;
    std::size_t pos = 0;
    const std::uint64_t mask = (1ULL << bits_per_coeff) - 1ULL;
    for (int i = 0; i < kN; ++i) {
        acc |= (static_cast<std::uint64_t>(w[i]) & mask) << bits;
        bits += bits_per_coeff;
        while (bits >= 8) {
            out[pos++] = static_cast<std::uint8_t>(acc & 0xFFu);
            acc >>= 8;
            bits -= 8;
        }
    }
}

void simple_bit_unpack(const std::uint8_t* in, int bits_per_coeff, Poly& w) {
    std::uint64_t acc = 0;
    int bits = 0;
    std::size_t pos = 0;
    const std::uint64_t mask = (1ULL << bits_per_coeff) - 1ULL;
    for (int i = 0; i < kN; ++i) {
        while (bits < bits_per_coeff) {
            acc |= static_cast<std::uint64_t>(in[pos++]) << bits;
            bits += 8;
        }
        w[i] = static_cast<std::uint32_t>(acc & mask);
        acc >>= bits_per_coeff;
        bits -= bits_per_coeff;
    }
}

void pack_eta(const Poly& p, std::uint8_t* out) {
    Poly shifted{};
    for (int i = 0; i < kN; ++i) shifted[i] = static_cast<std::uint32_t>(kEta - to_signed(p[i]));
    simple_bit_pack(shifted, 4, out);
}

bool unpack_eta(const std::uint8_t* in, Poly& p) {
    Poly v{};
    simple_bit_unpack(in, 4, v);
    for (int i = 0; i < kN; ++i) {
        if (v[i] > 2u * kEta) return false;
        p[i] = from_signed(static_cast<std::int32_t>(kEta) - static_cast<std::int32_t>(v[i]));
    }
    return true;
}

void pack_t0(const Poly& p, std::uint8_t* out) {
    Poly shifted{};
    constexpr std::int32_t kHalf = 1 << (kD - 1); // 4096
    for (int i = 0; i < kN; ++i) shifted[i] = static_cast<std::uint32_t>(kHalf - to_signed(p[i]));
    simple_bit_pack(shifted, 13, out);
}

void unpack_t0(const std::uint8_t* in, Poly& p) {
    Poly v{};
    simple_bit_unpack(in, 13, v);
    constexpr std::int32_t kHalf = 1 << (kD - 1);
    for (int i = 0; i < kN; ++i) p[i] = from_signed(kHalf - static_cast<std::int32_t>(v[i]));
}

void pack_z(const Poly& p, std::uint8_t* out) {
    Poly shifted{};
    for (int i = 0; i < kN; ++i) shifted[i] = static_cast<std::uint32_t>(kGamma1 - to_signed(p[i]));
    simple_bit_pack(shifted, 20, out);
}

void unpack_z(const std::uint8_t* in, Poly& p) {
    Poly v{};
    simple_bit_unpack(in, 20, v);
    for (int i = 0; i < kN; ++i) p[i] = from_signed(kGamma1 - static_cast<std::int32_t>(v[i]));
}

Poly expand_mask_poly(const std::uint8_t rho_pp[64], std::uint16_t mu_ctr) {
    ShakeState st(136, 0x1F);
    st.absorb(rho_pp, 64);
    const std::uint8_t c_bytes[2] = {static_cast<std::uint8_t>(mu_ctr & 0xFFu),
                                     static_cast<std::uint8_t>((mu_ctr >> 8) & 0xFFu)};
    st.absorb(c_bytes, 2);
    st.finalize();
    std::uint8_t v[640]{};
    st.squeeze(v, sizeof(v));
    Poly p{};
    unpack_z(v, p);
    wipe_memory(v, sizeof(v));
    return p;
}

void build_pure_m_prime(const void* msg, std::size_t msg_len, std::vector<std::uint8_t>& m_prime) {
    m_prime.resize(2 + msg_len);
    m_prime[0] = 0x00;
    m_prime[1] = 0x00;
    if (msg_len > 0 && msg) std::memcpy(m_prime.data() + 2, msg, msg_len);
}

} // namespace

bool mldsa65_keygen_from_seed(const std::uint8_t xi[32],
                              std::vector<std::uint8_t>& pk_out, SecretBytes& sk_out) {
    if (!xi) return false;
    std::uint8_t seed_in[34];
    std::memcpy(seed_in, xi, 32);
    seed_in[32] = static_cast<std::uint8_t>(kK);
    seed_in[33] = static_cast<std::uint8_t>(kL);
    std::uint8_t h[128]{};
    shake256(seed_in, sizeof(seed_in), h, sizeof(h));
    wipe_memory(seed_in, sizeof(seed_in));

    const std::uint8_t* rho = h;
    const std::uint8_t* rho_prime = h + 32;
    const std::uint8_t* key_k = h + 96;

    std::array<Poly, kL> s1{};
    std::array<Poly, kK> s2{};
    for (int i = 0; i < kL; ++i) s1[i] = rej_bounded_poly(rho_prime, static_cast<std::uint16_t>(i));
    for (int i = 0; i < kK; ++i) s2[i] = rej_bounded_poly(rho_prime, static_cast<std::uint16_t>(kL + i));

    std::array<Poly, kL> s1_hat = s1;
    for (int i = 0; i < kL; ++i) ntt(s1_hat[i]);

    std::array<Poly, kK> t{};
    for (int i = 0; i < kK; ++i) {
        for (int j = 0; j < kL; ++j) {
            const Poly aij = rej_ntt_poly(rho, static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(j));
            poly_add(t[i], poly_mul_pointwise(aij, s1_hat[j]));
        }
        inv_ntt(t[i]);
        poly_add(t[i], s2[i]);
    }

    std::array<Poly, kK> t1{}, t0{};
    for (int i = 0; i < kK; ++i) {
        for (int c = 0; c < kN; ++c) {
            std::int32_t r0 = 0;
            power2_round(t[i][c], t1[i][c], r0);
            t0[i][c] = from_signed(r0);
        }
    }

    pk_out.resize(kMlDsa65PkBytes);
    std::memcpy(pk_out.data(), rho, 32);
    for (int i = 0; i < kK; ++i) simple_bit_pack(t1[i], 10, pk_out.data() + 32 + i * 320);

    std::uint8_t tr[64]{};
    shake256(pk_out.data(), pk_out.size(), tr, 64);

    sk_out.resize(kMlDsa65SkBytes);
    std::uint8_t* p = sk_out.data();
    std::memcpy(p, rho, 32); p += 32;
    std::memcpy(p, key_k, 32); p += 32;
    std::memcpy(p, tr, 64); p += 64;
    for (int i = 0; i < kL; ++i) { pack_eta(s1[i], p); p += 128; }
    for (int i = 0; i < kK; ++i) { pack_eta(s2[i], p); p += 128; }
    for (int i = 0; i < kK; ++i) { pack_t0(t0[i], p); p += 416; }

    wipe_memory(h, sizeof(h));
    wipe_memory(&s1, sizeof(s1));
    wipe_memory(&s2, sizeof(s2));
    wipe_memory(&s1_hat, sizeof(s1_hat));
    wipe_memory(&t0, sizeof(t0));
    return true;
}

bool mldsa65_keygen(std::vector<std::uint8_t>& pk_out, SecretBytes& sk_out) {
    SecretBytes xi(32);
    if (!random_bytes(xi.data(), 32)) return false;
    return mldsa65_keygen_from_seed(xi.data(), pk_out, sk_out);
}

bool mldsa65_sign_internal(const std::uint8_t* sk, std::size_t sk_len,
                           const void* msg, std::size_t msg_len,
                           const std::uint8_t rnd[32],
                           std::vector<std::uint8_t>& sig_out) {
    if (!sk || sk_len != kMlDsa65SkBytes || !rnd || (msg_len > 0 && !msg)) return false;
    const std::uint8_t* rho = sk;
    const std::uint8_t* key_k = sk + 32;
    const std::uint8_t* tr = sk + 64;
    const std::uint8_t* p = sk + 128;

    std::array<Poly, kL> s1{};
    std::array<Poly, kK> s2{}, t0{};
    for (int i = 0; i < kL; ++i) {
        if (!unpack_eta(p, s1[i])) return false;
        ntt(s1[i]);
        p += 128;
    }
    for (int i = 0; i < kK; ++i) {
        if (!unpack_eta(p, s2[i])) return false;
        ntt(s2[i]);
        p += 128;
    }
    for (int i = 0; i < kK; ++i) {
        unpack_t0(p, t0[i]);
        ntt(t0[i]);
        p += 416;
    }

    std::array<std::array<Poly, kL>, kK> a_hat{};
    for (int i = 0; i < kK; ++i) {
        for (int j = 0; j < kL; ++j) {
            a_hat[i][j] = rej_ntt_poly(rho, static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(j));
        }
    }

    std::vector<std::uint8_t> m_prime;
    build_pure_m_prime(msg, msg_len, m_prime);

    ShakeState mu_st(136, 0x1F);
    mu_st.absorb(tr, 64);
    mu_st.absorb(m_prime.data(), m_prime.size());
    std::uint8_t mu[64]{};
    mu_st.squeeze(mu, 64);

    ShakeState rpp_st(136, 0x1F);
    rpp_st.absorb(key_k, 32);
    rpp_st.absorb(rnd, 32);
    rpp_st.absorb(mu, 64);
    std::uint8_t rho_pp[64]{};
    rpp_st.squeeze(rho_pp, 64);

    std::uint16_t kappa = 0;
    for (;;) {
        std::array<Poly, kL> y{}, y_hat{};
        for (int i = 0; i < kL; ++i) {
            y[i] = expand_mask_poly(rho_pp, kappa + static_cast<std::uint16_t>(i));
            y_hat[i] = y[i];
            ntt(y_hat[i]);
        }
        kappa = static_cast<std::uint16_t>(kappa + kL);

        std::array<Poly, kK> w{};
        std::array<std::uint8_t, kK * 128> w1_packed{};
        for (int i = 0; i < kK; ++i) {
            for (int j = 0; j < kL; ++j) poly_add(w[i], poly_mul_pointwise(a_hat[i][j], y_hat[j]));
            inv_ntt(w[i]);
            Poly w1{};
            for (int c = 0; c < kN; ++c) w1[c] = high_bits(w[i][c]);
            simple_bit_pack(w1, 4, w1_packed.data() + i * 128);
        }

        ShakeState c_st(136, 0x1F);
        c_st.absorb(mu, 64);
        c_st.absorb(w1_packed.data(), w1_packed.size());
        std::uint8_t c_tilde[kCTildeBytes]{};
        c_st.squeeze(c_tilde, kCTildeBytes);

        Poly c_hat = sample_in_ball(c_tilde);
        ntt(c_hat);

        std::array<Poly, kL> z{};
        bool reject = false;
        for (int i = 0; i < kL; ++i) {
            Poly cs1 = poly_mul_pointwise(c_hat, s1[i]);
            inv_ntt(cs1);
            z[i] = y[i];
            poly_add(z[i], cs1);
            if (inf_norm(z[i]) >= kGamma1 - kBeta) { reject = true; break; }
        }
        if (reject) continue;

        std::array<Poly, kK> w_cs2{};
        for (int i = 0; i < kK; ++i) {
            Poly cs2 = poly_mul_pointwise(c_hat, s2[i]);
            inv_ntt(cs2);
            w_cs2[i] = w[i];
            poly_sub(w_cs2[i], cs2);
            for (int c = 0; c < kN; ++c) {
                const std::int32_t lb = low_bits(w_cs2[i][c]);
                const std::int32_t alb = (lb < 0) ? -lb : lb;
                if (alb >= kGamma2 - kBeta) { reject = true; break; }
            }
            if (reject) break;
        }
        if (reject) continue;

        std::array<Poly, kK> ct0{};
        std::array<std::uint8_t, kOmega + kK> hint_packed{};
        int hint_count = 0;
        for (int i = 0; i < kK; ++i) {
            ct0[i] = poly_mul_pointwise(c_hat, t0[i]);
            inv_ntt(ct0[i]);
            if (inf_norm(ct0[i]) >= kGamma2) { reject = true; break; }
            Poly neg_ct0{};
            Poly r{};
            for (int c = 0; c < kN; ++c) {
                neg_ct0[c] = sub_mod(0u, ct0[i][c]);
                r[c] = add_mod(w_cs2[i][c], ct0[i][c]);
                if (make_hint(neg_ct0[c], r[c])) {
                    if (hint_count >= kOmega) { reject = true; break; }
                    hint_packed[hint_count++] = static_cast<std::uint8_t>(c);
                }
            }
            if (reject) break;
            hint_packed[kOmega + i] = static_cast<std::uint8_t>(hint_count);
        }
        if (reject) continue;

        sig_out.resize(kMlDsa65SigBytes);
        std::memcpy(sig_out.data(), c_tilde, kCTildeBytes);
        for (int i = 0; i < kL; ++i) pack_z(z[i], sig_out.data() + kCTildeBytes + i * 640);
        std::memcpy(sig_out.data() + kCTildeBytes + kL * 640, hint_packed.data(), hint_packed.size());
        break;
    }

    wipe_memory(&s1, sizeof(s1));
    wipe_memory(&s2, sizeof(s2));
    wipe_memory(&t0, sizeof(t0));
    wipe_memory(mu, sizeof(mu));
    wipe_memory(rho_pp, sizeof(rho_pp));
    return true;
}

bool mldsa65_sign(const std::uint8_t* sk, std::size_t sk_len,
                  const void* msg, std::size_t msg_len,
                  std::vector<std::uint8_t>& sig_out) {
    SecretBytes rnd(32);
    if (!random_bytes(rnd.data(), 32)) return false;
    return mldsa65_sign_internal(sk, sk_len, msg, msg_len, rnd.data(), sig_out);
}

bool mldsa65_verify(const std::uint8_t* pk, std::size_t pk_len,
                    const void* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len) {
    if (!pk || pk_len != kMlDsa65PkBytes || !sig || sig_len != kMlDsa65SigBytes || (msg_len > 0 && !msg)) {
        return false;
    }
    const std::uint8_t* rho = pk;
    std::array<Poly, kK> t1{};
    for (int i = 0; i < kK; ++i) {
        simple_bit_unpack(pk + 32 + i * 320, 10, t1[i]);
        for (int c = 0; c < kN; ++c) t1[i][c] = static_cast<std::uint32_t>(t1[i][c] << kD);
        ntt(t1[i]);
    }

    const std::uint8_t* c_tilde = sig;
    std::array<Poly, kL> z{};
    for (int i = 0; i < kL; ++i) {
        unpack_z(sig + kCTildeBytes + i * 640, z[i]);
        if (inf_norm(z[i]) >= kGamma1 - kBeta) return false;
        ntt(z[i]);
    }

    const std::uint8_t* hint_bytes = sig + kCTildeBytes + kL * 640;
    std::array<std::array<bool, kN>, kK> h{};
    std::size_t index = 0;
    for (int i = 0; i < kK; ++i) {
        const std::size_t limit = hint_bytes[kOmega + i];
        if (limit < index || limit > kOmega) return false;
        const std::size_t first = index;
        while (index < limit) {
            if (index > first && hint_bytes[index] <= hint_bytes[index - 1]) return false;
            h[i][hint_bytes[index]] = true;
            ++index;
        }
    }
    for (std::size_t i = index; i < kOmega; ++i) {
        if (hint_bytes[i] != 0) return false;
    }

    std::uint8_t tr[64]{};
    shake256(pk, pk_len, tr, 64);

    std::vector<std::uint8_t> m_prime;
    build_pure_m_prime(msg, msg_len, m_prime);

    ShakeState mu_st(136, 0x1F);
    mu_st.absorb(tr, 64);
    mu_st.absorb(m_prime.data(), m_prime.size());
    std::uint8_t mu[64]{};
    mu_st.squeeze(mu, 64);

    Poly c_hat = sample_in_ball(c_tilde);
    ntt(c_hat);

    std::array<std::uint8_t, kK * 128> w1_packed{};
    for (int i = 0; i < kK; ++i) {
        Poly w_approx{};
        for (int j = 0; j < kL; ++j) {
            const Poly aij = rej_ntt_poly(rho, static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(j));
            poly_add(w_approx, poly_mul_pointwise(aij, z[j]));
        }
        poly_sub(w_approx, poly_mul_pointwise(c_hat, t1[i]));
        inv_ntt(w_approx);
        Poly w1{};
        for (int c = 0; c < kN; ++c) w1[c] = use_hint(h[i][c], w_approx[c]);
        simple_bit_pack(w1, 4, w1_packed.data() + i * 128);
    }

    ShakeState chk_st(136, 0x1F);
    chk_st.absorb(mu, 64);
    chk_st.absorb(w1_packed.data(), w1_packed.size());
    std::uint8_t c_tilde_prime[kCTildeBytes]{};
    chk_st.squeeze(c_tilde_prime, kCTildeBytes);
    return ct_equal(c_tilde, c_tilde_prime, kCTildeBytes);
}

namespace {

void build_hybrid_signing_input(std::string_view context, const std::uint8_t* combined_pk,
                                const void* msg, std::size_t msg_len, std::vector<std::uint8_t>& out) {
    static constexpr std::string_view kDom = "NXSIG-MLDSA65-ED25519-V2";
    out.clear();
    out.reserve(kDom.size() + 2 + context.size() + kHybridSigPkBytes + msg_len);
    out.insert(out.end(), kDom.begin(), kDom.end());
    out.push_back(static_cast<std::uint8_t>(context.size() & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((context.size() >> 8) & 0xFFu));
    out.insert(out.end(), context.begin(), context.end());
    out.insert(out.end(), combined_pk, combined_pk + kHybridSigPkBytes);
    if (msg_len > 0 && msg) {
        const auto* pm = static_cast<const std::uint8_t*>(msg);
        out.insert(out.end(), pm, pm + msg_len);
    }
}

} // namespace

bool pq_hybrid_sig_keygen_from_seed(const std::uint8_t seed[64],
                                    std::vector<std::uint8_t>& combined_pk_out,
                                    SecretBytes& combined_seed_out) {
    if (!seed) return false;
    std::vector<std::uint8_t> dsa_pk;
    SecretBytes dsa_sk;
    if (!mldsa65_keygen_from_seed(seed, dsa_pk, dsa_sk)) return false;
    std::uint8_t ed_pk[32]{};
    ed25519_public_key(seed + 32, ed_pk);

    combined_pk_out.resize(kHybridSigPkBytes);
    std::memcpy(combined_pk_out.data(), dsa_pk.data(), kMlDsa65PkBytes);
    std::memcpy(combined_pk_out.data() + kMlDsa65PkBytes, ed_pk, 32);
    combined_seed_out.assign(seed, 64);
    return true;
}

bool pq_hybrid_sig_sign(const SecretBytes& combined_seed, const void* msg, std::size_t msg_len,
                        std::string_view context, std::vector<std::uint8_t>& combined_sig_out) {
    if (combined_seed.size() != kHybridSigSeedBytes) return false;
    std::vector<std::uint8_t> dsa_pk;
    SecretBytes dsa_sk;
    if (!mldsa65_keygen_from_seed(combined_seed.data(), dsa_pk, dsa_sk)) return false;
    std::uint8_t ed_pk[32]{};
    ed25519_public_key(combined_seed.data() + 32, ed_pk);

    std::vector<std::uint8_t> combined_pk(kHybridSigPkBytes);
    std::memcpy(combined_pk.data(), dsa_pk.data(), kMlDsa65PkBytes);
    std::memcpy(combined_pk.data() + kMlDsa65PkBytes, ed_pk, 32);

    std::vector<std::uint8_t> framed;
    build_hybrid_signing_input(context, combined_pk.data(), msg, msg_len, framed);

    std::vector<std::uint8_t> dsa_sig;
    if (!mldsa65_sign(dsa_sk.data(), dsa_sk.size(), framed.data(), framed.size(), dsa_sig)) return false;

    std::uint8_t ed_sig[64]{};
    ed25519_sign(combined_seed.data() + 32, ed_pk, framed.data(), framed.size(), ed_sig);

    combined_sig_out.resize(kHybridSigBytes);
    std::memcpy(combined_sig_out.data(), dsa_sig.data(), kMlDsa65SigBytes);
    std::memcpy(combined_sig_out.data() + kMlDsa65SigBytes, ed_sig, 64);
    return true;
}

bool pq_hybrid_sig_verify(const std::uint8_t* combined_pk, std::size_t pk_len,
                          const void* msg, std::size_t msg_len, std::string_view context,
                          const std::uint8_t* combined_sig, std::size_t sig_len) {
    if (!combined_pk || pk_len != kHybridSigPkBytes || !combined_sig || sig_len != kHybridSigBytes) return false;
    std::vector<std::uint8_t> framed;
    build_hybrid_signing_input(context, combined_pk, msg, msg_len, framed);
    const bool ok_pq = mldsa65_verify(combined_pk, kMlDsa65PkBytes, framed.data(), framed.size(),
                                      combined_sig, kMlDsa65SigBytes);
    const bool ok_ed = ed25519_verify(combined_pk + kMlDsa65PkBytes, framed.data(), framed.size(),
                                      combined_sig + kMlDsa65SigBytes);
    return ok_pq && ok_ed;
}

} // namespace nexus::app::vault::crypto
