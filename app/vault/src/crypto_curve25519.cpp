#include "nexus/vault/crypto.h"

#include <array>
#include <cstring>

namespace nexus::app::vault::crypto {
namespace {

using gf = std::int64_t[16];

inline std::int64_t floor_div_65536(std::int64_t x) noexcept {
    constexpr std::int64_t kBias = std::int64_t{1} << 44;
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(x + kBias)) >> 16) - (std::int64_t{1} << 28);
}

void gf_copy(gf o, const gf a) {
    for (int i = 0; i < 16; ++i) o[i] = a[i];
}

void gf_add(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void gf_sub(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += 65536;
        const std::int64_t c = floor_div_65536(o[i]);
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

void sel25519(gf p, gf q, int b) {
    const std::int64_t c = ~(static_cast<std::int64_t>(b) - 1);
    for (int i = 0; i < 16; ++i) {
        const std::int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void gf_mul(gf o, const gf a, const gf b) {
    std::int64_t t[31]{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) t[i + j] += a[i] * b[j];
    }
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    car25519(o);
    car25519(o);
}

void gf_sq(gf o, const gf a) { gf_mul(o, a, a); }

void inv25519(gf o, const gf i) {
    gf c;
    gf_copy(c, i);
    for (int a = 253; a >= 0; --a) {
        gf_sq(c, c);
        if (a != 2 && a != 4) gf_mul(c, c, i);
    }
    gf_copy(o, c);
}

void unpack25519(gf o, const std::uint8_t n[32]) {
    for (int i = 0; i < 16; ++i) o[i] = n[2 * i] + (static_cast<std::int64_t>(n[2 * i + 1]) << 8);
    o[15] &= 0x7fff;
}

void pack25519(std::uint8_t o[32], const gf n) {
    gf m, t;
    gf_copy(t, n);
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - static_cast<std::int64_t>(static_cast<std::uint64_t>(m[i - 1]) >> 63);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - static_cast<std::int64_t>(static_cast<std::uint64_t>(m[14]) >> 63);
        const int b = static_cast<int>(static_cast<std::uint64_t>(m[15]) >> 63);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<std::uint8_t>(t[i] & 0xff);
        o[2 * i + 1] = static_cast<std::uint8_t>(t[i] >> 8);
    }
}

void pow2523(gf o, const gf i) {
    gf c;
    gf_copy(c, i);
    for (int a = 250; a >= 0; --a) {
        gf_sq(c, c);
        if (a != 1) gf_mul(c, c, i);
    }
    gf_copy(o, c);
}

int neq25519(const gf a, const gf b) {
    std::uint8_t c[32], d[32];
    pack25519(c, a);
    pack25519(d, b);
    return ct_equal(c, d, 32) ? 0 : 1;
}

int par25519(const gf a) {
    std::uint8_t d[32];
    pack25519(d, a);
    return d[0] & 1;
}

const gf kGf0 = {0};
const gf kGf1 = {1};
const gf k121665 = {0xdb41, 1};
const gf kD = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
               0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
const gf kD2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
const gf kX = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
               0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
const gf kY = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
               0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};
const gf kI = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
               0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};

void ed_add(gf p[4], gf q[4]) {
    gf a, b, c, d, t, e, f, g, h;
    gf_sub(a, p[1], p[0]);
    gf_sub(t, q[1], q[0]);
    gf_mul(a, a, t);
    gf_add(b, p[0], p[1]);
    gf_add(t, q[0], q[1]);
    gf_mul(b, b, t);
    gf_mul(c, p[3], q[3]);
    gf_mul(c, c, kD2);
    gf_mul(d, p[2], q[2]);
    gf_add(d, d, d);
    gf_sub(e, b, a);
    gf_sub(f, d, c);
    gf_add(g, d, c);
    gf_add(h, b, a);
    gf_mul(p[0], e, f);
    gf_mul(p[1], h, g);
    gf_mul(p[2], g, f);
    gf_mul(p[3], e, h);
}

void ed_cswap(gf p[4], gf q[4], std::uint8_t b) {
    for (int i = 0; i < 4; ++i) sel25519(p[i], q[i], b);
}

void ed_pack(std::uint8_t r[32], gf p[4]) {
    gf tx, ty, zi;
    inv25519(zi, p[2]);
    gf_mul(tx, p[0], zi);
    gf_mul(ty, p[1], zi);
    pack25519(r, ty);
    r[31] ^= static_cast<std::uint8_t>(par25519(tx) << 7);
}

