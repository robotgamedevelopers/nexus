// The extent a JPEG's, a WebP's and a GIF's own bytes give, and the bounds on one image: the server checks a reply's image with it before the bytes leave
// (app/engine/reply_image.cpp), and the window sizes the picture's place by it when they arrive (app/window/transcript.cpp).
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace nexus::app::common::image_extent {

using Bytes = std::vector<std::uint8_t>;

inline std::uint32_t be16(const Bytes& b, std::size_t at) { return (std::uint32_t(b[at]) << 8) | b[at + 1]; }
inline std::uint32_t be32(const Bytes& b, std::size_t at) { return (be16(b, at) << 16) | be16(b, at + 2); }
inline std::uint32_t le16(const Bytes& b, std::size_t at) { return std::uint32_t(b[at]) | (std::uint32_t(b[at + 1]) << 8); }
inline std::uint32_t le24(const Bytes& b, std::size_t at) { return le16(b, at) | (std::uint32_t(b[at + 2]) << 16); }
inline std::uint32_t le32(const Bytes& b, std::size_t at) { return le16(b, at) | (le16(b, at + 2) << 16); }

inline bool same(const Bytes& b, std::size_t at, std::string_view s) {
    return at + s.size() <= b.size() && std::equal(s.begin(), s.end(), b.begin() + static_cast<std::ptrdiff_t>(at),
                                                   [](char c, std::uint8_t u) { return std::uint8_t(c) == u; });
}

// The extent a JPEG's first start-of-frame gives, walking its markers from the start of the image.
inline bool jpeg_extent(const Bytes& b, std::uint32_t* w, std::uint32_t* h) {
    std::size_t at = 2;
    while (at + 4 <= b.size()) {
        if (b[at] != 0xff) return false;
        const std::uint8_t marker = b[at + 1];
        if (marker == 0xff) { ++at; continue; }  // fill bytes
        if (marker == 0xd8 || (marker >= 0xd0 && marker <= 0xd7) || marker == 0x01) { at += 2; continue; }
        if (marker == 0xd9 || marker == 0xda) return false;  // end or scan before any frame
        const std::uint32_t length = be16(b, at + 2);
        if (length < 2) return false;
        const bool frame = marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc;
        if (frame) {
            if (at + 9 > b.size() || length < 7) return false;
            *h = be16(b, at + 5);
            *w = be16(b, at + 7);
            return true;
        }
        at += 2 + length;
    }
    return false;
}

inline bool webp_bitstream_extent(const Bytes& b, std::string_view fourcc, std::size_t payload, std::size_t size,
                           std::uint32_t* w, std::uint32_t* h) {
    if (fourcc == "VP8 ") {
        if (size < 10 || payload + 10 > b.size()) return false;
        if (b[payload + 3] != 0x9d || b[payload + 4] != 0x01 || b[payload + 5] != 0x2a) return false;
        *w = le16(b, payload + 6) & 0x3fff;
        *h = le16(b, payload + 8) & 0x3fff;
        return *w > 0 && *h > 0;
    }
    if (fourcc == "VP8L") {
        if (size < 5 || payload + 5 > b.size()) return false;
        if (b[payload] != 0x2f) return false;
        const std::uint32_t bits = le32(b, payload + 1);
        *w = (bits & 0x3fff) + 1;
        *h = ((bits >> 14) & 0x3fff) + 1;
        return true;
    }
    return false;
}

inline std::string_view fourcc_at(const Bytes& b, std::size_t at) {
    return std::string_view(reinterpret_cast<const char*>(b.data()) + at, 4);
}

inline bool webp_extent(const Bytes& b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 20) return false;
    const auto first = fourcc_at(b, 12);
    const std::uint32_t first_size = le32(b, 16);
    if (first == "VP8 " || first == "VP8L") return webp_bitstream_extent(b, first, 20, b.size() - 20, w, h);
    if (first != "VP8X") return false;
    if (b.size() < 30 || first_size < 10) return false;
    std::uint32_t max_w = le24(b, 24) + 1;
    std::uint32_t max_h = le24(b, 27) + 1;
    const auto record = [&](std::uint32_t fw, std::uint32_t fh) {
        if (fw > max_w) max_w = fw;
        if (fh > max_h) max_h = fh;
    };
    const std::size_t padded = std::size_t(first_size) + (first_size & 1u);
    if (padded > b.size() - 20) return false;
    std::size_t at = 20 + padded;
    while (at + 8 <= b.size()) {
        const auto fourcc = fourcc_at(b, at);
        const std::uint32_t chunk_size = le32(b, at + 4);
        const std::size_t payload = at + 8;
        if (chunk_size > b.size() - payload) return false;
        if (fourcc == "VP8 " || fourcc == "VP8L") {
            std::uint32_t fw = 0, fh = 0;
            if (!webp_bitstream_extent(b, fourcc, payload, chunk_size, &fw, &fh)) return false;
            record(fw, fh);
        } else if (fourcc == "ANMF") {
            if (chunk_size < 16) return false;
            const std::uint32_t fx = le24(b, payload) * 2;
            const std::uint32_t fy = le24(b, payload + 3) * 2;
            record(fx + le24(b, payload + 6) + 1, fy + le24(b, payload + 9) + 1);
            std::size_t sub = payload + 16;
            const std::size_t end = payload + chunk_size;
            while (sub + 8 <= end) {
                const auto sub_fourcc = fourcc_at(b, sub);
                const std::uint32_t sub_size = le32(b, sub + 4);
                const std::size_t sub_payload = sub + 8;
                if (sub_size > end - sub_payload) return false;
                if (sub_fourcc == "VP8 " || sub_fourcc == "VP8L") {
                    std::uint32_t sw = 0, sh = 0;
                    if (!webp_bitstream_extent(b, sub_fourcc, sub_payload, sub_size, &sw, &sh)) return false;
                    record(fx + sw, fy + sh);
                }
                const std::size_t sub_padded = std::size_t(sub_size) + (sub_size & 1u);
                if (sub_padded > end - sub_payload) break;
                sub = sub_payload + sub_padded;
            }
        }
        const std::size_t chunk_padded = std::size_t(chunk_size) + (chunk_size & 1u);
        if (chunk_padded > b.size() - payload) break;
        at = payload + chunk_padded;
    }
    *w = max_w;
    *h = max_h;
    return true;
}

