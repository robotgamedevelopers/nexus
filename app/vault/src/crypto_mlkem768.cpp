#include "nexus/vault/crypto.h"

#include <array>
#include <cstring>

namespace nexus::app::vault::crypto {
namespace {

constexpr int kN = 256;
constexpr int kK = 3;
constexpr std::uint16_t kQ = 3329;
constexpr std::uint32_t kInv128 = 3303; // 128^-1 mod 3329

using Poly = std::array<std::uint16_t, kN>;
using PolyVec = std::array<Poly, kK>;

inline std::uint16_t add_mod(std::uint16_t a, std::uint16_t b) noexcept {
    const std::uint32_t s = static_cast<std::uint32_t>(a) + b;
    const std::uint32_t d = s - kQ;
    const std::uint32_t mask = 0u - (d >> 31);
    return static_cast<std::uint16_t>((s & mask) | (d & ~mask));
}

inline std::uint16_t sub_mod(std::uint16_t a, std::uint16_t b) noexcept {
    const std::uint32_t d = static_cast<std::uint32_t>(a) - b;
    const std::uint32_t mask = 0u - (d >> 31);
    return static_cast<std::uint16_t>(d + (kQ & mask));
}

// Constant-time Barrett reduction for x in [0, kQ*kQ] (<= 11,082,241) using floor((x * 20642682) / 2^36)?
// Wait: 2^26 / 3329 = 20158.95 -> for x <= 11,082,241, use M = floor(2^36 / 3329) = 20642681.
// Check max error of q_est = (x * 20642678ULL) >> 36: x <= 1.1e7 < 2^24, fractional error < 1e-7 * 1.1e7 / 3329 < 1,
// so r = x - q_est * kQ is guaranteed in [0, 2*kQ - 1]! One conditional subtract guarantees [0, kQ - 1].
inline std::uint16_t barrett_u32(std::uint32_t x) noexcept {
    const std::uint64_t q_est = (static_cast<std::uint64_t>(x) * 20642678ULL) >> 36;
    const std::uint32_t r = x - static_cast<std::uint32_t>(q_est) * kQ;
    const std::uint32_t d = r - kQ;
    const std::uint32_t mask = 0u - (d >> 31);
    return static_cast<std::uint16_t>((r & mask) | (d & ~mask));
}

inline std::uint16_t mul_mod(std::uint16_t a, std::uint16_t b) noexcept {
    return barrett_u32(static_cast<std::uint32_t>(a) * static_cast<std::uint32_t>(b));
}

std::uint8_t bitrev7(std::uint8_t x) noexcept {
    std::uint8_t r = 0;
    for (int i = 0; i < 7; ++i) r = static_cast<std::uint8_t>((r << 1) | ((x >> i) & 1u));
    return r;
}

std::uint16_t pow_mod_public(std::uint16_t base, int exp) noexcept {
    std::uint32_t res = 1;
    std::uint32_t b = base;
    for (int e = exp; e > 0; e >>= 1) {
        if (e & 1) res = (res * b) % kQ;
        b = (b * b) % kQ;
    }
    return static_cast<std::uint16_t>(res);
}

struct Tables {
    std::array<std::uint16_t, 128> zetas{};
    std::array<std::uint16_t, 128> gammas{};
    Tables() {
        for (int i = 0; i < 128; ++i) {
            const int br = bitrev7(static_cast<std::uint8_t>(i));
            zetas[i] = pow_mod_public(17, br);
            gammas[i] = pow_mod_public(17, 2 * br + 1);
        }
    }
};

const Tables& tables() {
    static const Tables t;
    return t;
}

void ntt(Poly& f) {
    const auto& z = tables().zetas;
    std::size_t k = 1;
    for (std::size_t len = 128; len >= 2; len >>= 1) {
        for (std::size_t start = 0; start < 256; start += 2 * len) {
            const std::uint16_t zeta = z[k++];
            for (std::size_t j = start; j < start + len; ++j) {
                const std::uint16_t t = mul_mod(zeta, f[j + len]);
                f[j + len] = sub_mod(f[j], t);
                f[j] = add_mod(f[j], t);
            }
        }
    }
}

void inv_ntt(Poly& f) {
    const auto& z = tables().zetas;
    std::size_t k = 127;
    for (std::size_t len = 2; len <= 128; len <<= 1) {
        for (std::size_t start = 0; start < 256; start += 2 * len) {
            const std::uint16_t zeta = z[k--];
            for (std::size_t j = start; j < start + len; ++j) {
                const std::uint16_t t = f[j];
                f[j] = add_mod(t, f[j + len]);
                f[j + len] = mul_mod(zeta, sub_mod(f[j + len], t));
            }
        }
    }
    for (std::size_t j = 0; j < 256; ++j) f[j] = mul_mod(f[j], static_cast<std::uint16_t>(kInv128));
}

Poly multiply_ntts(const Poly& f, const Poly& g) {
    const auto& gam = tables().gammas;
    Poly h{};
    for (std::size_t i = 0; i < 128; ++i) {
        const std::uint16_t a0 = f[2 * i], a1 = f[2 * i + 1];
        const std::uint16_t b0 = g[2 * i], b1 = g[2 * i + 1];
        const std::uint16_t a1b1 = mul_mod(a1, b1);
        h[2 * i] = add_mod(mul_mod(a0, b0), mul_mod(a1b1, gam[i]));
        h[2 * i + 1] = add_mod(mul_mod(a0, b1), mul_mod(a1, b0));
    }
    return h;
}

void poly_add(Poly& dst, const Poly& src) {
    for (int i = 0; i < kN; ++i) dst[i] = add_mod(dst[i], src[i]);
}

void poly_sub(Poly& dst, const Poly& src) {
    for (int i = 0; i < kN; ++i) dst[i] = sub_mod(dst[i], src[i]);
}

// Constant-time compress_d(x) = round(2^d / q * x) mod 2^d for d <= 10.
std::uint16_t compress_d(std::uint16_t x, int d) noexcept {
    const std::uint64_t num = (static_cast<std::uint64_t>(x) << d) + 1664ULL;
    const std::uint64_t q_val = (num * 20642682ULL) >> 36;
    return static_cast<std::uint16_t>(q_val & ((1ULL << d) - 1ULL));
}

std::uint16_t decompress_d(std::uint16_t y, int d) noexcept {
    const std::uint32_t num = static_cast<std::uint32_t>(y) * kQ + (1u << (d - 1));
    return static_cast<std::uint16_t>(num >> d);
}

void byte_encode(const Poly& f, int d, std::uint8_t* out) {
    std::uint32_t acc = 0;
    int bits = 0;
    std::size_t pos = 0;
    const std::uint32_t mask = (1u << d) - 1u;
    for (int i = 0; i < kN; ++i) {
        acc |= static_cast<std::uint32_t>(f[i] & mask) << bits;
        bits += d;
        while (bits >= 8) {
            out[pos++] = static_cast<std::uint8_t>(acc & 0xFFu);
            acc >>= 8;
            bits -= 8;
        }
    }
}

void byte_decode(const std::uint8_t* in, int d, Poly& f) {
    std::uint32_t acc = 0;
    int bits = 0;
    std::size_t pos = 0;
    const std::uint32_t mask = (1u << d) - 1u;
    for (int i = 0; i < kN; ++i) {
        while (bits < d) {
            acc |= static_cast<std::uint32_t>(in[pos++]) << bits;
            bits += 8;
        }
        f[i] = static_cast<std::uint16_t>(acc & mask);
        acc >>= d;
        bits -= d;
    }
}

Poly sample_ntt(const std::uint8_t rho[32], std::uint8_t i_idx, std::uint8_t j_idx) {
    // Public matrix sampling (rho, j, i)
    ShakeState st(168, 0x1F);
    st.absorb(rho, 32);
    const std::uint8_t coords[2] = {j_idx, i_idx};
    st.absorb(coords, 2);
    st.finalize();
    Poly a{};
    int cnt = 0;
    std::uint8_t buf[3]{};
    while (cnt < kN) {
        st.squeeze(buf, 3);
        const std::uint16_t d1 = static_cast<std::uint16_t>(buf[0] | ((buf[1] & 0x0Fu) << 8));
        const std::uint16_t d2 = static_cast<std::uint16_t>((buf[1] >> 4) | (static_cast<std::uint16_t>(buf[2]) << 4));
        if (d1 < kQ) a[cnt++] = d1;
        if (d2 < kQ && cnt < kN) a[cnt++] = d2;
    }
    return a;
}

Poly sample_poly_cbd2(const std::uint8_t* buf) {
    // eta = 2: 128 bytes = 256 pairs of 2-bit sums
    Poly f{};
    for (int i = 0; i < 256; ++i) {
        const std::uint8_t byte = buf[i / 2];
        const int shift = (i & 1) * 4;
        const std::uint16_t x = static_cast<std::uint16_t>(((byte >> shift) & 1u) + ((byte >> (shift + 1)) & 1u));
        const std::uint16_t y = static_cast<std::uint16_t>(((byte >> (shift + 2)) & 1u) + ((byte >> (shift + 3)) & 1u));
        f[i] = sub_mod(x, y);
    }
    return f;
}

Poly prf_cbd2(const std::uint8_t sigma[32], std::uint8_t n_byte) {
    std::uint8_t in[33];
    std::memcpy(in, sigma, 32);
    in[32] = n_byte;
    std::uint8_t out[128]{};
    shake256(in, sizeof(in), out, sizeof(out));
    Poly p = sample_poly_cbd2(out);
    wipe_memory(in, sizeof(in));
    wipe_memory(out, sizeof(out));
    return p;
}

void kpke_encrypt(const std::uint8_t* ek, const std::uint8_t m[32], const std::uint8_t r[32],
                  std::uint8_t* ct_out) {
    PolyVec t_hat{};
    for (int i = 0; i < kK; ++i) byte_decode(ek + i * 384, 12, t_hat[i]);
    const std::uint8_t* rho = ek + 384 * kK;

    PolyVec y{};
    std::uint8_t n_ctr = 0;
    for (int i = 0; i < kK; ++i) {
        y[i] = prf_cbd2(r, n_ctr++);
        ntt(y[i]);
    }
    PolyVec e1{};
    for (int i = 0; i < kK; ++i) e1[i] = prf_cbd2(r, n_ctr++);
    Poly e2 = prf_cbd2(r, n_ctr++);

    PolyVec u{};
    for (int i = 0; i < kK; ++i) {
        for (int j = 0; j < kK; ++j) {
            // A^T[i][j] == A[j][i] -> sample_ntt(rho, row=j, col=i) -> coords {i, j}
            const Poly aji = sample_ntt(rho, static_cast<std::uint8_t>(j), static_cast<std::uint8_t>(i));
            poly_add(u[i], multiply_ntts(aji, y[j]));
        }
        inv_ntt(u[i]);
        poly_add(u[i], e1[i]);
    }

    Poly v{};
    for (int i = 0; i < kK; ++i) poly_add(v, multiply_ntts(t_hat[i], y[i]));
    inv_ntt(v);
    poly_add(v, e2);

    Poly mu{};
    for (int i = 0; i < 32; ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint16_t bit_val = static_cast<std::uint16_t>((m[i] >> bit) & 1u);
            mu[8 * i + bit] = decompress_d(bit_val, 1);
        }
    }
    poly_add(v, mu);