void ed_scalarmult(gf p[4], gf q[4], const std::uint8_t* s) {
    gf_copy(p[0], kGf0);
    gf_copy(p[1], kGf1);
    gf_copy(p[2], kGf1);
    gf_copy(p[3], kGf0);
    for (int i = 255; i >= 0; --i) {
        const std::uint8_t b = static_cast<std::uint8_t>((s[i / 8] >> (i & 7)) & 1u);
        ed_cswap(p, q, b);
        ed_add(q, p);
        ed_add(p, p);
        ed_cswap(p, q, b);
    }
}

void ed_scalarbase(gf p[4], const std::uint8_t* s) {
    gf q[4];
    gf_copy(q[0], kX);
    gf_copy(q[1], kY);
    gf_copy(q[2], kGf1);
    gf_mul(q[3], kX, kY);
    ed_scalarmult(p, q, s);
}

bool ed_point_canonical_ok(const std::uint8_t p[32]) noexcept {
    unsigned eq_hi = ((static_cast<unsigned>(p[31] & 0x7fu) ^ 0x7fu) - 1u) >> 31;
    for (int i = 1; i < 31; ++i) {
        eq_hi &= ((static_cast<unsigned>(p[i]) ^ 0xffu) - 1u) >> 31;
    }
    const unsigned ge_p = eq_hi & ((0xecu - static_cast<unsigned>(p[0])) >> 31);
    static constexpr std::uint8_t kNegZero[32] = {
        1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x80u
    };
    static constexpr std::uint8_t kNegM1[32] = {
        0xecu,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff
    };
    const unsigned is_neg0 = ct_equal(p, kNegZero, 32) ? 1u : 0u;
    const unsigned is_negm1 = ct_equal(p, kNegM1, 32) ? 1u : 0u;
    return (ge_p | is_neg0 | is_negm1) == 0u;
}

bool ed_point_is_small_order(const std::uint8_t p[32]) noexcept {
    static constexpr std::uint8_t kTorsion[8][32] = {
        {0x01,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x00},
        {0xec,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
         0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x7f},
        {0x00,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x00},
        {0x00,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x80},
        {0x26,0xe8,0x95,0x8f,0xc2,0xb2,0x27,0xb0,0x45,0xc3,0xf4,0x89,0xf2,0xef,0x98,0xf0,
         0xd5,0xdf,0xac,0x05,0xd3,0xc6,0x33,0x39,0xb1,0x38,0x02,0x88,0x6d,0x53,0xfc,0x85},
        {0xc7,0x17,0x6a,0x70,0x3d,0x4d,0xd8,0x4f,0xba,0x3c,0x0b,0x76,0x0d,0x10,0x67,0x0f,
         0x2a,0x20,0x53,0xfa,0x2c,0x39,0xcc,0xc6,0x4e,0xc7,0xfd,0x77,0x92,0xac,0x03,0xfa},
        {0x26,0xe8,0x95,0x8f,0xc2,0xb2,0x27,0xb0,0x45,0xc3,0xf4,0x89,0xf2,0xef,0x98,0xf0,
         0xd5,0xdf,0xac,0x05,0xd3,0xc6,0x33,0x39,0xb1,0x38,0x02,0x88,0x6d,0x53,0xfc,0x05},
        {0xc7,0x17,0x6a,0x70,0x3d,0x4d,0xd8,0x4f,0xba,0x3c,0x0b,0x76,0x0d,0x10,0x67,0x0f,
         0x2a,0x20,0x53,0xfa,0x2c,0x39,0xcc,0xc6,0x4e,0xc7,0xfd,0x77,0x92,0xac,0x03,0x7a},
    };
    unsigned hit = 0u;
    for (const auto& t : kTorsion) hit |= ct_equal(p, t, 32) ? 1u : 0u;
    return hit != 0u;
}

