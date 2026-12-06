#include "crypto/pq_sign.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace nexus::core::crypto {

using platform::Code;
using platform::Status;

namespace {

struct ByteSpan {
    const std::uint8_t* ptr = nullptr;
    std::size_t n = 0;
    ByteSpan() = default;
    ByteSpan(const std::uint8_t* p, std::size_t len) : ptr(p), n(len) {}
    explicit ByteSpan(const Bytes& v) : ptr(v.data()), n(v.size()) {}
    const std::uint8_t* data() const { return ptr; }
    std::size_t size() const { return n; }
    bool empty() const { return n == 0; }
};
platform::Status ok_status() { return platform::Status{}; }
platform::Status refused_status(Code c, const std::string& w) { return {c, 0, w}; }

// ---- Helpers ----


inline std::uint32_t load_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

inline void store_be32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8);
    p[3] = static_cast<std::uint8_t>(v);
}

inline std::uint64_t load_le64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return v;
}

inline std::uint64_t load_be64(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(load_be32(p)) << 32) |
           static_cast<std::uint64_t>(load_be32(p + 4));
}

inline void store_be64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
}

inline std::uint32_t rotr32(std::uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }
inline std::uint64_t rotr64(std::uint64_t x, unsigned n) { return (x >> n) | (x << (64 - n)); }
inline std::uint64_t rotl64(std::uint64_t x, unsigned n) { return (x << n) | (x >> (64 - n)); }

// ---- FIPS 180-4 SHA-256 ----

class Sha256State {
public:
    void update(const std::uint8_t* data, std::size_t len) {
        total_ += len;
        std::size_t off = 0;
        if (buf_len_ > 0) {
            const std::size_t take = std::min<std::size_t>(64 - buf_len_, len);
            std::memcpy(buf_.data() + buf_len_, data, take);
            buf_len_ += take;
            off += take;
            if (buf_len_ == 64) {
                compress(buf_.data());
                buf_len_ = 0;
            }
        }
        while (off + 64 <= len) {
            compress(data + off);
            off += 64;
        }
        if (off < len) {
            buf_len_ = len - off;
            std::memcpy(buf_.data(), data + off, buf_len_);
        }
    }

    Bytes finish() {
        buf_[buf_len_++] = 0x80u;
        if (buf_len_ > 56) {
            while (buf_len_ < 64) buf_[buf_len_++] = 0;
            compress(buf_.data());
            buf_len_ = 0;
        }
        while (buf_len_ < 56) buf_[buf_len_++] = 0;
        store_be64(buf_.data() + 56, total_ * 8u);
        compress(buf_.data());
        Bytes out(32);
        for (int i = 0; i < 8; ++i) store_be32(out.data() + i * 4, h_[i]);
        return out;
    }

private:
    void compress(const std::uint8_t* blk) {
        static constexpr std::array<std::uint32_t, 64> K = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = load_be32(blk + i * 4);
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        std::uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = h + S1 + ch + K[i] + w[i];
            const std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }

    std::array<std::uint32_t, 8> h_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                       0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_ = 0;
};

// ---- FIPS 180-4 SHA-512 ----

class Sha512State {
public:
    void update(const std::uint8_t* data, std::size_t len) {
        total_lo_ += len;
        if (total_lo_ < len) ++total_hi_;
        std::size_t off = 0;
        if (buf_len_ > 0) {
            const std::size_t take = std::min<std::size_t>(128 - buf_len_, len);
            std::memcpy(buf_.data() + buf_len_, data, take);
            buf_len_ += take;
            off += take;
            if (buf_len_ == 128) {
                compress(buf_.data());
                buf_len_ = 0;
            }
        }
        while (off + 128 <= len) {
            compress(data + off);
            off += 128;
        }
        if (off < len) {
            buf_len_ = len - off;
            std::memcpy(buf_.data(), data + off, buf_len_);
        }
    }