// A GIF's extent: its screen, or any frame reaching past it.
inline bool gif_extent(const Bytes& b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 13) return false;
    std::uint32_t max_w = le16(b, 6);
    std::uint32_t max_h = le16(b, 8);
    if (max_w == 0 || max_h == 0) return false;
    const std::uint8_t packed = b[10];
    std::size_t at = 13;
    if ((packed & 0x80u) != 0) {
        const std::size_t table = std::size_t{3} * (std::size_t{1} << ((packed & 0x07u) + 1));
        if (table > b.size() - at) return false;
        at += table;
    }
    const auto skip_sub_blocks = [&]() {
        while (at < b.size()) {
            const std::size_t len = b[at++];
            if (len == 0) return true;
            if (len > b.size() - at) return false;
            at += len;
        }
        return false;
    };
    while (at < b.size()) {
        const std::uint8_t intro = b[at++];
        if (intro == 0x3b) break;
        if (intro == 0x00) continue;
        if (intro == 0x21) {
            if (at >= b.size()) return false;
            ++at;
            if (!skip_sub_blocks()) return false;
        } else if (intro == 0x2c) {
            if (at + 9 > b.size()) return false;
            const std::uint32_t left = le16(b, at), top = le16(b, at + 2);
            const std::uint32_t fw = le16(b, at + 4), fh = le16(b, at + 6);
            const std::uint8_t local = b[at + 8];
            at += 9;
            if (fw == 0 || fh == 0) return false;
            if (left + fw > max_w) max_w = left + fw;
            if (top + fh > max_h) max_h = top + fh;
            if ((local & 0x80u) != 0) {
                const std::size_t table = std::size_t{3} * (std::size_t{1} << ((local & 0x07u) + 1));
                if (table > b.size() - at) return false;
                at += table;
            }
            if (at >= b.size()) return false;
            ++at;  // LZW minimum code size
            if (!skip_sub_blocks()) return false;
        } else {
            return false;
        }
    }
    *w = max_w;
    *h = max_h;
    return true;
}

// The bounds of one image a reply shows (v1.0.80 src/image_check.h): its bytes, each side, and its pixels.
inline constexpr std::size_t kMaxImageBytes = 10u * 1024u * 1024u;
inline constexpr std::uint32_t kMaxImageSide = 8192u;
inline constexpr std::uint64_t kMaxImagePixels = 32ull * 1024ull * 1024ull;

}  // namespace nexus::app::common::image_extent