    for (int i = 0; i < kK; ++i) {
        Poly uc{};
        for (int c = 0; c < kN; ++c) uc[c] = compress_d(u[i][c], 10);
        byte_encode(uc, 10, ct_out + i * 320);
    }
    Poly vc{};
    for (int c = 0; c < kN; ++c) vc[c] = compress_d(v[c], 4);
    byte_encode(vc, 4, ct_out + kK * 320);

    wipe_memory(&y, sizeof(y));
    wipe_memory(&e1, sizeof(e1));
    wipe_memory(&e2, sizeof(e2));
    wipe_memory(&mu, sizeof(mu));
}

} // namespace

bool mlkem768_validate_ek(const std::uint8_t* ek, std::size_t ek_len) {
    if (!ek || ek_len != kMlKem768EkBytes) return false;
    Poly p{};
    for (int i = 0; i < kK; ++i) {
        byte_decode(ek + i * 384, 12, p);
        for (int c = 0; c < kN; ++c) {
            if (p[c] >= kQ) return false;
        }
    }
    return true;
}

bool mlkem768_keygen_from_seed(const std::uint8_t d[32], const std::uint8_t z[32],
                               std::vector<std::uint8_t>& ek_out, SecretBytes& dk_out) {
    if (!d || !z) return false;
    std::uint8_t g_in[33];
    std::memcpy(g_in, d, 32);
    g_in[32] = static_cast<std::uint8_t>(kK);
    auto g = sha3_512(g_in, sizeof(g_in));
    wipe_memory(g_in, sizeof(g_in));

    const std::uint8_t* rho = g.data();
    const std::uint8_t* sigma = g.data() + 32;

    PolyVec s{}, e{};
    std::uint8_t n_ctr = 0;
    for (int i = 0; i < kK; ++i) {
        s[i] = prf_cbd2(sigma, n_ctr++);
        ntt(s[i]);
    }
    for (int i = 0; i < kK; ++i) {
        e[i] = prf_cbd2(sigma, n_ctr++);
        ntt(e[i]);
    }

    PolyVec t{};
    for (int i = 0; i < kK; ++i) {
        for (int j = 0; j < kK; ++j) {
            const Poly aij = sample_ntt(rho, static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(j));
            poly_add(t[i], multiply_ntts(aij, s[j]));
        }
        poly_add(t[i], e[i]);
    }

    ek_out.resize(kMlKem768EkBytes);
    for (int i = 0; i < kK; ++i) byte_encode(t[i], 12, ek_out.data() + i * 384);
    std::memcpy(ek_out.data() + kK * 384, rho, 32);

    const auto h_ek = sha3_256(ek_out.data(), ek_out.size());
    dk_out.resize(kMlKem768DkBytes);
    std::uint8_t* p_dk = dk_out.data();
    for (int i = 0; i < kK; ++i) byte_encode(s[i], 12, p_dk + i * 384);
    std::memcpy(p_dk + 1152, ek_out.data(), kMlKem768EkBytes);
    std::memcpy(p_dk + 1152 + kMlKem768EkBytes, h_ek.data(), 32);
    std::memcpy(p_dk + 1152 + kMlKem768EkBytes + 32, z, 32);

    wipe_memory(g.data(), g.size());
    wipe_memory(&s, sizeof(s));
    wipe_memory(&e, sizeof(e));
    return true;
}