    Bytes finish() {
        buf_[buf_len_++] = 0x80u;
        if (buf_len_ > 112) {
            while (buf_len_ < 128) buf_[buf_len_++] = 0;
            compress(buf_.data());
            buf_len_ = 0;
        }
        while (buf_len_ < 112) buf_[buf_len_++] = 0;
        const std::uint64_t bits_lo = total_lo_ << 3;
        const std::uint64_t bits_hi = (total_hi_ << 3) | (total_lo_ >> 61);
        store_be64(buf_.data() + 112, bits_hi);
        store_be64(buf_.data() + 120, bits_lo);
        compress(buf_.data());
        Bytes out(64);
        for (int i = 0; i < 8; ++i) store_be64(out.data() + i * 8, h_[i]);
        return out;
    }

private:
    void compress(const std::uint8_t* blk) {
        static constexpr std::array<std::uint64_t, 80> K = {
            0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
            0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
            0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
            0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
            0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
            0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
            0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
            0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
            0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
            0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
            0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
            0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
            0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
            0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
            0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
            0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
            0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
            0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
            0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
            0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
        };
        std::uint64_t w[80];
        for (int i = 0; i < 16; ++i) w[i] = load_be64(blk + i * 8);
        for (int i = 16; i < 80; ++i) {
            const std::uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
            const std::uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint64_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        std::uint64_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 80; ++i) {
            const std::uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
            const std::uint64_t ch = (e & f) ^ ((~e) & g);
            const std::uint64_t t1 = h + S1 + ch + K[i] + w[i];
            const std::uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
            const std::uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint64_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }

    std::array<std::uint64_t, 8> h_ = {0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
                                       0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
                                       0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
    std::array<std::uint8_t, 128> buf_{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_lo_ = 0;
    std::uint64_t total_hi_ = 0;
};

// ---- FIPS 202 Keccak-f[1600] + SHAKE128/SHAKE256 ----

void keccak_f1600(std::uint64_t st[25]) {
    static constexpr std::uint64_t RC[24] = {
        0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL,
        0x000000000000808bULL, 0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL,
        0x000000000000008aULL, 0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
        0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL, 0x8000000000008003ULL,
        0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
        0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL,
    };
    static constexpr int RHO[25] = {
        0, 1, 62, 28, 27, 36, 44, 6, 55, 20, 3, 10, 43, 25, 39, 41, 45, 15, 21, 8, 18, 2, 61, 56, 14
    };
    static constexpr int PI[25] = {
        0, 10, 20, 5, 15, 16, 1, 11, 21, 6, 7, 17, 2, 12, 22, 23, 8, 18, 3, 13, 14, 24, 9, 19, 4
    };
    for (int round = 0; round < 24; ++round) {
        std::uint64_t C[5]{}, D[5]{}, B[25]{};
        for (int x = 0; x < 5; ++x) C[x] = st[x] ^ st[x + 5] ^ st[x + 10] ^ st[x + 15] ^ st[x + 20];
        for (int x = 0; x < 5; ++x) D[x] = C[(x + 4) % 5] ^ rotl64(C[(x + 1) % 5], 1);
        for (int i = 0; i < 25; ++i) B[PI[i]] = RHO[i] == 0 ? (st[i] ^ D[i % 5]) : rotl64(st[i] ^ D[i % 5], RHO[i]);
        for (int y = 0; y < 25; y += 5) {
            for (int x = 0; x < 5; ++x) {
                st[y + x] = B[y + x] ^ ((~B[y + ((x + 1) % 5)]) & B[y + ((x + 2) % 5)]);
            }
        }
        st[0] ^= RC[round];
    }
}

class KeccakSponge {
public:
    explicit KeccakSponge(std::size_t rate_bytes) : rate_(rate_bytes) {
        std::memset(st_, 0, sizeof(st_));
    }

    void absorb(const std::uint8_t* data, std::size_t len) {
        for (std::size_t i = 0; i < len; ++i) {
            const std::size_t idx = pos_;
            st_[idx >> 3] ^= static_cast<std::uint64_t>(data[i]) << (8 * (idx & 7));
            ++pos_;
            if (pos_ == rate_) {
                keccak_f1600(st_);
                pos_ = 0;
            }
        }
    }


    void finalize(std::uint8_t domain_sep = 0x1Fu) {
        st_[pos_ >> 3] ^= static_cast<std::uint64_t>(domain_sep) << (8 * (pos_ & 7));
        st_[(rate_ - 1) >> 3] ^= static_cast<std::uint64_t>(0x80u) << (8 * ((rate_ - 1) & 7));
        keccak_f1600(st_);
        pos_ = 0;
        finalized_ = true;
    }

    void squeeze(std::uint8_t* out, std::size_t len) {
        if (!finalized_) finalize();
        for (std::size_t i = 0; i < len; ++i) {
            if (pos_ == rate_) {
                keccak_f1600(st_);
                pos_ = 0;
            }
            out[i] = static_cast<std::uint8_t>(st_[pos_ >> 3] >> (8 * (pos_ & 7)));
            ++pos_;
        }
    }

private:
    std::uint64_t st_[25]{};
    std::size_t rate_;
    std::size_t pos_ = 0;
    bool finalized_ = false;
};

// ---- RFC 8032 Ed25519 (pure ref10 GF(2^255-19) using 64-bit signed limbs) ----

using Fe = std::array<std::int64_t, 10>; // ref10 alternating 26/25-bit radix-2^25.5 representation

void fe_zero(Fe& h) { h.fill(0); }
void fe_one(Fe& h) { h.fill(0); h[0] = 1; }

void fe_add(Fe& h, const Fe& f, const Fe& g) {
    for (int i = 0; i < 10; ++i) h[i] = f[i] + g[i];
}
void fe_sub(Fe& h, const Fe& f, const Fe& g) {
    for (int i = 0; i < 10; ++i) h[i] = f[i] - g[i];
}
void fe_neg(Fe& h, const Fe& f) {
    for (int i = 0; i < 10; ++i) h[i] = -f[i];
}

void fe_carry(Fe& h) {
    for (int i = 0; i < 10; ++i) {
        const int shift = (i % 2 == 0) ? 26 : 25;
        const std::int64_t half = std::int64_t{1} << (shift - 1);
        const std::int64_t carry = (h[i] + half) >> shift;
        h[i] -= carry * (std::int64_t{1} << shift);
        if (i < 9) {
            h[i + 1] += carry;
        } else {
            h[0] += carry * 19;
        }
    }
    // Second carry pass handles h[0] propagation cleanly.
    for (int i = 0; i < 2; ++i) {
        const int shift = (i % 2 == 0) ? 26 : 25;
        const std::int64_t half = std::int64_t{1} << (shift - 1);
        const std::int64_t carry = (h[i] + half) >> shift;
        h[i] -= carry * (std::int64_t{1} << shift);
        h[i + 1] += carry;
    }
}

void fe_mul(Fe& h, const Fe& f, const Fe& g) {
    const std::int64_t f0 = f[0], f1 = f[1], f2 = f[2], f3 = f[3], f4 = f[4],
                       f5 = f[5], f6 = f[6], f7 = f[7], f8 = f[8], f9 = f[9];
    const std::int64_t g0 = g[0], g1 = g[1], g2 = g[2], g3 = g[3], g4 = g[4],
                       g5 = g[5], g6 = g[6], g7 = g[7], g8 = g[8], g9 = g[9];
    const std::int64_t g1_19 = 19 * g1, g2_19 = 19 * g2, g3_19 = 19 * g3, g4_19 = 19 * g4,
                       g5_19 = 19 * g5, g6_19 = 19 * g6, g7_19 = 19 * g7, g8_19 = 19 * g8, g9_19 = 19 * g9;
    const std::int64_t f1_2 = 2 * f1, f3_2 = 2 * f3, f5_2 = 2 * f5, f7_2 = 2 * f7, f9_2 = 2 * f9;

    std::int64_t h0 = f0*g0 + f1_2*g9_19 + f2*g8_19 + f3_2*g7_19 + f4*g6_19 + f5_2*g5_19 + f6*g4_19 + f7_2*g3_19 + f8*g2_19 + f9_2*g1_19;
    std::int64_t h1 = f0*g1 + f1*g0 + f2*g9_19 + f3*g8_19 + f4*g7_19 + f5*g6_19 + f6*g5_19 + f7*g4_19 + f8*g3_19 + f9*g2_19;
    std::int64_t h2 = f0*g2 + f1_2*g1 + f2*g0 + f3_2*g9_19 + f4*g8_19 + f5_2*g7_19 + f6*g6_19 + f7_2*g5_19 + f8*g4_19 + f9_2*g3_19;
    std::int64_t h3 = f0*g3 + f1*g2 + f2*g1 + f3*g0 + f4*g9_19 + f5*g8_19 + f6*g7_19 + f7*g6_19 + f8*g5_19 + f9*g4_19;
    std::int64_t h4 = f0*g4 + f1_2*g3 + f2*g2 + f3_2*g1 + f4*g0 + f5_2*g9_19 + f6*g8_19 + f7_2*g7_19 + f8*g6_19 + f9_2*g5_19;
    std::int64_t h5 = f0*g5 + f1*g4 + f2*g3 + f3*g2 + f4*g1 + f5*g0 + f6*g9_19 + f7*g8_19 + f8*g7_19 + f9*g6_19;
    std::int64_t h6 = f0*g6 + f1_2*g5 + f2*g4 + f3_2*g3 + f4*g2 + f5_2*g1 + f6*g0 + f7_2*g9_19 + f8*g8_19 + f9_2*g7_19;
    std::int64_t h7 = f0*g7 + f1*g6 + f2*g5 + f3*g4 + f4*g3 + f5*g2 + f6*g1 + f7*g0 + f8*g9_19 + f9*g8_19;
    std::int64_t h8 = f0*g8 + f1_2*g7 + f2*g6 + f3_2*g5 + f4*g4 + f5_2*g3 + f6*g2 + f7_2*g1 + f8*g0 + f9_2*g9_19;
    std::int64_t h9 = f0*g9 + f1*g8 + f2*g7 + f3*g6 + f4*g5 + f5*g4 + f6*g3 + f7*g2 + f8*g1 + f9*g0;

    std::int64_t c;
    c = (h0 + (1LL << 25)) >> 26; h1 += c; h0 -= c * (1LL << 26);
    c = (h4 + (1LL << 25)) >> 26; h5 += c; h4 -= c * (1LL << 26);
    c = (h1 + (1LL << 24)) >> 25; h2 += c; h1 -= c * (1LL << 25);
    c = (h5 + (1LL << 24)) >> 25; h6 += c; h5 -= c * (1LL << 25);
    c = (h2 + (1LL << 25)) >> 26; h3 += c; h2 -= c * (1LL << 26);
    c = (h6 + (1LL << 25)) >> 26; h7 += c; h6 -= c * (1LL << 26);
    c = (h3 + (1LL << 24)) >> 25; h4 += c; h3 -= c * (1LL << 25);
    c = (h7 + (1LL << 24)) >> 25; h8 += c; h7 -= c * (1LL << 25);
    c = (h4 + (1LL << 25)) >> 26; h5 += c; h4 -= c * (1LL << 26);
    c = (h8 + (1LL << 25)) >> 26; h9 += c; h8 -= c * (1LL << 26);
    c = (h9 + (1LL << 24)) >> 25; h0 += c * 19; h9 -= c * (1LL << 25);
    c = (h0 + (1LL << 25)) >> 26; h1 += c; h0 -= c * (1LL << 26);

    h = {h0, h1, h2, h3, h4, h5, h6, h7, h8, h9};
}

void fe_sq(Fe& h, const Fe& f) { fe_mul(h, f, f); }

void fe_sq2(Fe& h, const Fe& f) {
    fe_sq(h, f);
    for (int i = 0; i < 10; ++i) h[i] *= 2;
    fe_carry(h);
}

void fe_frombytes(Fe& h, const std::uint8_t s[32]) {
    // Direct bit extraction for 255 bits into [26,25,26,25,26,25,26,25,26,25] limbs:
    const std::uint8_t* b = s;
    auto bit = [&](int idx) -> std::int64_t {
        return (b[idx >> 3] >> (idx & 7)) & 1;
    };
    int bp = 0;
    for (int i = 0; i < 10; ++i) {
        const int w = (i % 2 == 0) ? 26 : 25;
        std::int64_t acc = 0;
        for (int k = 0; k < w; ++k) {
            if (bp < 255) acc |= (bit(bp) << k);
            ++bp;
        }
        h[i] = acc;
    }
    fe_carry(h);
}

void fe_tobytes(std::uint8_t s[32], const Fe& x) {
    Fe h = x;
    fe_carry(h);
    // Normalize into [0, p-1] (constant-step reduction twice for negative values / >= p).
    for (int pass = 0; pass < 3; ++pass) {
        for (int i = 0; i < 10; ++i) {
            const int w = (i % 2 == 0) ? 26 : 25;
            const std::int64_t mod = std::int64_t{1} << w;
            std::int64_t q = h[i] >> w;
            (void)mod;
            h[i] -= q * mod;
            if (i < 9) h[i + 1] += q;
            else h[0] += q * 19;
        }
    }
    // Check if h >= 2^255 - 19 and subtract p if so.
    std::int64_t q = (h[0] + 19) >> 26;
    q = (h[1] + q) >> 25;
    q = (h[2] + q) >> 26;
    q = (h[3] + q) >> 25;
    q = (h[4] + q) >> 26;
    q = (h[5] + q) >> 25;
    q = (h[6] + q) >> 26;
    q = (h[7] + q) >> 25;
    q = (h[8] + q) >> 26;
    q = (h[9] + q) >> 25;
    h[0] += 19 * q;
    for (int i = 0; i < 10; ++i) {
        const int w = (i % 2 == 0) ? 26 : 25;
        const std::int64_t mod = std::int64_t{1} << w;
        const std::int64_t carry = h[i] >> w;
        h[i] -= carry * mod;
        if (i < 9) h[i + 1] += carry;
    }
    std::memset(s, 0, 32);
    int bp = 0;
    for (int i = 0; i < 10; ++i) {
        const int w = (i % 2 == 0) ? 26 : 25;
        for (int k = 0; k < w; ++k) {
            if ((h[i] >> k) & 1) s[bp >> 3] |= static_cast<std::uint8_t>(1u << (bp & 7));
            ++bp;
        }
    }
}

bool fe_isnonzero(const Fe& f) {
    std::uint8_t b[32], z = 0;
    fe_tobytes(b, f);
    for (int i = 0; i < 32; ++i) z |= b[i];
    return z != 0;
}

bool fe_isnegative(const Fe& f) {
    std::uint8_t b[32];
    fe_tobytes(b, f);
    return (b[0] & 1u) != 0;
}

void fe_invert(Fe& out, const Fe& z) {
    Fe t0, t1, t2, t3;
    fe_sq(t0, z);
    fe_sq(t1, t0);
    fe_sq(t1, t1);
    fe_mul(t1, z, t1);
    fe_mul(t0, t0, t1);
    fe_sq(t2, t0);
    fe_mul(t1, t1, t2);
    fe_sq(t2, t1);
    for (int i = 1; i < 5; ++i) fe_sq(t2, t2);
    fe_mul(t1, t2, t1);
    fe_sq(t2, t1);
    for (int i = 1; i < 10; ++i) fe_sq(t2, t2);
    fe_mul(t2, t2, t1);
    fe_sq(t3, t2);
    for (int i = 1; i < 20; ++i) fe_sq(t3, t3);
    fe_mul(t2, t3, t2);
    fe_sq(t2, t2);
    for (int i = 1; i < 10; ++i) fe_sq(t2, t2);
    fe_mul(t1, t2, t1);
    fe_sq(t2, t1);
    for (int i = 1; i < 50; ++i) fe_sq(t2, t2);
    fe_mul(t2, t2, t1);
    fe_sq(t3, t2);
    for (int i = 1; i < 100; ++i) fe_sq(t3, t3);
    fe_mul(t2, t3, t2);
    fe_sq(t2, t2);
    for (int i = 1; i < 50; ++i) fe_sq(t2, t2);
    fe_mul(t1, t2, t1);
    fe_sq(t1, t1);
    for (int i = 1; i < 5; ++i) fe_sq(t1, t1);
    fe_mul(out, t1, t0);
}

void fe_pow22523(Fe& out, const Fe& z) {
    Fe t0, t1, t2;
    fe_sq(t0, z);
    fe_sq(t1, t0);
    fe_sq(t1, t1);
    fe_mul(t1, z, t1);
    fe_mul(t0, t0, t1);
    fe_sq(t0, t0);
    fe_mul(t0, t1, t0);
    fe_sq(t1, t0);
    for (int i = 1; i < 5; ++i) fe_sq(t1, t1);
    fe_mul(t0, t1, t0);
    fe_sq(t1, t0);
    for (int i = 1; i < 10; ++i) fe_sq(t1, t1);
    fe_mul(t1, t1, t0);
    fe_sq(t2, t1);
    for (int i = 1; i < 20; ++i) fe_sq(t2, t2);
    fe_mul(t1, t2, t1);
    fe_sq(t1, t1);
    for (int i = 1; i < 10; ++i) fe_sq(t1, t1);
    fe_mul(t0, t1, t0);
    fe_sq(t1, t0);
    for (int i = 1; i < 50; ++i) fe_sq(t1, t1);
    fe_mul(t1, t1, t0);
    fe_sq(t2, t1);
    for (int i = 1; i < 100; ++i) fe_sq(t2, t2);
    fe_mul(t1, t2, t1);
    fe_sq(t1, t1);
    for (int i = 1; i < 50; ++i) fe_sq(t1, t1);
    fe_mul(t0, t1, t0);
    fe_sq(t0, t0);
    fe_sq(t0, t0);
    fe_mul(out, t0, z);
}

struct GeP3 { Fe X, Y, Z, T; };

void ge_p3_0(GeP3& h) { fe_zero(h.X); fe_one(h.Y); fe_one(h.Z); fe_zero(h.T); }

const Fe& ed_d() {
    static const Fe v = []() {
        Fe r;
        const std::uint8_t dbytes[32] = {
            0xa3, 0x78, 0x59, 0x13, 0xca, 0x4d, 0xeb, 0x75, 0xab, 0xd8, 0x41, 0x41, 0x4d, 0x0a, 0x70, 0x00,
            0x98, 0xe8, 0x79, 0x77, 0x79, 0x40, 0xc7, 0x8c, 0x73, 0xfe, 0x6f, 0x2b, 0xee, 0x6c, 0x03, 0x52
        };
        fe_frombytes(r, dbytes);
        return r;
    }();
    return v;
}

const Fe& ed_d2() {
    static const Fe v = []() {
        Fe r = ed_d();
        for (int i = 0; i < 10; ++i) r[i] *= 2;
        fe_carry(r);
        return r;
    }();
    return v;
}

const Fe& ed_sqrtm1() {
    static const Fe v = []() {
        Fe r;
        const std::uint8_t sb[32] = {
            0xb0, 0xa0, 0x0e, 0x4a, 0x27, 0x1b, 0xee, 0xc4, 0x78, 0xe4, 0x2f, 0xad, 0x06, 0x18, 0x43, 0x2f,
            0xa7, 0xd7, 0xfb, 0x3d, 0x99, 0x00, 0x4d, 0x2b, 0x0b, 0xdf, 0xc1, 0x4f, 0x80, 0x24, 0x83, 0x2b
        };
        fe_frombytes(r, sb);
        return r;
    }();
    return v;
}

const GeP3& ed_base() {
    static const GeP3 B = []() {
        GeP3 p;
        const std::uint8_t bx[32] = {
            0x1a, 0xd5, 0x25, 0x8f, 0x60, 0x2d, 0x56, 0xc9, 0xb2, 0xa7, 0x25, 0x95, 0x60, 0xc7, 0x2c, 0x69,
            0x5c, 0xdc, 0xd6, 0xfd, 0x31, 0xe2, 0xa4, 0xc0, 0xfe, 0x53, 0x6e, 0xcd, 0xd3, 0x36, 0x69, 0x21
        };
        const std::uint8_t by[32] = {
            0x58, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
            0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66
        };
        fe_frombytes(p.X, bx);
        fe_frombytes(p.Y, by);
        fe_one(p.Z);
        fe_mul(p.T, p.X, p.Y);
        return p;
    }();
    return B;
}

void ge_add(GeP3& r, const GeP3& p, const GeP3& q) {
    Fe YpX1, YmX1, YpX2, YmX2, A, B, t2d, C, D, E, F, G, H;
    fe_add(YpX1, p.Y, p.X);
    fe_sub(YmX1, p.Y, p.X);
    fe_add(YpX2, q.Y, q.X);
    fe_sub(YmX2, q.Y, q.X);
    fe_mul(A, YmX1, YmX2);
    fe_mul(B, YpX1, YpX2);
    fe_mul(t2d, q.T, ed_d2());
    fe_mul(C, t2d, p.T);
    fe_mul(D, p.Z, q.Z);
    fe_add(D, D, D);
    fe_sub(E, B, A);
    fe_sub(F, D, C);
    fe_add(G, D, C);
    fe_add(H, B, A);
    fe_mul(r.X, E, F);
    fe_mul(r.Y, G, H);
    fe_mul(r.Z, F, G);
    fe_mul(r.T, E, H);
}

void ge_dbl(GeP3& r, const GeP3& p) {
    Fe A, B, C, D, E, G, F, H, XpY;
    fe_sq(A, p.X);
    fe_sq(B, p.Y);
    fe_sq2(C, p.Z);
    fe_neg(D, A);
    fe_add(XpY, p.X, p.Y);
    fe_sq(E, XpY);
    fe_sub(E, E, A);
    fe_sub(E, E, B);
    fe_add(G, D, B);
    fe_sub(F, G, C);
    fe_sub(H, D, B);
    fe_mul(r.X, E, F);
    fe_mul(r.Y, G, H);
    fe_mul(r.T, E, H);
    fe_mul(r.Z, F, G);
}

void ge_p3_tobytes(std::uint8_t s[32], const GeP3& h) {
    Fe recip, x, y;
    fe_invert(recip, h.Z);
    fe_mul(x, h.X, recip);
    fe_mul(y, h.Y, recip);
    fe_tobytes(s, y);
    s[31] ^= static_cast<std::uint8_t>(fe_isnegative(x) ? 0x80u : 0u);
}

bool ge_frombytes_negate_vartime(GeP3& h, const std::uint8_t s[32]) {
    Fe u, v, v3, vxx, check;
    fe_frombytes(h.Y, s);
    // Reject non-canonical y >= p!
    std::uint8_t canon[32];
    fe_tobytes(canon, h.Y);
    for (int i = 0; i < 31; ++i) if (canon[i] != s[i]) return false;
    if ((canon[31] & 0x7Fu) != (s[31] & 0x7Fu)) return false;

    fe_one(h.Z);
    fe_sq(u, h.Y);
    fe_mul(v, u, ed_d());
    fe_sub(u, u, h.Z); // y^2 - 1
    fe_add(v, v, h.Z); // d*y^2 + 1
    fe_sq(v3, v);
    fe_mul(v3, v3, v);
    fe_sq(h.X, v3);
    fe_mul(h.X, h.X, v);
    fe_mul(h.X, h.X, u); // u * v^7
    fe_pow22523(h.X, h.X);
    fe_mul(h.X, h.X, v3);
    fe_mul(h.X, h.X, u); // u * v^3 * (u*v^7)^((p-5)/8)

    fe_sq(vxx, h.X);
    fe_mul(vxx, vxx, v);
    fe_sub(check, vxx, u);
    if (fe_isnonzero(check)) {
        fe_add(check, vxx, u);
        if (fe_isnonzero(check)) return false;
        fe_mul(h.X, h.X, ed_sqrtm1());
    }
    const bool sign_bit = (s[31] >> 7) != 0;
    if (fe_isnegative(h.X) == sign_bit) {
        fe_neg(h.X, h.X); // Note: negate_vartime returns -P for S*B - h*A check!
    }
    // RFC 8032 requires rejecting x=0 when sign bit is 1.
    if (!fe_isnonzero(h.X) && sign_bit) return false;
    fe_mul(h.T, h.X, h.Y);
    return true;
}

GeP3 ge_scalarmult(const std::uint8_t a[32], const GeP3& base) {
    GeP3 acc, tmp;
    ge_p3_0(acc);
    for (int i = 255; i >= 0; --i) {
        ge_dbl(tmp, acc);
        acc = tmp;
        if ((a[i >> 3] >> (i & 7)) & 1u) {
            ge_add(tmp, acc, base);
            acc = tmp;
        }
    }
    return acc;
}

// Exact canonical 64-byte little-endian reduction modulo L = 2^252 + 27742317777372353535851937790883648493.
void sc_reduce(std::uint8_t s[64]) {
    static constexpr std::array<std::uint64_t, 4> kL = {
        0x5812631a5cf5d3edULL, 0x14def9dea2f79cd6ULL, 0ULL, 0x1000000000000000ULL
    };
    std::array<std::uint64_t, 4> acc{};
    for (int bit = 511; bit >= 0; --bit) {
        std::uint64_t carry = (s[bit >> 3] >> (bit & 7)) & 1u;
        for (int i = 0; i < 4; ++i) {
            const std::uint64_t nxt = acc[i] >> 63;
            acc[i] = (acc[i] << 1) | carry;
            carry = nxt;
        }
        bool ge = true;
        for (int i = 3; i >= 0; --i) {
            if (acc[i] != kL[i]) {
                ge = acc[i] > kL[i];
                break;
            }
        }
        if (ge) {
            std::uint64_t borrow = 0;
            for (int i = 0; i < 4; ++i) {
                const std::uint64_t sub = kL[i] + borrow;
                const std::uint64_t prev = acc[i];
                acc[i] = prev - sub;
                borrow = (prev < kL[i] || (borrow && prev == kL[i])) ? 1ULL : 0ULL;
            }
        }
    }
    for (int i = 0; i < 4; ++i) {
        for (int b = 0; b < 8; ++b) {
            s[i * 8 + b] = static_cast<std::uint8_t>(acc[i] >> (8 * b));
        }
    }
    std::memset(s + 32, 0, 32);
}

void sc_muladd(std::uint8_t s[32], const std::uint8_t a[32], const std::uint8_t b[32], const std::uint8_t c[32]) {
    // Exact 256-bit schoolbook multiply + add in base 2^8 -> 64 bytes, then sc_reduce!
    std::uint64_t acc[64]{};
    for (int i = 0; i < 32; ++i) acc[i] = c[i];
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) {
            acc[i + j] += static_cast<std::uint64_t>(a[i]) * static_cast<std::uint64_t>(b[j]);
        }
    }
    std::uint8_t buf[64]{};
    std::uint64_t carry = 0;
    for (int i = 0; i < 64; ++i) {
        const std::uint64_t v = acc[i] + carry;
        buf[i] = static_cast<std::uint8_t>(v & 0xFFu);
        carry = v >> 8;
    }
    sc_reduce(buf);
    std::memcpy(s, buf, 32);
}

bool sc_is_canonical(const std::uint8_t s[32]) {
    static constexpr std::uint8_t L_bytes[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
    };
    for (int i = 31; i >= 0; --i) {
        if (s[i] != L_bytes[i]) return s[i] < L_bytes[i];
    }
    return false;
}

// ---- FIPS 204 ML-DSA-65 (k=6, l=5, eta=4, gamma1=2^19, gamma2=(q-1)/32, tau=49, omega=55, c_tilde=48) ----

constexpr std::int32_t kDsaQ = 8380417;
constexpr std::int64_t kDsaQInv = 58728449; // q^-1 mod 2^32
constexpr int kDsaN = 256;
constexpr int kDsaD = 13;
constexpr int kDsaK = 6;
constexpr int kDsaL = 5;
constexpr int kDsaEta = 4;
constexpr int kDsaTau = 49;
constexpr std::int32_t kDsaBeta = 196; // tau * eta
constexpr std::int32_t kDsaGamma1 = 1 << 19; // 524288
constexpr std::int32_t kDsaGamma2 = (kDsaQ - 1) / 32; // 261888
constexpr int kDsaOmega = 55;
constexpr int kDsaCTildeBytes = 48;

inline std::int32_t montgomery_reduce(std::int64_t a) {
    const std::int32_t t = static_cast<std::int32_t>(static_cast<std::uint64_t>(a) * static_cast<std::uint64_t>(kDsaQInv));
    return static_cast<std::int32_t>((a - static_cast<std::int64_t>(t) * kDsaQ) >> 32);
}

inline std::int32_t caddq(std::int32_t a) {
    a += (a >> 31) & kDsaQ;
    return a;
}

inline std::int32_t reduce32(std::int32_t a) {
    std::int32_t t = (a + (1 << 22)) >> 23;
    t = a - t * kDsaQ;
    return t;
}

inline std::int32_t freeze(std::int32_t a) {
    a = reduce32(a);
    a = caddq(a);
    return a;
}

using Poly = std::array<std::int32_t, kDsaN>;

// Standard FIPS 204 Appendix B Zetas in Montgomery domain (zeta * 2^32 mod q).
const std::array<std::int32_t, 256>& dsa_zetas() {
    static const std::array<std::int32_t, 256> z = []() {
        std::array<std::int32_t, 256> out{};
        // Compute zetas dynamically from primitive root 1753 and bit-reversal (exact FIPS 204 Algorithm 41).
        std::array<std::int32_t, 256> pows{};
        pows[0] = 1;
        for (int i = 1; i < 256; ++i) {
            pows[i] = static_cast<std::int32_t>((static_cast<std::int64_t>(pows[i - 1]) * 1753) % kDsaQ);
        }
        auto br8 = [](int v) {
            int r = 0;
            for (int b = 0; b < 8; ++b) r = (r << 1) | ((v >> b) & 1);
            return r;
        };
        for (int k = 0; k < 256; ++k) {
            const std::int64_t val = pows[br8(k)];
            std::int32_t m = static_cast<std::int32_t>((val * (std::int64_t{1} << 32)) % kDsaQ);
            if (m > kDsaQ / 2) m -= kDsaQ;
            out[k] = m;
        }
        out[0] = 0;
        return out;
    }();
    return z;
}

void poly_ntt(Poly& p) {
    const auto& zetas = dsa_zetas();
    int k = 0;
    for (int len = 128; len >= 1; len >>= 1) {
        for (int start = 0; start < 256; start += 2 * len) {
            const std::int32_t zeta = zetas[++k];
            for (int j = start; j < start + len; ++j) {
                const std::int32_t t = montgomery_reduce(static_cast<std::int64_t>(zeta) * p[j + len]);
                p[j + len] = p[j] - t;
                p[j] = p[j] + t;
            }
        }
    }
}

void poly_invntt_tomont(Poly& p) {
    const auto& zetas = dsa_zetas();
    // f = 256^-1 * 2^64 mod q = 41978 (in Montgomery domain so invntt multiplies outputs by R = 2^32 mod q)
    constexpr std::int32_t kF = 41978;
    int k = 256;
    for (int len = 1; len < 256; len <<= 1) {
        for (int start = 0; start < 256; start += 2 * len) {
            const std::int32_t zeta = -zetas[--k];
            for (int j = start; j < start + len; ++j) {
                const std::int32_t t = p[j];
                p[j] = t + p[j + len];
                p[j + len] = t - p[j + len];
                p[j + len] = montgomery_reduce(static_cast<std::int64_t>(zeta) * p[j + len]);
            }
        }
    }
    for (int j = 0; j < 256; ++j) {
        p[j] = montgomery_reduce(static_cast<std::int64_t>(kF) * p[j]);
    }
}

void poly_pointwise_montgomery(Poly& c, const Poly& a, const Poly& b) {
    for (int i = 0; i < 256; ++i) {
        c[i] = montgomery_reduce(static_cast<std::int64_t>(a[i]) * b[i]);
    }
}

void poly_add(Poly& c, const Poly& a, const Poly& b) {
    for (int i = 0; i < 256; ++i) c[i] = a[i] + b[i];
}
void poly_sub(Poly& c, const Poly& a, const Poly& b) {
    for (int i = 0; i < 256; ++i) c[i] = a[i] - b[i];
}
void poly_reduce(Poly& a) { for (int i = 0; i < 256; ++i) a[i] = reduce32(a[i]); }
void poly_freeze(Poly& a) { for (int i = 0; i < 256; ++i) a[i] = freeze(a[i]); }

void poly_shiftl(Poly& a) {
    for (int i = 0; i < 256; ++i) a[i] <<= kDsaD;
}

void power2round(std::int32_t a, std::int32_t& a1, std::int32_t& a0) {
    a1 = (a + (1 << (kDsaD - 1)) - 1) >> kDsaD;
    a0 = a - (a1 << kDsaD);
}

void decompose(std::int32_t a, std::int32_t& a1, std::int32_t& a0) {
    // gamma2 = (q-1)/32 = 261888: exact FIPS 204 Algorithm 36
    a1 = (a + 127) >> 7;
    a1 = (a1 * 1025 + (1 << 21)) >> 22;
    a1 &= 15;
    a0 = a - a1 * 2 * kDsaGamma2;
    a0 -= (((kDsaQ - 1) / 2 - a0) >> 31) & kDsaQ;
}

std::int32_t make_hint(std::int32_t a0, std::int32_t a1) {
    if (a0 > kDsaGamma2 || a0 < -kDsaGamma2 || (a0 == -kDsaGamma2 && a1 != 0)) return 1;
    return 0;
}

std::int32_t use_hint(std::int32_t a, std::int32_t hint) {
    std::int32_t a1 = 0, a0 = 0;
    decompose(a, a1, a0);
    if (hint == 0) return a1;
    if (a0 > 0) return (a1 == 15) ? 0 : (a1 + 1);
    return (a1 == 0) ? 15 : (a1 - 1);
}

std::int32_t poly_chknorm(const Poly& a, std::int32_t B) {
    for (int i = 0; i < 256; ++i) {
        std::int32_t t = a[i] >> 31;
        t = a[i] - (t & (2 * a[i]));
        if (t >= B) return 1;
    }
    return 0;
}

void rej_ntt_poly(Poly& a, const std::uint8_t rho[32], std::uint8_t col_j, std::uint8_t row_i) {
    KeccakSponge sp(168);
    sp.absorb(rho, 32);
    std::uint8_t idx[2] = {col_j, row_i};
    sp.absorb(idx, 2);
    sp.finalize();
    std::uint8_t buf[3]{};
    int ctr = 0;
    while (ctr < 256) {
        sp.squeeze(buf, 3);
        const std::uint32_t t = (static_cast<std::uint32_t>(buf[0]) |
                                 (static_cast<std::uint32_t>(buf[1]) << 8) |
                                 (static_cast<std::uint32_t>(buf[2]) << 16)) & 0x7FFFFFu;
        if (t < static_cast<std::uint32_t>(kDsaQ)) a[ctr++] = static_cast<std::int32_t>(t);
    }
}

void expand_s_poly(Poly& a, const std::uint8_t rhop[64], std::uint16_t nonce) {
    KeccakSponge sp(136);
    sp.absorb(rhop, 64);
    std::uint8_t n[2] = {static_cast<std::uint8_t>(nonce), static_cast<std::uint8_t>(nonce >> 8)};
    sp.absorb(n, 2);
    sp.finalize();
    int ctr = 0;
    while (ctr < 256) {
        std::uint8_t byte = 0;
        sp.squeeze(&byte, 1);
        const std::uint32_t t0 = byte & 0x0Fu;
        const std::uint32_t t1 = byte >> 4;
        if (t0 < 9u) a[ctr++] = kDsaEta - static_cast<std::int32_t>(t0);
        if (t1 < 9u && ctr < 256) a[ctr++] = kDsaEta - static_cast<std::int32_t>(t1);
    }
}

void expand_mask_poly(Poly& a, const std::uint8_t rhopp[64], std::uint16_t nonce) {
    KeccakSponge sp(136);
    sp.absorb(rhopp, 64);
    std::uint8_t n[2] = {static_cast<std::uint8_t>(nonce), static_cast<std::uint8_t>(nonce >> 8)};
    sp.absorb(n, 2);
    sp.finalize();
    std::uint8_t buf[640]{};
    sp.squeeze(buf, 640);
    for (int i = 0; i < 64; ++i) {
        const std::uint8_t* p = buf + 10 * i;
        std::int32_t t0 = static_cast<std::int32_t>(p[0]) | (static_cast<std::int32_t>(p[1]) << 8) | ((static_cast<std::int32_t>(p[2]) & 0x0F) << 16);
        std::int32_t t1 = (static_cast<std::int32_t>(p[2]) >> 4) | (static_cast<std::int32_t>(p[3]) << 4) | (static_cast<std::int32_t>(p[4]) << 12);
        std::int32_t t2 = static_cast<std::int32_t>(p[5]) | (static_cast<std::int32_t>(p[6]) << 8) | ((static_cast<std::int32_t>(p[7]) & 0x0F) << 16);
        std::int32_t t3 = (static_cast<std::int32_t>(p[7]) >> 4) | (static_cast<std::int32_t>(p[8]) << 4) | (static_cast<std::int32_t>(p[9]) << 12);
        a[4 * i + 0] = kDsaGamma1 - t0;
        a[4 * i + 1] = kDsaGamma1 - t1;
        a[4 * i + 2] = kDsaGamma1 - t2;
        a[4 * i + 3] = kDsaGamma1 - t3;
    }
}

void sample_in_ball(Poly& c, const std::uint8_t seed[kDsaCTildeBytes]) {
    KeccakSponge sp(136);
    sp.absorb(seed, kDsaCTildeBytes);
    sp.finalize();
    std::uint8_t signs_buf[8]{};
    sp.squeeze(signs_buf, 8);
    std::uint64_t signs = load_le64(signs_buf);
    c.fill(0);
    for (int i = 256 - kDsaTau; i < 256; ++i) {
        std::uint8_t b = 0;
        do {
            sp.squeeze(&b, 1);
        } while (b > i);
        c[i] = c[b];
        c[b] = 1 - 2 * static_cast<std::int32_t>(signs & 1u);
        signs >>= 1;
    }
}

void polyt1_pack(std::uint8_t* r, const Poly& a) {
    for (int i = 0; i < 64; ++i) {
        r[5 * i + 0] = static_cast<std::uint8_t>(a[4 * i + 0]);
        r[5 * i + 1] = static_cast<std::uint8_t>((a[4 * i + 0] >> 8) | (a[4 * i + 1] << 2));
        r[5 * i + 2] = static_cast<std::uint8_t>((a[4 * i + 1] >> 6) | (a[4 * i + 2] << 4));
        r[5 * i + 3] = static_cast<std::uint8_t>((a[4 * i + 2] >> 4) | (a[4 * i + 3] << 6));
        r[5 * i + 4] = static_cast<std::uint8_t>(a[4 * i + 3] >> 2);
    }
}
void polyt1_unpack(Poly& r, const std::uint8_t* a) {
    for (int i = 0; i < 64; ++i) {
        r[4 * i + 0] = (static_cast<std::int32_t>(a[5 * i + 0]) | (static_cast<std::int32_t>(a[5 * i + 1]) << 8)) & 0x3FF;
        r[4 * i + 1] = ((static_cast<std::int32_t>(a[5 * i + 1]) >> 2) | (static_cast<std::int32_t>(a[5 * i + 2]) << 6)) & 0x3FF;
        r[4 * i + 2] = ((static_cast<std::int32_t>(a[5 * i + 2]) >> 4) | (static_cast<std::int32_t>(a[5 * i + 3]) << 4)) & 0x3FF;
        r[4 * i + 3] = ((static_cast<std::int32_t>(a[5 * i + 3]) >> 6) | (static_cast<std::int32_t>(a[5 * i + 4]) << 2)) & 0x3FF;
    }
}

void polyt0_pack(std::uint8_t* r, const Poly& a) {
    for (int i = 0; i < 32; ++i) {
        std::uint32_t t[8];
        for (int j = 0; j < 8; ++j) t[j] = static_cast<std::uint32_t>((1 << (kDsaD - 1)) - a[8 * i + j]);
        r[13 * i + 0] = static_cast<std::uint8_t>(t[0]);
        r[13 * i + 1] = static_cast<std::uint8_t>((t[0] >> 8) | (t[1] << 5));
        r[13 * i + 2] = static_cast<std::uint8_t>(t[1] >> 3);
        r[13 * i + 3] = static_cast<std::uint8_t>((t[1] >> 11) | (t[2] << 2));
        r[13 * i + 4] = static_cast<std::uint8_t>((t[2] >> 6) | (t[3] << 7));
        r[13 * i + 5] = static_cast<std::uint8_t>(t[3] >> 1);
        r[13 * i + 6] = static_cast<std::uint8_t>((t[3] >> 9) | (t[4] << 4));
        r[13 * i + 7] = static_cast<std::uint8_t>(t[4] >> 4);
        r[13 * i + 8] = static_cast<std::uint8_t>((t[4] >> 12) | (t[5] << 1));
        r[13 * i + 9] = static_cast<std::uint8_t>((t[5] >> 7) | (t[6] << 6));
        r[13 * i + 10] = static_cast<std::uint8_t>(t[6] >> 2);
        r[13 * i + 11] = static_cast<std::uint8_t>((t[6] >> 10) | (t[7] << 3));
        r[13 * i + 12] = static_cast<std::uint8_t>(t[7] >> 5);
    }
}
void polyt0_unpack(Poly& r, const std::uint8_t* a) {
    for (int i = 0; i < 32; ++i) {
        std::uint32_t t[8];
        t[0] = (static_cast<std::uint32_t>(a[13 * i + 0]) | (static_cast<std::uint32_t>(a[13 * i + 1]) << 8)) & 0x1FFF;
        t[1] = ((static_cast<std::uint32_t>(a[13 * i + 1]) >> 5) | (static_cast<std::uint32_t>(a[13 * i + 2]) << 3) | (static_cast<std::uint32_t>(a[13 * i + 3]) << 11)) & 0x1FFF;
        t[2] = ((static_cast<std::uint32_t>(a[13 * i + 3]) >> 2) | (static_cast<std::uint32_t>(a[13 * i + 4]) << 6)) & 0x1FFF;
        t[3] = ((static_cast<std::uint32_t>(a[13 * i + 4]) >> 7) | (static_cast<std::uint32_t>(a[13 * i + 5]) << 1) | (static_cast<std::uint32_t>(a[13 * i + 6]) << 9)) & 0x1FFF;
        t[4] = ((static_cast<std::uint32_t>(a[13 * i + 6]) >> 4) | (static_cast<std::uint32_t>(a[13 * i + 7]) << 4) | (static_cast<std::uint32_t>(a[13 * i + 8]) << 12)) & 0x1FFF;
        t[5] = ((static_cast<std::uint32_t>(a[13 * i + 8]) >> 1) | (static_cast<std::uint32_t>(a[13 * i + 9]) << 7)) & 0x1FFF;
        t[6] = ((static_cast<std::uint32_t>(a[13 * i + 9]) >> 6) | (static_cast<std::uint32_t>(a[13 * i + 10]) << 2) | (static_cast<std::uint32_t>(a[13 * i + 11]) << 10)) & 0x1FFF;
        t[7] = ((static_cast<std::uint32_t>(a[13 * i + 11]) >> 3) | (static_cast<std::uint32_t>(a[13 * i + 12]) << 5)) & 0x1FFF;
        for (int j = 0; j < 8; ++j) r[8 * i + j] = (1 << (kDsaD - 1)) - static_cast<std::int32_t>(t[j]);
    }
}

void polyeta_pack(std::uint8_t* r, const Poly& a) {
    for (int i = 0; i < 128; ++i) {
        const std::uint8_t t0 = static_cast<std::uint8_t>(kDsaEta - a[2 * i + 0]);
        const std::uint8_t t1 = static_cast<std::uint8_t>(kDsaEta - a[2 * i + 1]);
        r[i] = t0 | static_cast<std::uint8_t>(t1 << 4);
    }
}
void polyeta_unpack(Poly& r, const std::uint8_t* a) {
    for (int i = 0; i < 128; ++i) {
        r[2 * i + 0] = kDsaEta - static_cast<std::int32_t>(a[i] & 0x0Fu);
        r[2 * i + 1] = kDsaEta - static_cast<std::int32_t>(a[i] >> 4);
    }
}

void polyz_pack(std::uint8_t* r, const Poly& a) {
    for (int i = 0; i < 128; ++i) {
        const std::uint32_t t0 = static_cast<std::uint32_t>(kDsaGamma1 - a[2 * i + 0]);
        const std::uint32_t t1 = static_cast<std::uint32_t>(kDsaGamma1 - a[2 * i + 1]);
        r[5 * i + 0] = static_cast<std::uint8_t>(t0);
        r[5 * i + 1] = static_cast<std::uint8_t>(t0 >> 8);
        r[5 * i + 2] = static_cast<std::uint8_t>((t0 >> 16) | (t1 << 4));
        r[5 * i + 3] = static_cast<std::uint8_t>(t1 >> 4);
        r[5 * i + 4] = static_cast<std::uint8_t>(t1 >> 12);
    }
}
void polyz_unpack(Poly& r, const std::uint8_t* a) {
    for (int i = 0; i < 128; ++i) {
        const std::uint32_t t0 = static_cast<std::uint32_t>(a[5 * i + 0]) | (static_cast<std::uint32_t>(a[5 * i + 1]) << 8) | ((static_cast<std::uint32_t>(a[5 * i + 2]) & 0x0Fu) << 16);
        const std::uint32_t t1 = (static_cast<std::uint32_t>(a[5 * i + 2]) >> 4) | (static_cast<std::uint32_t>(a[5 * i + 3]) << 4) | (static_cast<std::uint32_t>(a[5 * i + 4]) << 12);
        r[2 * i + 0] = kDsaGamma1 - static_cast<std::int32_t>(t0);
        r[2 * i + 1] = kDsaGamma1 - static_cast<std::int32_t>(t1);
    }
}

void polyw1_pack(std::uint8_t* r, const Poly& a) {
    for (int i = 0; i < 128; ++i) {
        r[i] = static_cast<std::uint8_t>((a[2 * i + 0] & 0x0F) | ((a[2 * i + 1] & 0x0F) << 4));
    }
}

} // namespace

