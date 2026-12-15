// Image bytes for the tests of the images replies name (src/image_check.h, src/server/reply_image.h,
// src/reply_images.h): a real one-pixel PNG, and headers of the other kinds with an extent and nothing after.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace nexus::test {

// A 1 x 1 RGB PNG that decodes (`file` and `sips` read it).
inline std::string onePixelPng() {
    static const unsigned char bytes[] = {
        0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0,
        0, 0x90, 'w', 'S', 0xde, 0, 0, 0, 12, 'I', 'D', 'A', 'T', 8, 0xd7, 'c', 0xf8, 0xcf, 0xc0, 0, 0, 3, 1, 1, 0,
        0x18, 0xdd, 0x8d, 0xb0, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 'B', '`', 0x82};
    return std::string(reinterpret_cast<const char*>(bytes), sizeof bytes);
}

// A PNG header of `w` x `h`: enough for its extent, not to decode.
inline std::string pngHeader(std::uint32_t w, std::uint32_t h) {
    std::string b = onePixelPng().substr(0, 33);
    for (std::size_t i = 0; i < 4; ++i) {
        b[16 + i] = char((w >> (24 - 8 * i)) & 0xff);
        b[20 + i] = char((h >> (24 - 8 * i)) & 0xff);
    }
    return b;
}

inline std::string gifHeader(std::uint16_t w, std::uint16_t h) {
    std::string b = "GIF89a";
    b += char(w & 0xff); b += char(w >> 8); b += char(h & 0xff); b += char(h >> 8);
    b += std::string(4, '\0');
    return b;
}

// A baseline JPEG's start: SOI, an APP0 segment, then SOF0 of `w` x `h`.
inline std::string jpegHeader(std::uint16_t w, std::uint16_t h) {
    std::string b = "\xff\xd8\xff\xe0";
    b += std::string("\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 16);
    b += std::string("\xff\xc0\x00\x11\x08", 5);
    b += char(h >> 8); b += char(h & 0xff); b += char(w >> 8); b += char(w & 0xff);
    b += std::string(10, '\0');
    return b;
}

// A lossless WebP's start (VP8L) of `w` x `h`.
inline std::string webpHeader(std::uint32_t w, std::uint32_t h) {
    std::string b = "RIFF";
    b += std::string("\x20\x00\x00\x00", 4);
    b += "WEBPVP8L";
    b += std::string("\x10\x00\x00\x00", 4);
    b += '\x2f';
    const std::uint32_t bits = (w - 1) | ((h - 1) << 14);
    for (int i = 0; i < 4; ++i) b += char((bits >> (8 * i)) & 0xff);
    b += std::string(8, '\0');
    return b;
}

} // namespace nexus::test
