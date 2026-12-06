#include "nexus/vault/crypto.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace nexus::app::vault::crypto {
namespace {

inline std::uint32_t load32_le(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}

inline void store32_le(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
    p[2] = static_cast<std::uint8_t>(v >> 16);
    p[3] = static_cast<std::uint8_t>(v >> 24);
}

inline std::uint64_t load64_be(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

inline void store64_be(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
}

inline void store64_le(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}

inline std::uint32_t rotl32(std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

void chacha20_quarter(std::uint32_t& a, std::uint32_t& b, std::uint32_t& c, std::uint32_t& d) {
    a += b; d ^= a; d = rotl32(d, 16);
    c += d; b ^= c; b = rotl32(b, 12);
    a += b; d ^= a; d = rotl32(d, 8);
    c += d; b ^= c; b = rotl32(b, 7);
}

void chacha20_block(const std::uint8_t key[32], std::uint32_t counter, const std::uint8_t nonce[12],
                    std::uint8_t out[64]) {
    std::uint32_t s[16] = {
        0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u,
        load32_le(key + 0),  load32_le(key + 4),  load32_le(key + 8),  load32_le(key + 12),
        load32_le(key + 16), load32_le(key + 20), load32_le(key + 24), load32_le(key + 28),
        counter,             load32_le(nonce + 0), load32_le(nonce + 4), load32_le(nonce + 8),
    };
    std::uint32_t x[16];
    std::memcpy(x, s, sizeof(s));
    for (int i = 0; i < 10; ++i) {
        chacha20_quarter(x[0], x[4], x[8], x[12]);
        chacha20_quarter(x[1], x[5], x[9], x[13]);
        chacha20_quarter(x[2], x[6], x[10], x[14]);
        chacha20_quarter(x[3], x[7], x[11], x[15]);
        chacha20_quarter(x[0], x[5], x[10], x[15]);
        chacha20_quarter(x[1], x[6], x[11], x[12]);
        chacha20_quarter(x[2], x[7], x[8], x[13]);
        chacha20_quarter(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; ++i) store32_le(out + 4 * i, x[i] + s[i]);
    wipe_memory(s, sizeof(s));
    wipe_memory(x, sizeof(x));
}

void chacha20_xor(const std::uint8_t key[32], std::uint32_t counter, const std::uint8_t nonce[12],
                  const std::uint8_t* in, std::uint8_t* out, std::size_t len) {
    std::uint8_t block[64]{};
    std::size_t off = 0;
    while (off < len) {
        chacha20_block(key, counter++, nonce, block);
        const std::size_t take = std::min<std::size_t>(64, len - off);
        for (std::size_t i = 0; i < take; ++i) out[off + i] = static_cast<std::uint8_t>(in[off + i] ^ block[i]);
        off += take;
    }
    wipe_memory(block, sizeof(block));
}

class Poly1305 {
public:
    explicit Poly1305(const std::uint8_t key[32]) {
        const std::uint32_t t0 = load32_le(key + 0) & 0x0ffffffcu;
        const std::uint32_t t1 = load32_le(key + 4) & 0x0ffffffcu;
        const std::uint32_t t2 = load32_le(key + 8) & 0x0ffffffcu;
        const std::uint32_t t3 = load32_le(key + 12) & 0x0ffffffcu;
        // Clamp r according to RFC 8439 §2.5 (top 4 bits of bytes 3,7,11,15 clear; bottom 2 bits of 4,8,12 clear).
        // Mask directly on raw bytes first to match RFC 8439 byte-level clamping strictly.
        std::uint8_t rk[16];
        std::memcpy(rk, key, 16);
        rk[3] &= 15; rk[7] &= 15; rk[11] &= 15; rk[15] &= 15;
        rk[4] &= 252; rk[8] &= 252; rk[12] &= 252;
        const std::uint32_t w0 = load32_le(rk + 0);
        const std::uint32_t w1 = load32_le(rk + 4);
        const std::uint32_t w2 = load32_le(rk + 8);
        const std::uint32_t w3 = load32_le(rk + 12);
        (void)t0; (void)t1; (void)t2; (void)t3;
        r_[0] = w0 & 0x3ffffffu;
        r_[1] = ((w0 >> 26) | (w1 << 6)) & 0x3ffff03u;
        r_[2] = ((w1 >> 20) | (w2 << 12)) & 0x3ffc0ffu;
        r_[3] = ((w2 >> 14) | (w3 << 18)) & 0x3f03fffu;
        r_[4] = (w3 >> 8) & 0x00fffffu;
        for (int i = 0; i < 4; ++i) pad_[i] = load32_le(key + 16 + 4 * i);
        wipe_memory(rk, sizeof(rk));
    }

    ~Poly1305() { wipe_memory(this, sizeof(*this)); }

    void update(const void* data, std::size_t len) {
        if (!data || len == 0) return;
        const auto* p = static_cast<const std::uint8_t*>(data);
        if (used_ > 0) {
            const std::size_t take = std::min(len, 16 - used_);
            std::memcpy(buf_ + used_, p, take);
            used_ += take; p += take; len -= take;
            if (used_ == 16) { block(buf_, false); used_ = 0; }
        }
        while (len >= 16) { block(p, false); p += 16; len -= 16; }
        if (len > 0) { std::memcpy(buf_, p, len); used_ = len; }
    }

    void update_pad16(std::size_t len_mod16) {
        const std::size_t rem = len_mod16 % 16;
        if (rem == 0) return;
        std::uint8_t zeros[16]{};
        update(zeros, 16 - rem);
    }

    void finish(std::uint8_t tag[16]) {
        if (used_ > 0) {
            buf_[used_++] = 1;
            while (used_ < 16) buf_[used_++] = 0;
            block(buf_, true);
        }
        std::uint32_t h0 = h_[0], h1 = h_[1], h2 = h_[2], h3 = h_[3], h4 = h_[4];
        std::uint32_t c = h1 >> 26; h1 &= 0x3ffffffu;
        h2 += c; c = h2 >> 26; h2 &= 0x3ffffffu;
        h3 += c; c = h3 >> 26; h3 &= 0x3ffffffu;
        h4 += c; c = h4 >> 26; h4 &= 0x3ffffffu;
        h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffffu;
        h1 += c;

        std::uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffffu;
        std::uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffffu;
        std::uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffffu;
        std::uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffffu;
        std::uint32_t g4 = h4 + c - (1u << 26);

        const std::uint32_t mask = (g4 >> 31) - 1u; // all 1s when h >= p (g4 MSB == 0)
        g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
        const std::uint32_t nmask = ~mask;
        h0 = (h0 & nmask) | g0;
        h1 = (h1 & nmask) | g1;
        h2 = (h2 & nmask) | g2;
        h3 = (h3 & nmask) | g3;
        h4 = (h4 & nmask) | g4;

        std::uint64_t f = std::uint64_t(h0 | (h1 << 26)) + pad_[0];
        const std::uint32_t o0 = static_cast<std::uint32_t>(f); f >>= 32;
        f += std::uint64_t((h1 >> 6) | (h2 << 20)) + pad_[1];
        const std::uint32_t o1 = static_cast<std::uint32_t>(f); f >>= 32;
        f += std::uint64_t((h2 >> 12) | (h3 << 14)) + pad_[2];
        const std::uint32_t o2 = static_cast<std::uint32_t>(f); f >>= 32;
        f += std::uint64_t((h3 >> 18) | (h4 << 8)) + pad_[3];
        const std::uint32_t o3 = static_cast<std::uint32_t>(f);

        store32_le(tag + 0, o0);
        store32_le(tag + 4, o1);
        store32_le(tag + 8, o2);
        store32_le(tag + 12, o3);
    }

private:
    void block(const std::uint8_t m[16], bool is_final_partial) {
        const std::uint32_t hibit = is_final_partial ? 0u : (1u << 24);
        const std::uint32_t m0 = load32_le(m + 0);
        const std::uint32_t m1 = load32_le(m + 4);
        const std::uint32_t m2 = load32_le(m + 8);
        const std::uint32_t m3 = load32_le(m + 12);

        const std::uint64_t h0 = h_[0] + (m0 & 0x3ffffffu);
        const std::uint64_t h1 = h_[1] + (((m0 >> 26) | (m1 << 6)) & 0x3ffffffu);
        const std::uint64_t h2 = h_[2] + (((m1 >> 20) | (m2 << 12)) & 0x3ffffffu);
        const std::uint64_t h3 = h_[3] + (((m2 >> 14) | (m3 << 18)) & 0x3ffffffu);
        const std::uint64_t h4 = h_[4] + ((m3 >> 8) | hibit);

        const std::uint64_t r0 = r_[0], r1 = r_[1], r2 = r_[2], r3 = r_[3], r4 = r_[4];
        const std::uint64_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;

        const std::uint64_t d0 = h0 * r0 + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1;
        std::uint64_t d1 = h0 * r1 + h1 * r0 + h2 * s4 + h3 * s3 + h4 * s2;
        std::uint64_t d2 = h0 * r2 + h1 * r1 + h2 * r0 + h3 * s4 + h4 * s3;
        std::uint64_t d3 = h0 * r3 + h1 * r2 + h2 * r1 + h3 * r0 + h4 * s4;
        std::uint64_t d4 = h0 * r4 + h1 * r3 + h2 * r2 + h3 * r1 + h4 * r0;

        std::uint64_t c = d0 >> 26; h_[0] = static_cast<std::uint32_t>(d0 & 0x3ffffffu);
        d1 += c; c = d1 >> 26; h_[1] = static_cast<std::uint32_t>(d1 & 0x3ffffffu);
        d2 += c; c = d2 >> 26; h_[2] = static_cast<std::uint32_t>(d2 & 0x3ffffffu);
        d3 += c; c = d3 >> 26; h_[3] = static_cast<std::uint32_t>(d3 & 0x3ffffffu);
        d4 += c; c = d4 >> 26; h_[4] = static_cast<std::uint32_t>(d4 & 0x3ffffffu);
        h_[0] += static_cast<std::uint32_t>(c * 5);
        h_[1] += h_[0] >> 26;
        h_[0] &= 0x3ffffffu;
    }

    std::uint32_t r_[5]{};
    std::uint32_t h_[5]{};
    std::uint32_t pad_[4]{};
    std::uint8_t buf_[16]{};
    std::size_t used_ = 0;
};

// Bit-sliced constant-time AES-256 (16 state bytes represented across 8 uint16_t bitplanes; zero lookup tables).
struct BitsliceBytes {
    std::uint16_t b[8]{};
};

BitsliceBytes gf256_mul_bs(const BitsliceBytes& x, const BitsliceBytes& y) {
    std::uint16_t a[8];
    for (int i = 0; i < 8; ++i) a[i] = x.b[i];
    BitsliceBytes p{};
    for (int bit = 0; bit < 8; ++bit) {
        const std::uint16_t mask = y.b[bit];
        for (int i = 0; i < 8; ++i) p.b[i] ^= static_cast<std::uint16_t>(a[i] & mask);
        const std::uint16_t hi = a[7];
        for (int i = 7; i > 0; --i) a[i] = a[i - 1];
        a[0] = hi;
        // Irreducible polynomial x^8 + x^4 + x^3 + x + 1
        a[1] ^= hi;
        a[3] ^= hi;
        a[4] ^= hi;
    }
    return p;
}

BitsliceBytes gf256_sq_bs(const BitsliceBytes& x) { return gf256_mul_bs(x, x); }

BitsliceBytes sbox_bs(const BitsliceBytes& in) {
    // Compute in^254 via constant-time exponentiation chain:
    // 254 = 2 + 4 + 8 + 16 + 32 + 64 + 128
    const BitsliceBytes x2 = gf256_sq_bs(in);
    const BitsliceBytes x4 = gf256_sq_bs(x2);
    const BitsliceBytes x8 = gf256_sq_bs(x4);
    const BitsliceBytes x16 = gf256_sq_bs(x8);
    const BitsliceBytes x32 = gf256_sq_bs(x16);
    const BitsliceBytes x64 = gf256_sq_bs(x32);
    const BitsliceBytes x128 = gf256_sq_bs(x64);
    BitsliceBytes inv = gf256_mul_bs(x2, x4);
    inv = gf256_mul_bs(inv, x8);
    inv = gf256_mul_bs(inv, x16);
    inv = gf256_mul_bs(inv, x32);
    inv = gf256_mul_bs(inv, x64);
    inv = gf256_mul_bs(inv, x128);
    // AES affine transform: y_i = b_i ^ b_{(i+4)%8} ^ b_{(i+5)%8} ^ b_{(i+6)%8} ^ b_{(i+7)%8} ^ c_i
    static constexpr std::uint8_t kC = 0x63u;
    BitsliceBytes out{};
    for (int i = 0; i < 8; ++i) {
        const std::uint16_t c = ((kC >> i) & 1u) ? 0xFFFFu : 0x0000u;
        out.b[i] = static_cast<std::uint16_t>(inv.b[i] ^ inv.b[(i + 4) & 7] ^ inv.b[(i + 5) & 7] ^
                                              inv.b[(i + 6) & 7] ^ inv.b[(i + 7) & 7] ^ c);
    }
    return out;
}

BitsliceBytes pack_bs(const std::uint8_t state[16]) {
    BitsliceBytes bs{};
    for (int i = 0; i < 16; ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            bs.b[bit] |= static_cast<std::uint16_t>(((state[i] >> bit) & 1u) << i);
        }
    }
    return bs;
}

void unpack_bs(const BitsliceBytes& bs, std::uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) {
        std::uint8_t v = 0;
        for (int bit = 0; bit < 8; ++bit) {
            v |= static_cast<std::uint8_t>(((bs.b[bit] >> i) & 1u) << bit);
        }
        state[i] = v;
    }
}

std::uint8_t sbox_byte(std::uint8_t x) {
    std::uint8_t s[16]{};
    s[0] = x;
    const BitsliceBytes out = sbox_bs(pack_bs(s));
    std::uint8_t r[16]{};
    unpack_bs(out, r);
    return r[0];
}

struct Aes256Key {
    std::uint8_t rk[15][16]{};

    explicit Aes256Key(const std::uint8_t key[32]) {
        std::uint8_t w[60][4]{};
        for (int i = 0; i < 8; ++i) std::memcpy(w[i], key + 4 * i, 4);
        std::uint8_t rcon = 1;
        for (int i = 8; i < 60; ++i) {
            std::uint8_t t[4];
            std::memcpy(t, w[i - 1], 4);
            if (i % 8 == 0) {
                const std::uint8_t rot[4] = {t[1], t[2], t[3], t[0]};
                for (int j = 0; j < 4; ++j) t[j] = sbox_byte(rot[j]);
                t[0] ^= rcon;
                rcon = static_cast<std::uint8_t>((rcon << 1) ^ ((rcon & 0x80u) ? 0x1bu : 0u));
            } else if (i % 8 == 4) {
                for (int j = 0; j < 4; ++j) t[j] = sbox_byte(t[j]);
            }
            for (int j = 0; j < 4; ++j) w[i][j] = static_cast<std::uint8_t>(w[i - 8][j] ^ t[j]);
        }
        for (int r = 0; r < 15; ++r) {
            for (int c = 0; c < 4; ++c) std::memcpy(rk[r] + 4 * c, w[4 * r + c], 4);
        }
        wipe_memory(w, sizeof(w));
    }

    ~Aes256Key() { wipe_memory(this, sizeof(*this)); }

    void encrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const {
        std::uint8_t st[16];
        for (int i = 0; i < 16; ++i) st[i] = static_cast<std::uint8_t>(in[i] ^ rk[0][i]);

        for (int r = 1; r <= 14; ++r) {
            BitsliceBytes bs = sbox_bs(pack_bs(st));
            // ShiftRows in bit-sliced representation on column-major 4x4 state:
            // index = row + 4 * col; new_col = (col - row) mod 4
            std::uint8_t s[16];
            unpack_bs(bs, s);
            const std::uint8_t sr[16] = {
                s[0], s[5],  s[10], s[15],
                s[4], s[9],  s[14], s[3],
                s[8], s[13], s[2],  s[7],
                s[12], s[1], s[6],  s[11],
            };
            if (r < 14) {
                // MixColumns constant-time xtime without table lookups
                auto xtime = [](std::uint8_t x) -> std::uint8_t {
                    const std::uint8_t mask = static_cast<std::uint8_t>(-static_cast<int>((x >> 7) & 1u));
                    return static_cast<std::uint8_t>((x << 1) ^ (0x1bu & mask));
                };
                for (int c = 0; c < 4; ++c) {
                    const std::uint8_t a0 = sr[4 * c + 0], a1 = sr[4 * c + 1], a2 = sr[4 * c + 2], a3 = sr[4 * c + 3];
                    const std::uint8_t t = static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
                    st[4 * c + 0] = static_cast<std::uint8_t>(a0 ^ t ^ xtime(a0 ^ a1));
                    st[4 * c + 1] = static_cast<std::uint8_t>(a1 ^ t ^ xtime(a1 ^ a2));
                    st[4 * c + 2] = static_cast<std::uint8_t>(a2 ^ t ^ xtime(a2 ^ a3));
                    st[4 * c + 3] = static_cast<std::uint8_t>(a3 ^ t ^ xtime(a3 ^ a0));
                }
            } else {
                std::memcpy(st, sr, 16);
            }
            for (int i = 0; i < 16; ++i) st[i] ^= rk[r][i];
        }
        std::memcpy(out, st, 16);
        wipe_memory(st, sizeof(st));
    }
};

// Constant-time GF(2^128) multiplication (NIST SP 800-38D §6.3)
void ghash_mul(const std::uint8_t h[16], const std::uint8_t x[16], std::uint8_t out[16]) {
    std::uint64_t z0 = 0, z1 = 0;
    std::uint64_t v0 = load64_be(x);
    std::uint64_t v1 = load64_be(x + 8);
    for (int i = 0; i < 128; ++i) {
        const std::uint64_t bit = (h[i / 8] >> (7 - (i % 8))) & 1ULL;
        const std::uint64_t mask = 0ULL - bit;
        z0 ^= v0 & mask;
        z1 ^= v1 & mask;
        const std::uint64_t lsb = v1 & 1ULL;
        const std::uint64_t rmask = 0ULL - lsb;
        v1 = (v1 >> 1) | ((v0 & 1ULL) << 63);
        v0 >>= 1;
        v0 ^= 0xe100000000000000ULL & rmask;
    }
    store64_be(out, z0);
    store64_be(out + 8, z1);
}

void ghash_update_padded(const std::uint8_t h[16], std::uint8_t acc[16], const std::uint8_t* data, std::size_t len) {
    std::size_t off = 0;
    while (off + 16 <= len) {
        for (int i = 0; i < 16; ++i) acc[i] ^= data[off + i];
        ghash_mul(h, acc, acc);
        off += 16;
    }
    if (off < len) {
        std::uint8_t blk[16]{};
        std::memcpy(blk, data + off, len - off);
        for (int i = 0; i < 16; ++i) acc[i] ^= blk[i];
        ghash_mul(h, acc, acc);
    }
}

void compute_j0(const Aes256Key& aes, const std::uint8_t h[16], const std::uint8_t* iv, std::size_t iv_len,
                std::uint8_t j0[16]) {
    (void)aes;
    if (iv_len == 12) {
        std::memcpy(j0, iv, 12);
        j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    } else {
        std::memset(j0, 0, 16);
        ghash_update_padded(h, j0, iv, iv_len);
        std::uint8_t len_blk[16]{};
        store64_be(len_blk + 8, static_cast<std::uint64_t>(iv_len) * 8ULL);
        ghash_update_padded(h, j0, len_blk, 16);
    }
}

void inc32(std::uint8_t ctr[16]) {
    std::uint32_t v = (std::uint32_t(ctr[12]) << 24) | (std::uint32_t(ctr[13]) << 16) |
                      (std::uint32_t(ctr[14]) << 8) | std::uint32_t(ctr[15]);
    ++v;
    ctr[12] = static_cast<std::uint8_t>(v >> 24);
    ctr[13] = static_cast<std::uint8_t>(v >> 16);
    ctr[14] = static_cast<std::uint8_t>(v >> 8);
    ctr[15] = static_cast<std::uint8_t>(v);
}

void gctr(const Aes256Key& aes, const std::uint8_t icb[16], const std::uint8_t* in, std::uint8_t* out,
          std::size_t len) {
    if (len == 0) return;
    std::uint8_t cb[16];
    std::memcpy(cb, icb, 16);
    std::uint8_t enc[16]{};
    std::size_t off = 0;
    while (off < len) {
        aes.encrypt_block(cb, enc);
        inc32(cb);
        const std::size_t take = std::min<std::size_t>(16, len - off);
        for (std::size_t i = 0; i < take; ++i) out[off + i] = static_cast<std::uint8_t>(in[off + i] ^ enc[i]);
        off += take;
    }
    wipe_memory(cb, sizeof(cb));
    wipe_memory(enc, sizeof(enc));
}

} // namespace

bool chacha20_poly1305_seal(const std::uint8_t key[32], const std::uint8_t nonce[12],
                            const void* aad, std::size_t aad_len,
                            const void* pt, std::size_t pt_len,
                            std::vector<std::uint8_t>& ct_and_tag) {
    if (!key || !nonce || (pt_len > 0 && !pt) || (aad_len > 0 && !aad)) return false;
    std::uint8_t otk[64]{};
    chacha20_block(key, 0, nonce, otk);

    ct_and_tag.resize(pt_len + kTagBytes);
    if (pt_len > 0) {
        chacha20_xor(key, 1, nonce, static_cast<const std::uint8_t*>(pt), ct_and_tag.data(), pt_len);
    }

    Poly1305 poly(otk);
    if (aad_len > 0) {
        poly.update(aad, aad_len);
        poly.update_pad16(aad_len);
    }
    if (pt_len > 0) {
        poly.update(ct_and_tag.data(), pt_len);
        poly.update_pad16(pt_len);
    }
    std::uint8_t lens[16]{};
    store64_le(lens, static_cast<std::uint64_t>(aad_len));
    store64_le(lens + 8, static_cast<std::uint64_t>(pt_len));
    poly.update(lens, 16);
    poly.finish(ct_and_tag.data() + pt_len);
    wipe_memory(otk, sizeof(otk));
    return true;
}

bool chacha20_poly1305_open(const std::uint8_t key[32], const std::uint8_t nonce[12],
                            const void* aad, std::size_t aad_len,
                            const void* ct_and_tag, std::size_t len,
                            SecretBytes& pt_out) {
    if (!key || !nonce || !ct_and_tag || len < kTagBytes || (aad_len > 0 && !aad)) return false;
    const std::size_t ct_len = len - kTagBytes;
    const auto* ct = static_cast<const std::uint8_t*>(ct_and_tag);
    const std::uint8_t* given_tag = ct + ct_len;

    std::uint8_t otk[64]{};
    chacha20_block(key, 0, nonce, otk);

    Poly1305 poly(otk);
    if (aad_len > 0) {
        poly.update(aad, aad_len);
        poly.update_pad16(aad_len);
    }
    if (ct_len > 0) {
        poly.update(ct, ct_len);
        poly.update_pad16(ct_len);
    }
    std::uint8_t lens[16]{};
    store64_le(lens, static_cast<std::uint64_t>(aad_len));
    store64_le(lens + 8, static_cast<std::uint64_t>(ct_len));
    poly.update(lens, 16);
    std::uint8_t expected_tag[16]{};
    poly.finish(expected_tag);
    wipe_memory(otk, sizeof(otk));

    if (!ct_equal(expected_tag, given_tag, 16)) {
        wipe_memory(expected_tag, sizeof(expected_tag));
        pt_out.clear();
        return false;
    }
    wipe_memory(expected_tag, sizeof(expected_tag));

    pt_out.resize(ct_len);
    if (ct_len > 0) chacha20_xor(key, 1, nonce, ct, pt_out.data(), ct_len);
    return true;
}

bool aes256_gcm_seal(const std::uint8_t key[32], const void* iv, std::size_t iv_len,
                     const void* aad, std::size_t aad_len,
                     const void* pt, std::size_t pt_len,
                     std::vector<std::uint8_t>& ct, std::array<std::uint8_t, 16>& tag) {
    if (!key || !iv || iv_len == 0 || (pt_len > 0 && !pt) || (aad_len > 0 && !aad)) return false;
    Aes256Key aes(key);
    const std::uint8_t zeros[16]{};
    std::uint8_t h[16]{};
    aes.encrypt_block(zeros, h);

    std::uint8_t j0[16]{};
    compute_j0(aes, h, static_cast<const std::uint8_t*>(iv), iv_len, j0);

    std::uint8_t icb[16];
    std::memcpy(icb, j0, 16);
    inc32(icb);

    ct.resize(pt_len);
    if (pt_len > 0) gctr(aes, icb, static_cast<const std::uint8_t*>(pt), ct.data(), pt_len);

    std::uint8_t g[16]{};
    if (aad_len > 0) ghash_update_padded(h, g, static_cast<const std::uint8_t*>(aad), aad_len);
    if (pt_len > 0) ghash_update_padded(h, g, ct.data(), pt_len);
    std::uint8_t lens[16]{};
    store64_be(lens, static_cast<std::uint64_t>(aad_len) * 8ULL);
    store64_be(lens + 8, static_cast<std::uint64_t>(pt_len) * 8ULL);
    ghash_update_padded(h, g, lens, 16);

    gctr(aes, j0, g, tag.data(), 16);
    wipe_memory(h, sizeof(h));
    wipe_memory(j0, sizeof(j0));
    wipe_memory(icb, sizeof(icb));
    wipe_memory(g, sizeof(g));
    return true;
}

bool aes256_gcm_open(const std::uint8_t key[32], const void* iv, std::size_t iv_len,
                     const void* aad, std::size_t aad_len,
                     const void* ct, std::size_t ct_len, const std::uint8_t tag[16],
                     SecretBytes& pt_out) {
    if (!key || !iv || iv_len == 0 || !tag || (ct_len > 0 && !ct) || (aad_len > 0 && !aad)) return false;
    Aes256Key aes(key);
    const std::uint8_t zeros[16]{};
    std::uint8_t h[16]{};
    aes.encrypt_block(zeros, h);

    std::uint8_t j0[16]{};
    compute_j0(aes, h, static_cast<const std::uint8_t*>(iv), iv_len, j0);

    std::uint8_t g[16]{};
    if (aad_len > 0) ghash_update_padded(h, g, static_cast<const std::uint8_t*>(aad), aad_len);
    if (ct_len > 0) ghash_update_padded(h, g, static_cast<const std::uint8_t*>(ct), ct_len);
    std::uint8_t lens[16]{};
    store64_be(lens, static_cast<std::uint64_t>(aad_len) * 8ULL);
    store64_be(lens + 8, static_cast<std::uint64_t>(ct_len) * 8ULL);
    ghash_update_padded(h, g, lens, 16);

    std::uint8_t expected_tag[16]{};
    gctr(aes, j0, g, expected_tag, 16);
    if (!ct_equal(expected_tag, tag, 16)) {
        wipe_memory(h, sizeof(h));
        wipe_memory(j0, sizeof(j0));
        wipe_memory(g, sizeof(g));
        wipe_memory(expected_tag, sizeof(expected_tag));
        pt_out.clear();
        return false;
    }

    std::uint8_t icb[16];
    std::memcpy(icb, j0, 16);
    inc32(icb);
    pt_out.resize(ct_len);
    if (ct_len > 0) gctr(aes, icb, static_cast<const std::uint8_t*>(ct), pt_out.data(), ct_len);

    wipe_memory(h, sizeof(h));
    wipe_memory(j0, sizeof(j0));
    wipe_memory(icb, sizeof(icb));
    wipe_memory(g, sizeof(g));
    wipe_memory(expected_tag, sizeof(expected_tag));
    return true;
}

} // namespace nexus::app::vault::crypto