bool mlkem768_keygen(std::vector<std::uint8_t>& ek_out, SecretBytes& dk_out) {
    SecretBytes seed(64);
    if (!random_bytes(seed.data(), 64)) return false;
    return mlkem768_keygen_from_seed(seed.data(), seed.data() + 32, ek_out, dk_out);
}

bool mlkem768_encaps_deterministic(const std::uint8_t* ek, std::size_t ek_len, const std::uint8_t m[32],
                                   std::vector<std::uint8_t>& ct_out, SecretBytes& ss_out) {
    if (!m || !mlkem768_validate_ek(ek, ek_len)) return false;
    const auto h_ek = sha3_256(ek, ek_len);
    std::uint8_t g_in[64];
    std::memcpy(g_in, m, 32);
    std::memcpy(g_in + 32, h_ek.data(), 32);
    auto g = sha3_512(g_in, sizeof(g_in));
    wipe_memory(g_in, sizeof(g_in));

    ct_out.resize(kMlKem768CtBytes);
    kpke_encrypt(ek, m, g.data() + 32, ct_out.data());
    ss_out.assign(g.data(), 32);
    wipe_memory(g.data(), g.size());
    return true;
}

bool mlkem768_encaps(const std::uint8_t* ek, std::size_t ek_len,
                     std::vector<std::uint8_t>& ct_out, SecretBytes& ss_out) {
    SecretBytes m(32);
    if (!random_bytes(m.data(), 32)) return false;
    return mlkem768_encaps_deterministic(ek, ek_len, m.data(), ct_out, ss_out);
}