Bytes sha256(const std::uint8_t* data, std::size_t len) {
    Sha256State st;
    if (data != nullptr && len > 0) st.update(data, len);
    return st.finish();
}

Bytes sha256(std::string_view s) {
    return sha256(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

std::string sha256_hex(const std::uint8_t* data, std::size_t len) {
    const Bytes d = sha256(data, len);
    return bytes_to_hex(d.data(), d.size());
}

Bytes sha512(const std::uint8_t* data, std::size_t len) {
    Sha512State st;
    if (data != nullptr && len > 0) st.update(data, len);
    return st.finish();
}

Bytes shake128(const std::uint8_t* data, std::size_t len, std::size_t out_len) {
    KeccakSponge sp(168);
    if (data != nullptr && len > 0) sp.absorb(data, len);
    sp.finalize();
    Bytes out(out_len);
    if (out_len > 0) sp.squeeze(out.data(), out_len);
    return out;
}

Bytes shake256(const std::uint8_t* data, std::size_t len, std::size_t out_len) {
    KeccakSponge sp(136);
    if (data != nullptr && len > 0) sp.absorb(data, len);
    sp.finalize();
    Bytes out(out_len);
    if (out_len > 0) sp.squeeze(out.data(), out_len);
    return out;
}

std::string bytes_to_hex(const std::uint8_t* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0x0Fu]);
    }
    return out;
}