int ed_unpackneg(gf r[4], const std::uint8_t p[32]) {
    if (!ed_point_canonical_ok(p)) return -1;
    gf t, chk, num, den, den2, den4, den6;
    gf_copy(r[2], kGf1);
    unpack25519(r[1], p);
    gf_sq(num, r[1]);
    gf_mul(den, num, kD);
    gf_sub(num, num, r[2]);
    gf_add(den, r[2], den);

    gf_sq(den2, den);
    gf_sq(den4, den2);
    gf_mul(den6, den4, den2);
    gf_mul(t, den6, num);
    gf_mul(t, t, den);

    pow2523(t, t);
    gf_mul(t, t, num);
    gf_mul(t, t, den);
    gf_mul(t, t, den);
    gf_mul(r[0], t, den);

    gf_sq(chk, r[0]);
    gf_mul(chk, chk, den);
    if (neq25519(chk, num)) gf_mul(r[0], r[0], kI);
    gf_sq(chk, r[0]);
    gf_mul(chk, chk, den);
    if (neq25519(chk, num)) return -1;

    if (par25519(r[0]) == (p[31] >> 7)) gf_sub(r[0], kGf0, r[0]);
    gf_mul(r[3], r[0], r[1]);
    return 0;
}

constexpr std::uint8_t kEdL[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
};


inline std::int64_t floor_div_16(std::int64_t x) noexcept {
    constexpr std::int64_t kBias = std::int64_t{1} << 44;
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(x + kBias)) >> 4) - (std::int64_t{1} << 40);
}

inline std::int64_t floor_div_256(std::int64_t x) noexcept {
    constexpr std::int64_t kBias = std::int64_t{1} << 44;
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(x + kBias)) >> 8) - (std::int64_t{1} << 36);
}

void sc_modL(std::uint8_t* r, std::int64_t x[64]) {
    for (int i = 63; i >= 32; --i) {
        std::int64_t carry = 0;
        int j = i - 32;
        for (; j < i - 12; ++j) {
            x[j] += carry - 16 * x[i] * static_cast<std::int64_t>(kEdL[j - (i - 32)]);
            carry = floor_div_256(x[j] + 128);
            x[j] -= carry * 256;
        }
        x[j] += carry;
        x[i] = 0;
    }
    std::int64_t carry = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += carry - floor_div_16(x[31]) * static_cast<std::int64_t>(kEdL[j]);
        carry = floor_div_256(x[j]);
        x[j] -= carry * 256;
    }
    for (int j = 0; j < 32; ++j) x[j] -= carry * static_cast<std::int64_t>(kEdL[j]);
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += floor_div_256(x[i]);
        r[i] = static_cast<std::uint8_t>(x[i] & 0xff);
    }
}

void sc_reduce(std::uint8_t r[64]) {
    std::int64_t x[64];
    for (int i = 0; i < 64; ++i) x[i] = r[i];
    for (int i = 0; i < 64; ++i) r[i] = 0;
    sc_modL(r, x);
    wipe_memory(x, sizeof(x));
}

bool sc_is_canonical(const std::uint8_t s[32]) {
    // s < L in little-endian comparison from byte 31 down to 0
    for (int i = 31; i >= 0; --i) {
        if (s[i] < kEdL[i]) return true;
        if (s[i] > kEdL[i]) return false;
    }
    return false; // s == L is NOT canonical
}

bool x25519_raw(const std::uint8_t sk[32], const std::uint8_t pk[32], std::uint8_t out[32]) {
    std::uint8_t z[32];
    std::memcpy(z, sk, 32);
    z[0] &= 248;
    z[31] &= 127;
    z[31] |= 64;

    gf x, a, b, c, d, e, f;
    unpack25519(x, pk);
    for (int i = 0; i < 16; ++i) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        const int r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        gf_add(e, a, c);
        gf_sub(a, a, c);
        gf_add(c, b, d);
        gf_sub(b, b, d);
        gf_sq(d, e);
        gf_sq(f, a);
        gf_mul(a, c, a);
        gf_mul(c, b, e);
        gf_add(e, a, c);
        gf_sub(a, a, c);
        gf_sq(b, a);
        gf_sub(c, d, f);
        gf_mul(a, c, k121665);
        gf_add(a, a, d);
        gf_mul(c, c, a);
        gf_mul(a, d, f);
        gf_mul(d, b, x);
        gf_sq(b, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }
    inv25519(c, c);
    gf_mul(a, a, c);
    pack25519(out, a);
    wipe_memory(z, sizeof(z));
    wipe_memory(x, sizeof(x));
    wipe_memory(a, sizeof(a));
    wipe_memory(b, sizeof(b));
    wipe_memory(c, sizeof(c));
    wipe_memory(d, sizeof(d));
    wipe_memory(e, sizeof(e));
    wipe_memory(f, sizeof(f));
    return true;
}

} // namespace