bool mlkem768_decaps(const std::uint8_t* dk, std::size_t dk_len,
                     const std::uint8_t* ct, std::size_t ct_len, SecretBytes& ss_out) {
    if (!dk || dk_len != kMlKem768DkBytes || !ct || ct_len != kMlKem768CtBytes) return false;
    const std::uint8_t* ek = dk + 1152;
    const std::uint8_t* h_ek = dk + 1152 + kMlKem768EkBytes;
    const std::uint8_t* z = dk + 1152 + kMlKem768EkBytes + 32;
    // FIPS 203 section 7.3 decapsulation input check: the dk's stored H(ek) must be the hash of its embedded ek. A dk
    // that fails it is corrupt (or spliced from two keys), and decapsulating with it re-encrypts under the wrong key.
    const auto h_check = sha3_256(ek, kMlKem768EkBytes);
    if (!ct_equal(h_check.data(), h_ek, 32)) {
        ss_out.clear();
        return false;
    }

    PolyVec s_hat{};
    for (int i = 0; i < kK; ++i) byte_decode(dk + i * 384, 12, s_hat[i]);

    PolyVec u{};
    for (int i = 0; i < kK; ++i) {
        Poly uc{};
        byte_decode(ct + i * 320, 10, uc);
        for (int c = 0; c < kN; ++c) u[i][c] = decompress_d(uc[c], 10);
        ntt(u[i]);
    }
    Poly vc{}, v{};
    byte_decode(ct + kK * 320, 4, vc);
    for (int c = 0; c < kN; ++c) v[c] = decompress_d(vc[c], 4);

    Poly w{};
    for (int i = 0; i < kK; ++i) poly_add(w, multiply_ntts(s_hat[i], u[i]));
    inv_ntt(w);
    poly_sub(v, w);

    std::uint8_t m_prime[32]{};
    for (int c = 0; c < kN; ++c) {
        const std::uint16_t bit = compress_d(v[c], 1);
        m_prime[c >> 3] |= static_cast<std::uint8_t>(bit << (c & 7));
    }

    std::uint8_t g_in[64];
    std::memcpy(g_in, m_prime, 32);
    std::memcpy(g_in + 32, h_ek, 32);
    auto g = sha3_512(g_in, sizeof(g_in));
    wipe_memory(g_in, sizeof(g_in));

    std::vector<std::uint8_t> ct_prime(kMlKem768CtBytes);
    kpke_encrypt(ek, m_prime, g.data() + 32, ct_prime.data());

    std::vector<std::uint8_t> j_in(32 + kMlKem768CtBytes);
    std::memcpy(j_in.data(), z, 32);
    std::memcpy(j_in.data() + 32, ct, kMlKem768CtBytes);
    std::uint8_t k_bar[32]{};
    shake256(j_in.data(), j_in.size(), k_bar, 32);

    const bool match = ct_equal(ct, ct_prime.data(), kMlKem768CtBytes);
    ss_out.resize(32);
    ct_select(ss_out.data(), g.data(), k_bar, 32, match);

    wipe_memory(&s_hat, sizeof(s_hat));
    wipe_memory(m_prime, sizeof(m_prime));
    wipe_memory(g.data(), g.size());
    wipe_memory(k_bar, sizeof(k_bar));
    wipe_memory(j_in.data(), j_in.size());
    return true;
}

} // namespace nexus::app::vault::crypto