bool hex_to_bytes(std::string_view hex, Bytes& out) {
    if (hex.size() % 2 != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nib = [](char c, int& v) {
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
    Bytes az = sha512(seed.data(), seed.size());
    az[0] &= 248;
    az[31] &= 63;
    az[31] |= 64;
    const GeP3 A = ge_scalarmult(az.data(), ed_base());
    ge_p3_tobytes(pk.data(), A);
    std::memcpy(sk.data(), seed.data(), 32);
    std::memcpy(sk.data() + 32, pk.data(), 32);
}

Bytes ed25519_sign(const std::uint8_t* msg, std::size_t msg_len, const std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk) {
    Bytes az = sha512(sk.data(), 32);
    az[0] &= 248;
    az[31] &= 63;
    az[31] |= 64;

    Sha512State r_st;
    r_st.update(az.data() + 32, 32);
    if (msg != nullptr && msg_len > 0) r_st.update(msg, msg_len);
    Bytes r = r_st.finish();
    sc_reduce(r.data());

    const GeP3 R = ge_scalarmult(r.data(), ed_base());
    Bytes sig(64);
    ge_p3_tobytes(sig.data(), R);

    Sha512State k_st;
    k_st.update(sig.data(), 32);
    k_st.update(sk.data() + 32, 32);
    if (msg != nullptr && msg_len > 0) k_st.update(msg, msg_len);
    Bytes hram = k_st.finish();
    sc_reduce(hram.data());

    sc_muladd(sig.data() + 32, hram.data(), az.data(), r.data());
    return sig;
}

bool ed25519_verify(const std::uint8_t* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len) {
    if (sig == nullptr || pk == nullptr || sig_len != 64 || pk_len != 32) return false;
    if (!sc_is_canonical(sig + 32)) return false;

    GeP3 A_neg;
    if (!ge_frombytes_negate_vartime(A_neg, pk)) return false;

    Sha512State st;
    st.update(sig, 32);
    st.update(pk, 32);
    if (msg != nullptr && msg_len > 0) st.update(msg, msg_len);
    Bytes h = st.finish();
    sc_reduce(h.data());

    const GeP3 sB = ge_scalarmult(sig + 32, ed_base());
    const GeP3 hNegA = ge_scalarmult(h.data(), A_neg);
    GeP3 Rcheck;
    ge_add(Rcheck, sB, hNegA);
    std::uint8_t rbytes[32];
    ge_p3_tobytes(rbytes, Rcheck);
    std::uint8_t diff = 0;
    for (int i = 0; i < 32; ++i) diff |= (rbytes[i] ^ sig[i]);
    return diff == 0;
}

platform::Status mldsa65_keypair_from_seed(const std::array<std::uint8_t, kMlDsa65SeedBytes>& xi,
                                 Bytes& pk_out, Bytes& sk_out) {
    KeccakSponge sp(136);
    sp.absorb(xi.data(), xi.size());
    const std::uint8_t kl[2] = {static_cast<std::uint8_t>(kDsaK), static_cast<std::uint8_t>(kDsaL)};
    sp.absorb(kl, 2);
    sp.finalize();
    std::uint8_t seedbuf[128];
    sp.squeeze(seedbuf, 128);
    const std::uint8_t* rho = seedbuf;
    const std::uint8_t* rhop = seedbuf + 32;
    const std::uint8_t* K = seedbuf + 96;

    std::array<std::array<Poly, kDsaL>, kDsaK> A{};
    for (int i = 0; i < kDsaK; ++i) {
        for (int j = 0; j < kDsaL; ++j) {
            rej_ntt_poly(A[i][j], rho, static_cast<std::uint8_t>(j), static_cast<std::uint8_t>(i));
        }
    }
    std::array<Poly, kDsaL> s1{};
    std::array<Poly, kDsaK> s2{};
    for (int i = 0; i < kDsaL; ++i) expand_s_poly(s1[i], rhop, static_cast<std::uint16_t>(i));
    for (int i = 0; i < kDsaK; ++i) expand_s_poly(s2[i], rhop, static_cast<std::uint16_t>(kDsaL + i));

    auto s1_hat = s1;
    for (auto& p : s1_hat) poly_ntt(p);

    std::array<Poly, kDsaK> t1{}, t0{};
    for (int i = 0; i < kDsaK; ++i) {
        Poly t{};
        for (int j = 0; j < kDsaL; ++j) {
            Poly prod{};
            poly_pointwise_montgomery(prod, A[i][j], s1_hat[j]);
            poly_add(t, t, prod);
        }
        poly_reduce(t);
        poly_invntt_tomont(t);
        poly_add(t, t, s2[i]);
        poly_freeze(t);
        for (int n = 0; n < 256; ++n) power2round(t[n], t1[i][n], t0[i][n]);
    }

    pk_out.assign(kMlDsa65PublicKeyBytes, 0);
    std::memcpy(pk_out.data(), rho, 32);
    for (int i = 0; i < kDsaK; ++i) polyt1_pack(pk_out.data() + 32 + i * 320, t1[i]);

    Bytes tr = shake256(pk_out.data(), pk_out.size(), 64);

    sk_out.assign(kMlDsa65SecretKeyBytes, 0);
    std::size_t off = 0;
    std::memcpy(sk_out.data() + off, rho, 32); off += 32;
    std::memcpy(sk_out.data() + off, K, 32); off += 32;
    std::memcpy(sk_out.data() + off, tr.data(), 64); off += 64;
    for (int i = 0; i < kDsaL; ++i) { polyeta_pack(sk_out.data() + off, s1[i]); off += 128; }
    for (int i = 0; i < kDsaK; ++i) { polyeta_pack(sk_out.data() + off, s2[i]); off += 128; }
    for (int i = 0; i < kDsaK; ++i) { polyt0_pack(sk_out.data() + off, t0[i]); off += 416; }
    return ok_status();
}

platform::Status mldsa65_sign(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sk, std::size_t sk_len, Bytes& sig_out) {
    if (sk == nullptr || sk_len != kMlDsa65SecretKeyBytes) {
        return refused_status(Code::invalid, "invalid ML-DSA-65 secret key length");
    }
    const std::uint8_t* rho = sk;
    const std::uint8_t* K = sk + 32;
    const std::uint8_t* tr = sk + 64;
    std::size_t off = 128;

    std::array<Poly, kDsaL> s1{};
    std::array<Poly, kDsaK> s2{}, t0{};
    for (int i = 0; i < kDsaL; ++i) { polyeta_unpack(s1[i], sk + off); poly_ntt(s1[i]); off += 128; }
    for (int i = 0; i < kDsaK; ++i) { polyeta_unpack(s2[i], sk + off); poly_ntt(s2[i]); off += 128; }
    for (int i = 0; i < kDsaK; ++i) { polyt0_unpack(t0[i], sk + off); poly_ntt(t0[i]); off += 416; }

    // FIPS 204 pure ML-DSA M' = 0x00 || 0x00 || M -> mu = SHAKE256(tr || M', 64)
    KeccakSponge mu_sp(136);
    mu_sp.absorb(tr, 64);
    const std::uint8_t dom[2] = {0x00u, 0x00u};
    mu_sp.absorb(dom, 2);
    if (msg != nullptr && msg_len > 0) mu_sp.absorb(msg, msg_len);
    mu_sp.finalize();
    std::uint8_t mu[64];
    mu_sp.squeeze(mu, 64);

    // Deterministic signing with rnd = 0^32 (FIPS 204 Section 5.2).
    KeccakSponge rpp_sp(136);
    rpp_sp.absorb(K, 32);
    std::uint8_t zeros[32]{};
    rpp_sp.absorb(zeros, 32);
    rpp_sp.absorb(mu, 64);
    rpp_sp.finalize();
    std::uint8_t rhopp[64];
    rpp_sp.squeeze(rhopp, 64);

    std::array<std::array<Poly, kDsaL>, kDsaK> A{};
    for (int i = 0; i < kDsaK; ++i) {
        for (int j = 0; j < kDsaL; ++j) {
            rej_ntt_poly(A[i][j], rho, static_cast<std::uint8_t>(j), static_cast<std::uint8_t>(i));
        }
    }

    std::uint16_t kappa = 0;
    for (;;) {
        std::array<Poly, kDsaL> y{}, y_hat{}, z{};
        for (int j = 0; j < kDsaL; ++j) {
            expand_mask_poly(y[j], rhopp, kappa++);
            y_hat[j] = y[j];
            poly_ntt(y_hat[j]);
        }

        std::array<Poly, kDsaK> w{}, w1{}, w0{};
        for (int i = 0; i < kDsaK; ++i) {
            for (int j = 0; j < kDsaL; ++j) {
                Poly prod{};
                poly_pointwise_montgomery(prod, A[i][j], y_hat[j]);
                poly_add(w[i], w[i], prod);
            }
            poly_reduce(w[i]);
            poly_invntt_tomont(w[i]);
            poly_freeze(w[i]);
            for (int n = 0; n < 256; ++n) decompose(w[i][n], w1[i][n], w0[i][n]);
        }

        std::uint8_t w1_packed[kDsaK * 128];
        for (int i = 0; i < kDsaK; ++i) polyw1_pack(w1_packed + i * 128, w1[i]);

        KeccakSponge ch_sp(136);
        ch_sp.absorb(mu, 64);
        ch_sp.absorb(w1_packed, sizeof(w1_packed));
        ch_sp.finalize();
        std::uint8_t c_tilde[kDsaCTildeBytes];
        ch_sp.squeeze(c_tilde, kDsaCTildeBytes);

        Poly cp{};
        sample_in_ball(cp, c_tilde);
        poly_ntt(cp);

        bool reject = false;
        for (int j = 0; j < kDsaL; ++j) {
            Poly cs1{};
            poly_pointwise_montgomery(cs1, cp, s1[j]);
            poly_invntt_tomont(cs1);
            poly_add(z[j], y[j], cs1);
            poly_reduce(z[j]);
            if (poly_chknorm(z[j], kDsaGamma1 - kDsaBeta)) { reject = true; break; }
        }
        if (reject) continue;

        std::array<Poly, kDsaK> r0{}, h{};
        for (int i = 0; i < kDsaK; ++i) {
            Poly cs2{};
            poly_pointwise_montgomery(cs2, cp, s2[i]);
            poly_invntt_tomont(cs2);
            poly_reduce(cs2);
            poly_sub(r0[i], w0[i], cs2);
            poly_reduce(r0[i]);
            if (poly_chknorm(r0[i], kDsaGamma2 - kDsaBeta)) { reject = true; break; }
        }
        if (reject) continue;

        int hint_count = 0;
        for (int i = 0; i < kDsaK; ++i) {
            Poly ct0{};
            poly_pointwise_montgomery(ct0, cp, t0[i]);
            poly_invntt_tomont(ct0);
            poly_reduce(ct0);
            if (poly_chknorm(ct0, kDsaGamma2)) { reject = true; break; }
            Poly w0_ct0{};
            poly_add(w0_ct0, r0[i], ct0);
            for (int n = 0; n < 256; ++n) {
                h[i][n] = make_hint(w0_ct0[n], w1[i][n]);
                hint_count += h[i][n];
            }
        }
        if (reject || hint_count > kDsaOmega) continue;

        sig_out.assign(kMlDsa65SignatureBytes, 0);
        std::memcpy(sig_out.data(), c_tilde, kDsaCTildeBytes);
        for (int j = 0; j < kDsaL; ++j) polyz_pack(sig_out.data() + kDsaCTildeBytes + j * 640, z[j]);
        std::uint8_t* hbuf = sig_out.data() + kDsaCTildeBytes + kDsaL * 640;
        std::memset(hbuf, 0, kDsaOmega + kDsaK);
        int k = 0;
        for (int i = 0; i < kDsaK; ++i) {
            for (int n = 0; n < 256; ++n) {
                if (h[i][n] != 0) hbuf[k++] = static_cast<std::uint8_t>(n);
            }
            hbuf[kDsaOmega + i] = static_cast<std::uint8_t>(k);
        }
        return ok_status();
    }
}

bool mldsa65_verify(const std::uint8_t* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len) {
    if (pk == nullptr || sig == nullptr || pk_len != kMlDsa65PublicKeyBytes || sig_len != kMlDsa65SignatureBytes) {
        return false;
    }
    const std::uint8_t* rho = pk;
    const std::uint8_t* c_tilde = sig;

    std::array<Poly, kDsaK> t1{};
    for (int i = 0; i < kDsaK; ++i) polyt1_unpack(t1[i], pk + 32 + i * 320);

    std::array<Poly, kDsaL> z{};
    for (int j = 0; j < kDsaL; ++j) {
        polyz_unpack(z[j], sig + kDsaCTildeBytes + j * 640);
        if (poly_chknorm(z[j], kDsaGamma1 - kDsaBeta)) return false;
    }

    // Unpack & validate hint encoding strictly (FIPS 204 Algorithm 21 HintBitUnpack).
    std::array<Poly, kDsaK> h{};
    const std::uint8_t* hbuf = sig + kDsaCTildeBytes + kDsaL * 640;
    int k = 0;
    for (int i = 0; i < kDsaK; ++i) {
        if (hbuf[kDsaOmega + i] < k || hbuf[kDsaOmega + i] > kDsaOmega) return false;
        for (int idx = k; idx < hbuf[kDsaOmega + i]; ++idx) {
            if (idx > k && hbuf[idx] <= hbuf[idx - 1]) return false;
            h[i][hbuf[idx]] = 1;
        }
        k = hbuf[kDsaOmega + i];
    }
    for (int idx = k; idx < kDsaOmega; ++idx) {
        if (hbuf[idx] != 0) return false;
    }

    Bytes tr = shake256(pk, pk_len, 64);
    KeccakSponge mu_sp(136);
    mu_sp.absorb(tr.data(), tr.size());
    const std::uint8_t dom[2] = {0x00u, 0x00u};
    mu_sp.absorb(dom, 2);
    if (msg != nullptr && msg_len > 0) mu_sp.absorb(msg, msg_len);
    mu_sp.finalize();
    std::uint8_t mu[64];
    mu_sp.squeeze(mu, 64);

    Poly cp{};
    sample_in_ball(cp, c_tilde);
    poly_ntt(cp);
    for (int j = 0; j < kDsaL; ++j) poly_ntt(z[j]);

    std::uint8_t w1_packed[kDsaK * 128];
    for (int i = 0; i < kDsaK; ++i) {
        Poly acc{};
        for (int j = 0; j < kDsaL; ++j) {
            Poly Aij{}, prod{};
            rej_ntt_poly(Aij, rho, static_cast<std::uint8_t>(j), static_cast<std::uint8_t>(i));
            poly_pointwise_montgomery(prod, Aij, z[j]);
            poly_add(acc, acc, prod);
        }
        poly_shiftl(t1[i]);
        poly_ntt(t1[i]);
        Poly ct1{};
        poly_pointwise_montgomery(ct1, cp, t1[i]);
        poly_sub(acc, acc, ct1);
        poly_reduce(acc);
        poly_invntt_tomont(acc);
        poly_freeze(acc);

        Poly w1{};
        for (int n = 0; n < 256; ++n) w1[n] = use_hint(acc[n], h[i][n]);
        polyw1_pack(w1_packed + i * 128, w1);
    }

    KeccakSponge ch_sp(136);
    ch_sp.absorb(mu, 64);
    ch_sp.absorb(w1_packed, sizeof(w1_packed));
    ch_sp.finalize();
    std::uint8_t c_check[kDsaCTildeBytes];
    ch_sp.squeeze(c_check, kDsaCTildeBytes);

    std::uint8_t diff = 0;
    for (int i = 0; i < kDsaCTildeBytes; ++i) diff |= (c_tilde[i] ^ c_check[i]);
    return diff == 0;
}

namespace {

std::string_view trim_ws(std::string_view s) {
    const auto a = s.find_first_not_of(" \t");
    return a == std::string_view::npos ? std::string_view{} : s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

std::vector<std::string_view> split_ws(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    while (pos < s.size()) {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
        if (pos >= s.size()) break;
        const std::size_t end = s.find_first_of(" \t", pos);
        out.push_back(end == std::string_view::npos ? s.substr(pos) : s.substr(pos, end - pos));
        pos = (end == std::string_view::npos) ? s.size() : end;
    }
    return out;
}

bool valid_key_id(std::string_view id) {
    if (id.empty() || id.size() > 64 || id == "-") return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

}  // namespace

platform::Status parse_trusted_keys(const std::string& text, const std::string& source, std::vector<TrustedKey>& out) {
    out.clear();
    if (text.size() > kMaxTrustedKeysBytes) {
        return {Code::too_long, 0, source + ": trusted_keys exceeds limit"};
    }
    std::vector<TrustedKey> parsed;
    for (std::size_t pos = 0, ln = 1; pos < text.size(); ++ln) {
        const std::size_t nl = text.find('\n', pos);
        std::string_view line(text.data() + pos, (nl == std::string::npos ? text.size() : nl) - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        line = trim_ws(line);
        if (line.empty() || line[0] == '#') continue;
        const auto parts = split_ws(line);
        if (parts.size() != 3 || !valid_key_id(parts[0])) {
            return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": expected '<key_id> <ed25519_hex> <mldsa65_hex>'"};
        }
        Bytes ed_pk, pq_pk;
        if (!hex_to_bytes(parts[1], ed_pk) || ed_pk.size() != kEd25519PublicKeyBytes) {
            return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": bad Ed25519 public key"};
        }
        if (!hex_to_bytes(parts[2], pq_pk) || pq_pk.size() != kMlDsa65PublicKeyBytes) {
            return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": bad ML-DSA-65 public key"};
        }
        for (const auto& existing : parsed) {
            if (existing.id == parts[0]) {
                return {Code::invalid, 0, source + " line " + std::to_string(ln) + ": duplicate key_id '" + std::string(parts[0]) + "'"};
            }
        }
        TrustedKey tk;
        tk.id = std::string(parts[0]);
        std::memcpy(tk.ed25519_pk.data(), ed_pk.data(), kEd25519PublicKeyBytes);
        tk.mldsa65_pk = std::move(pq_pk);
        parsed.push_back(std::move(tk));
    }
    if (parsed.empty()) {
        return {Code::invalid, 0, source + ": trusted_keys contains no keys"};
    }
    out = std::move(parsed);
    return Status{};
}

platform::Status load_trusted_keys(const std::string& root, std::vector<TrustedKey>& out) {
    out.clear();
    if (root.empty()) return {Code::invalid, 0, "load_trusted_keys: empty root"};
    const std::string path = root + "/trusted_keys";
    std::string text;
    platform::Status s = platform::read_file(path, kMaxTrustedKeysBytes, text);
    if (!s.ok()) {
        if (s.code == Code::not_found) {
            return {Code::not_found, s.os_error, "trusted_keys missing at " + path + "; refusing unsigned/unpinned builds"};
        }
        return s;
    }
    return parse_trusted_keys(text, path, out);
}

Bytes build_app_signing_payload(std::string_view content_hash, std::uint32_t schema_major, std::uint32_t schema_minor,
                                std::uint64_t min_epoch, std::uint64_t cur_epoch,
                                const Bytes& server_sha256, const Bytes& window_sha256) {
    Bytes out;
    auto push_z = [&](std::string_view sv) {
        out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(sv.data()),
                   reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
        out.push_back(0x00u);
    };
    auto push_u32 = [&](std::uint32_t v) {
        std::uint8_t b[4]{};
        store_be32(b, v);
        out.insert(out.end(), b, b + 4);
    };
    auto push_u64 = [&](std::uint64_t v) {
        std::uint8_t b[8]{};
        store_be64(b, v);
        out.insert(out.end(), b, b + 8);
    };
    push_z("nexus-core-app-v1");
    push_z(content_hash);
    push_u32(schema_major);
    push_u32(schema_minor);
    push_u64(min_epoch);
    push_u64(cur_epoch);
    out.insert(out.end(), server_sha256.begin(), server_sha256.end());
    out.insert(out.end(), window_sha256.begin(), window_sha256.end());
    return out;
}

platform::Status sign_app_signature(std::string_view key_id, const Bytes& payload,
                          const std::array<std::uint8_t, kEd25519SecretKeyBytes>& ed_sk,
                          const Bytes& mldsa_sk, std::string& out_sig) {
    if (!valid_key_id(key_id)) return {Code::invalid, 0, "sign_app_signature: invalid key_id"};
    const Bytes ed_sig = ed25519_sign(payload.data(), payload.size(), ed_sk);
    Bytes pq_sig;
    platform::Status s = mldsa65_sign(payload.data(), payload.size(), mldsa_sk.data(), mldsa_sk.size(), pq_sig);
    if (!s.ok()) return s;
    out_sig = "NXSIG1 " + std::string(key_id) + " " +
              bytes_to_hex(ed_sig.data(), ed_sig.size()) + " " +
              bytes_to_hex(pq_sig.data(), pq_sig.size());
    return Status{};
}

platform::Status verify_app_signature(const std::vector<TrustedKey>& keys, const Bytes& payload, std::string_view signature) {
    if (keys.empty()) return {Code::invalid, 0, "verify_app_signature: no trusted keys loaded"};
    const std::string_view trimmed = trim_ws(signature);
    if (trimmed.empty() || trimmed == "-") {
        return {Code::invalid, 0, "verify_app_signature: unsigned package refused"};
    }
    const auto parts = split_ws(trimmed);
    if (parts.size() != 4 || parts[0] != "NXSIG1") {
        return {Code::invalid, 0, "verify_app_signature: malformed hybrid signature envelope (expected NXSIG1)"};
    }
    const std::string_view key_id = parts[1];
    if (!valid_key_id(key_id)) {
        return {Code::invalid, 0, "verify_app_signature: invalid key_id"};
    }
    if (parts[2].empty() || parts[2] == "-") {
        return {Code::invalid, 0, "verify_app_signature: missing Ed25519 signature (PQ-only refused)"};
    }
    if (parts[3].empty() || parts[3] == "-") {
        return {Code::invalid, 0, "verify_app_signature: missing ML-DSA-65 signature (classical-only refused)"};
    }
    Bytes ed_sig, pq_sig;
    if (!hex_to_bytes(parts[2], ed_sig) || ed_sig.size() != kEd25519SignatureBytes) {
        return {Code::invalid, 0, "verify_app_signature: malformed Ed25519 signature"};
    }
    if (!hex_to_bytes(parts[3], pq_sig) || pq_sig.size() != kMlDsa65SignatureBytes) {
        return {Code::invalid, 0, "verify_app_signature: malformed ML-DSA-65 signature (classical-only refused)"};
    }
    const TrustedKey* matched = nullptr;
    for (const auto& k : keys) {
        if (k.id == key_id) {
            matched = &k;
            break;
        }
    }
    if (matched == nullptr) {
        return {Code::invalid, 0, "verify_app_signature: untrusted key_id '" + std::string(key_id) + "'"};
    }
    if (!ed25519_verify(payload.data(), payload.size(), ed_sig.data(), ed_sig.size(),
                        matched->ed25519_pk.data(), matched->ed25519_pk.size())) {
        return {Code::invalid, 0, "verify_app_signature: Ed25519 verification failed"};
    }
    if (!mldsa65_verify(payload.data(), payload.size(), pq_sig.data(), pq_sig.size(),
                        matched->mldsa65_pk.data(), matched->mldsa65_pk.size())) {
        return {Code::invalid, 0, "verify_app_signature: ML-DSA-65 verification failed"};
    }
    return Status{};
}

}  // namespace nexus::core::crypto