bool x25519_public_key(const std::uint8_t sk[32], std::uint8_t pk_out[32]) {
    static constexpr std::uint8_t kBase[32] = {9};
    return x25519_raw(sk, kBase, pk_out);
}

bool x25519(const std::uint8_t sk[32], const std::uint8_t pk[32], std::uint8_t ss_out[32]) {
    if (!x25519_raw(sk, pk, ss_out)) return false;
    std::uint8_t nz = 0;
    for (int i = 0; i < 32; ++i) nz |= ss_out[i];
    return nz != 0;
}

void ed25519_public_key(const std::uint8_t seed[32], std::uint8_t pk_out[32]) {
    auto d = sha512(seed, 32);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;
    gf p[4];
    ed_scalarbase(p, d.data());
    ed_pack(pk_out, p);
    wipe_memory(d.data(), d.size());
}

void ed25519_sign(const std::uint8_t seed[32], const std::uint8_t pk[32],
                  const void* msg, std::size_t msg_len, std::uint8_t sig_out[64]) {
    auto d = sha512(seed, 32);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;

    std::vector<std::uint8_t> r_in;
    r_in.reserve(32 + msg_len);
    r_in.insert(r_in.end(), d.begin() + 32, d.end());
    if (msg_len > 0 && msg) {
        const auto* pm = static_cast<const std::uint8_t*>(msg);
        r_in.insert(r_in.end(), pm, pm + msg_len);
    }
    auto r_full = sha512(r_in.data(), r_in.size());
    sc_reduce(r_full.data());

    gf p[4];
    ed_scalarbase(p, r_full.data());
    ed_pack(sig_out, p);

    std::vector<std::uint8_t> k_in;
    k_in.reserve(64 + msg_len);
    k_in.insert(k_in.end(), sig_out, sig_out + 32);
    k_in.insert(k_in.end(), pk, pk + 32);
    if (msg_len > 0 && msg) {
        const auto* pm = static_cast<const std::uint8_t*>(msg);
        k_in.insert(k_in.end(), pm, pm + msg_len);
    }
    auto h = sha512(k_in.data(), k_in.size());
    sc_reduce(h.data());

    std::int64_t x[64]{};
    for (int i = 0; i < 32; ++i) x[i] = r_full[i];
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) x[i + j] += static_cast<std::int64_t>(h[i]) * static_cast<std::int64_t>(d[j]);
    }
    sc_modL(sig_out + 32, x);

    wipe_memory(d.data(), d.size());
    wipe_memory(r_full.data(), r_full.size());
    wipe_memory(h.data(), h.size());
    wipe_memory(r_in.data(), r_in.size());
    wipe_memory(x, sizeof(x));
}

bool ed25519_verify(const std::uint8_t pk[32], const void* msg, std::size_t msg_len,
                    const std::uint8_t sig[64]) {
    if (!sc_is_canonical(sig + 32)) return false;
    if (!ed_point_canonical_ok(sig) || ed_point_is_small_order(sig)) return false;
    if (!ed_point_canonical_ok(pk) || ed_point_is_small_order(pk)) return false;
    gf p[4], q[4];
    if (ed_unpackneg(q, pk) != 0) return false;

    std::vector<std::uint8_t> h_in;
    h_in.reserve(64 + msg_len);
    h_in.insert(h_in.end(), sig, sig + 32);
    h_in.insert(h_in.end(), pk, pk + 32);
    if (msg_len > 0 && msg) {
        const auto* pm = static_cast<const std::uint8_t*>(msg);
        h_in.insert(h_in.end(), pm, pm + msg_len);
    }
    auto h = sha512(h_in.data(), h_in.size());
    sc_reduce(h.data());

    ed_scalarmult(p, q, h.data());
    ed_scalarbase(q, sig + 32);
    ed_add(p, q);
    std::uint8_t t[32]{};
    ed_pack(t, p);
    return ct_equal(sig, t, 32);
}

std::string sha256_fingerprint(const void* data, std::size_t len) {
    auto d = sha256(data, len);
    return "SHA256:" + base64_encode(d.data(), d.size(), false);
}

std::string format_pq_ssh_public_line(const std::vector<std::uint8_t>& combined_pk, std::string_view comment) {
    std::string out(kHybridSshKeyAlg);
    out.push_back(' ');
    out += base64_encode(combined_pk.data(), combined_pk.size(), true);
    if (!comment.empty()) {
        out.push_back(' ');
        out.append(comment.data(), comment.size());
    }
    return out;
}

} // namespace nexus::app::vault::crypto
