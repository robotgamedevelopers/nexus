// nexus application: MD5 and HMAC-MD5 for SMTP AUTH CRAM-MD5 (cram_md5.h).
#include "app/outbound/cram_md5.h"

#include <cstring>

namespace nexus::app::outbound {
namespace {

constexpr std::uint32_t kK[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
constexpr int kR[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9,  14, 20, 5, 9,
                        14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                        4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

std::uint32_t rotl(std::uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

void block(std::uint32_t h[4], const std::uint8_t* p) {
    std::uint32_t m[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = std::uint32_t(p[i * 4]) | (std::uint32_t(p[i * 4 + 1]) << 8) | (std::uint32_t(p[i * 4 + 2]) << 16) |
               (std::uint32_t(p[i * 4 + 3]) << 24);
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; ++i) {
        std::uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        const std::uint32_t t = d;
        d = c;
        c = b;
        b = b + rotl(a + f + kK[i] + m[g], kR[i]);
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    vault::wipe_memory(m, sizeof m);
}

}  // namespace

void md5(const std::uint8_t* data, std::size_t size, std::uint8_t out[16]) {
    std::uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    std::size_t i = 0;
    for (; i + 64 <= size; i += 64) block(h, data + i);
    std::uint8_t tail[128] = {};
    const std::size_t rest = size - i;
    if (rest > 0) std::memcpy(tail, data + i, rest);
    tail[rest] = 0x80;
    const std::size_t len = rest < 56 ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(size) * 8u;
    for (int k = 0; k < 8; ++k) tail[len - 8 + static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(bits >> (8 * k));
    block(h, tail);
    if (len == 128) block(h, tail + 64);
    for (int k = 0; k < 4; ++k) {
        for (int j = 0; j < 4; ++j) out[k * 4 + j] = static_cast<std::uint8_t>(h[k] >> (8 * j));
    }
    vault::wipe_memory(tail, sizeof tail);
    vault::wipe_memory(h, sizeof h);
}

std::string hmac_md5_hex(const vault::SecretBytes& key, std::string_view challenge) {
    std::uint8_t k[64] = {};
    if (key.size() > 64) md5(key.data(), key.size(), k);
    else if (!key.empty()) std::memcpy(k, key.data(), key.size());
    vault::SecretBytes inner(64 + challenge.size());
    for (int i = 0; i < 64; ++i) inner.data()[i] = static_cast<std::uint8_t>(k[i] ^ 0x36u);
    if (!challenge.empty()) std::memcpy(inner.data() + 64, challenge.data(), challenge.size());
    std::uint8_t inner_hash[16];
    md5(inner.data(), inner.size(), inner_hash);
    vault::SecretBytes outer(64 + 16);
    for (int i = 0; i < 64; ++i) outer.data()[i] = static_cast<std::uint8_t>(k[i] ^ 0x5cu);
    std::memcpy(outer.data() + 64, inner_hash, 16);
    std::uint8_t mac[16];
    md5(outer.data(), outer.size(), mac);
    vault::wipe_memory(k, sizeof k);
    vault::wipe_memory(inner_hash, sizeof inner_hash);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t b : mac) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

}  // namespace nexus::app::outbound
