#include "app/engine/prompt_shot.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

namespace nexus::app::engine {
namespace {

constexpr std::size_t kLimit = 32u * 1024u * 1024u;
constexpr char kFailed[] = "The clipboard image could not be read within the 32 MiB limit.";
constexpr std::uint8_t kPng[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

PromptShot failed_shot() {
    PromptShot shot;
    shot.failed = kFailed;
    return shot;
}

bool png_signature(const std::uint8_t* bytes, std::size_t size) {
    return bytes != nullptr && size >= sizeof(kPng) && std::memcmp(bytes, kPng, sizeof(kPng)) == 0;
}

void put_be32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8);
    p[3] = static_cast<std::uint8_t>(v);
}

std::uint32_t read_be32(const std::uint8_t* p) {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) |
           std::uint32_t{p[3]};
}

std::uint32_t png_crc(const std::uint8_t* data, std::size_t len) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256u; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                if ((c & 1u) != 0u) c = 0xEDB88320u ^ (c >> 1u);
                else c >>= 1u;
            }
            t[n] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < len; ++i) {
        const std::uint32_t idx = (crc ^ data[i]) & 0xffu;
        crc = table[idx] ^ (crc >> 8);
    }
    return ~crc;
}

std::uint32_t adler32(const std::uint8_t* data, std::size_t len) {
    std::uint32_t s1 = 1u;
    std::uint32_t s2 = 0u;
    while (len != 0u) {
        const std::size_t n = len > 5552u ? std::size_t{5552u} : len;
        len -= n;
        for (std::size_t i = 0; i < n; ++i) {
            s1 += data[i];
            s2 += s1;
        }
        data += n;
        s1 %= 65521u;
        s2 %= 65521u;
    }
    return (s2 << 16) | s1;
}

PromptShot encode(const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height, std::size_t stride) {
    const std::uint64_t tight64 = std::uint64_t{width} * 4u;
    const std::uint64_t row64 = tight64 + 1u;
    const std::uint64_t raw64 = row64 * std::uint64_t{height};
    constexpr std::uint64_t kBlock = 65535u;
    const std::uint64_t blocks = (raw64 + kBlock - 1u) / kBlock;
    const std::uint64_t zlib64 = 2u + blocks * 5u + raw64 + 4u;
    const std::uint64_t png64 = 57u + zlib64;
    if (png64 > kLimit) return failed_shot();

    const std::size_t tight = static_cast<std::size_t>(tight64);
    const std::size_t row = static_cast<std::size_t>(row64);
    const std::size_t raw_n = static_cast<std::size_t>(raw64);
    const std::size_t zlib_n = static_cast<std::size_t>(zlib64);
    const std::size_t png_n = static_cast<std::size_t>(png64);

    std::vector<std::uint8_t> raw(raw_n);
    for (std::uint32_t y = 0; y < height; ++y) {
        std::uint8_t* dst = raw.data() + static_cast<std::size_t>(y) * row;
        dst[0] = 0;
        std::memcpy(dst + 1, pixels + static_cast<std::size_t>(y) * stride, tight);
    }
    const std::uint32_t sum = adler32(raw.data(), raw.size());

    std::vector<std::uint8_t> out(png_n);
    std::memcpy(out.data(), kPng, sizeof(kPng));
    std::size_t at = sizeof(kPng);

    put_be32(out.data() + at, 13u);
    at += 4;
    const std::size_t ihdr = at;
    std::memcpy(out.data() + at, "IHDR", 4);
    at += 4;
    put_be32(out.data() + at, width);
    at += 4;
    put_be32(out.data() + at, height);
    at += 4;
    out[at++] = 8;
    out[at++] = 6;
    out[at++] = 0;
    out[at++] = 0;
    out[at++] = 0;
    put_be32(out.data() + at, png_crc(out.data() + ihdr, at - ihdr));
    at += 4;

    put_be32(out.data() + at, static_cast<std::uint32_t>(zlib_n));
    at += 4;
    const std::size_t idat = at;
    std::memcpy(out.data() + at, "IDAT", 4);
    at += 4;
    const std::size_t zlib_at = at;
    out[at++] = 0x78;
    out[at++] = 0x01;
    std::size_t produced = 0;
    while (produced < raw_n) {
        const std::size_t n = raw_n - produced > 65535u ? std::size_t{65535u} : raw_n - produced;
        const bool last = produced + n == raw_n;
        out[at++] = last ? std::uint8_t{1} : std::uint8_t{0};
        const auto len = static_cast<std::uint16_t>(n);
        const auto nlen = static_cast<std::uint16_t>(~std::uint32_t{len});
        out[at++] = static_cast<std::uint8_t>(len);
        out[at++] = static_cast<std::uint8_t>(len >> 8);
        out[at++] = static_cast<std::uint8_t>(nlen);
        out[at++] = static_cast<std::uint8_t>(nlen >> 8);
        std::memcpy(out.data() + at, raw.data() + produced, n);
        at += n;
        produced += n;
    }
    put_be32(out.data() + at, sum);
    at += 4;
    if (at != zlib_at + zlib_n) return failed_shot();
    put_be32(out.data() + at, png_crc(out.data() + idat, at - idat));
    at += 4;

    put_be32(out.data() + at, 0u);
    at += 4;
    const std::size_t iend = at;
    std::memcpy(out.data() + at, "IEND", 4);
    at += 4;
    put_be32(out.data() + at, png_crc(out.data() + iend, 4));
    at += 4;

    if (at != out.size() || out.size() < 24 || std::memcmp(out.data(), kPng, sizeof(kPng)) != 0 ||
        read_be32(out.data() + 16) != width || read_be32(out.data() + 20) != height)
        return failed_shot();

    PromptShot shot;
    shot.ok = true;
    shot.bytes = std::move(out);
    return shot;
}

}  // namespace

PromptShot prompt_shot(const std::uint8_t* bytes, std::size_t size, const std::uint8_t* pixels,
                       std::uint32_t width, std::uint32_t height, std::size_t stride) {
    if (png_signature(bytes, size)) {
        if (size > kLimit) return failed_shot();
        PromptShot shot;
        shot.ok = true;
        shot.bytes.assign(bytes, bytes + size);
        return shot;
    }
    if (pixels == nullptr || width == 0u || height == 0u) return failed_shot();
    if (std::uint64_t{width} * height > kLimit) return failed_shot();
    const std::size_t tight = static_cast<std::size_t>(width) * 4u;
    if (stride < tight || stride > std::numeric_limits<std::size_t>::max() / height) return failed_shot();
    return encode(pixels, width, height, stride);
}

}  // namespace nexus::app::engine
