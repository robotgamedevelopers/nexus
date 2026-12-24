// The PNG reader, scaler and writer of png_scale.h: v1's own cases (drivers/claude/test/unit/png.test.ts) with their
// numbers, every colour type and depth with every filter and Adam7, the three kinds of deflate block, hand-made bad
// deflate streams, round trips, scaling while reading against reading then scaling, streams that cost far more than
// they hold, stops at every point, and seeded damage. PNGs are built here byte by byte, but for two streams from zlib and
// one file from macOS's sips. No file, clock, socket or thread.
//
// By hand only (the test never runs these): --speed <out.png> times 8000 x 6000 and writes the scaled picture;
// --recode <in.png> <out.png> reads a file and writes it again; --scale <in.png> <side> times decode_png_scaled.
#include "png_scale.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Buf = std::vector<u8>;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                         \
    do {                                 \
        ++g_checks;                      \
        if (!(x)) fail_at(#x, __LINE__); \
    } while (0)

// The rows of picture(24, 16) (filter 0) as zlib wrote them (through Python): Z_FIXED at level 9, and level 6.
constexpr u8 kZlibFixed[] = { // 411 bytes
    0x78, 0x01, 0x63, 0x60, 0x60, 0x90, 0x83, 0x20, 0x39, 0x10, 0x3a, 0x01, 0x44, 0x36, 0x50, 0x24, 0x17, 0x05, 0x43, 0x15,
    0x0c, 0x27, 0x20, 0x68, 0x1a, 0x08, 0xc9, 0x01, 0xd1, 0x16, 0x28, 0x3a, 0x71, 0x09, 0x86, 0x18, 0x48, 0x36, 0x48, 0x40,
    0x0e, 0x88, 0xb6, 0x40, 0xd1, 0x89, 0x4b, 0x30, 0x84, 0xdb, 0x20, 0x01, 0xb9, 0x28, 0x18, 0xaa, 0x10, 0x38, 0x01, 0x41,
    0xd3, 0x80, 0x48, 0x41, 0x0e, 0x88, 0xb6, 0x40, 0xd1, 0x89, 0x4b, 0x30, 0x84, 0xcd, 0x20, 0x01, 0x08, 0x82, 0x19, 0xa4,
    0x20, 0x57, 0xa1, 0x70, 0x02, 0x82, 0xa6, 0x01, 0x91, 0x81, 0x1c, 0x10, 0x6d, 0x81, 0xa2, 0x13, 0x97, 0x0c, 0x10, 0x5e,
    0x3b, 0x01, 0x41, 0x20, 0x53, 0x04, 0xe4, 0x80, 0xc8, 0x06, 0x82, 0x14, 0x4e, 0x44, 0xc1, 0x50, 0x85, 0x81, 0x1c, 0x04,
    0x81, 0x4c, 0x01, 0x7b, 0x70, 0x0b, 0x04, 0x09, 0xc8, 0x5d, 0x82, 0x21, 0x1c, 0x06, 0x29, 0xc0, 0x0c, 0x32, 0x00, 0x21,
    0x90, 0x29, 0xa0, 0x90, 0x02, 0x05, 0xf3, 0x34, 0xb0, 0x07, 0xb7, 0x40, 0x90, 0x82, 0xdc, 0x25, 0x08, 0x32, 0x40, 0x36,
    0x48, 0x00, 0x66, 0x90, 0x02, 0x18, 0x19, 0x40, 0x4d, 0x89, 0x02, 0x05, 0x33, 0xd8, 0x20, 0x70, 0x30, 0x4f, 0x03, 0x7b,
    0x10, 0x18, 0x3a, 0x40, 0x7f, 0x01, 0x7d, 0x07, 0x34, 0xe2, 0x12, 0x03, 0x08, 0x61, 0x18, 0x04, 0x35, 0x05, 0x66, 0x10,
    0x03, 0xd8, 0x20, 0x50, 0x78, 0x03, 0x43, 0x0a, 0x14, 0xcc, 0xd3, 0x0c, 0x80, 0xc1, 0x04, 0x36, 0x05, 0xe4, 0x3b, 0x98,
    0xd7, 0x14, 0xe4, 0x60, 0x81, 0x0d, 0x76, 0x8b, 0x9c, 0xc2, 0x09, 0x20, 0x02, 0x1a, 0x01, 0x42, 0x90, 0xb8, 0x87, 0xc4,
    0x1a, 0x24, 0xb0, 0xc1, 0x46, 0x40, 0xd3, 0x11, 0x24, 0xfa, 0x21, 0x51, 0x06, 0x0e, 0x72, 0xbc, 0x06, 0x21, 0xc7, 0x9a,
    0x01, 0xd8, 0x20, 0x78, 0x3a, 0x82, 0x44, 0x3f, 0x6a, 0xac, 0xa1, 0x1a, 0x04, 0x35, 0x05, 0x16, 0xfd, 0x0a, 0x60, 0x83,
    0x0c, 0x60, 0x09, 0x12, 0x9e, 0x8e, 0x20, 0xd1, 0xcf, 0x00, 0x4b, 0x90, 0x0a, 0xc8, 0x06, 0x29, 0xc0, 0x0c, 0x82, 0x27,
    0x48, 0xb0, 0x29, 0x51, 0x06, 0xb0, 0x94, 0x2d, 0x80, 0x94, 0x8e, 0x18, 0x60, 0x29, 0x1b, 0xc9, 0x6b, 0xe0, 0xc0, 0x16,
    0x38, 0x01, 0x36, 0x45, 0x0e, 0x88, 0x80, 0x9e, 0x42, 0xa4, 0x23, 0x03, 0xd4, 0xc0, 0x86, 0xa7, 0x23, 0x01, 0x48, 0xc4,
    0xc1, 0x62, 0x0d, 0x91, 0x8e, 0xe0, 0x06, 0x31, 0x20, 0x19, 0x84, 0x1c, 0x6b, 0x0a, 0xe0, 0x04, 0x09, 0x4f, 0x47, 0x90,
    0xe8, 0x47, 0x8d, 0x35, 0x0c, 0x83, 0x04, 0x90, 0xd2, 0x11, 0xd0, 0x20, 0x60, 0x2e, 0x03, 0x9b, 0x02, 0x4a, 0x90, 0xf0,
    0x74, 0x64, 0x00, 0x4b, 0xd9, 0x0a, 0x50, 0x47, 0xe1, 0x35, 0x08, 0x6c, 0x0a, 0x34, 0x8b, 0x40, 0x12, 0x24, 0x3c, 0x1d,
    0x31, 0xc0, 0x52, 0x36, 0xcc, 0x6b, 0x00, 0x53, 0x1f, 0x67, 0x10,
};
constexpr u8 kZlibDynamic[] = { // 311 bytes
    0x78, 0x9c, 0x95, 0x93, 0x5b, 0xad, 0x45, 0x21, 0x0c, 0x44, 0x91, 0x80, 0x82, 0xa6, 0x12, 0x2a, 0xe0, 0x28, 0x41, 0xc9,
    0x56, 0x82, 0x12, 0x44, 0xf4, 0x1b, 0x45, 0xb7, 0x0f, 0x86, 0xcd, 0xce, 0x79, 0x24, 0x37, 0x59, 0xdf, 0x2b, 0x74, 0x66,
    0x28, 0xa5, 0x50, 0x42, 0x8e, 0x1a, 0xaf, 0x05, 0x35, 0x70, 0x15, 0x4d, 0xba, 0x43, 0xc6, 0x58, 0xe8, 0x04, 0xe5, 0xdf,
    0xa2, 0x4a, 0xc6, 0x58, 0xe8, 0x04, 0xdf, 0x45, 0x95, 0x1a, 0xb8, 0xaa, 0x26, 0xdd, 0x60, 0x32, 0xc6, 0x42, 0x27, 0xf8,
    0x24, 0xaa, 0x09, 0x44, 0x4c, 0x17, 0x6b, 0xd2, 0x0d, 0x21, 0x63, 0x2c, 0x74, 0xca, 0x7d, 0x9a, 0x26, 0x6e, 0xa9, 0x64,
    0xbc, 0x12, 0xd6, 0x06, 0x2e, 0xa1, 0xc4, 0x2d, 0x71, 0xe0, 0x48, 0x2a, 0x4d, 0xf0, 0x45, 0xc4, 0x10, 0x89, 0xe3, 0x16,
    0x4f, 0xca, 0x63, 0xee, 0x71, 0xe0, 0x48, 0x98, 0x66, 0x22, 0xa7, 0xa8, 0x42, 0xc4, 0x81, 0x2c, 0x4b, 0xf3, 0x98, 0x43,
    0x14, 0x31, 0xf7, 0x38, 0xd0, 0xd2, 0xb1, 0xbb, 0xec, 0x3a, 0x53, 0xcc, 0xe2, 0xbc, 0x89, 0x96, 0x05, 0xa2, 0x12, 0x22,
    0xcf, 0xdb, 0x92, 0xf2, 0x98, 0xbb, 0x58, 0x4c, 0x61, 0xf1, 0xeb, 0x70, 0x1a, 0x13, 0xc2, 0x8e, 0xb7, 0x10, 0xab, 0x61,
    0x0a, 0x27, 0xbb, 0xcf, 0xd6, 0x32, 0xec, 0x50, 0xac, 0x1d, 0x65, 0xfd, 0x59, 0x59, 0x44, 0xfe, 0x53, 0x74, 0xb6, 0x26,
    0x21, 0xda, 0x3b, 0xca, 0xfa, 0x9f, 0xad, 0x3d, 0x45, 0xcb, 0x82, 0xfa, 0x39, 0x44, 0x82, 0x41, 0xee, 0x1d, 0x65, 0xfd,
    0x05, 0x83, 0xe4, 0x53, 0xc4, 0x10, 0xed, 0x41, 0x86, 0xa5, 0x09, 0x96, 0x5d, 0x8f, 0x1d, 0x15, 0x2c, 0xfb, 0x38, 0x2d,
    0xc2, 0xae, 0x1a, 0x16, 0x32, 0xec, 0xa8, 0x7b, 0x47, 0xf2, 0x0c, 0x7b, 0xef, 0xa8, 0x66, 0x71, 0x68, 0xed, 0xde, 0xd1,
    0x16, 0x95, 0x43, 0x74, 0xb6, 0xc6, 0x31, 0xc8, 0xbd, 0xa3, 0xac, 0xff, 0xd9, 0xda, 0x9b, 0xa8, 0x1e, 0x3b, 0x32, 0x91,
    0xfd, 0xb2, 0xb0, 0xf8, 0x20, 0xf7, 0x8e, 0x04, 0xcb, 0xe6, 0xf5, 0xa8, 0x9f, 0xa2, 0xb0, 0xac, 0x2f, 0x92, 0x83, 0xdc,
    0x3b, 0x2a, 0x58, 0x36, 0x4e, 0xfb, 0x03, 0x53, 0x1f, 0x67, 0x10,
};

// A 12 x 8 bitmap made a PNG by macOS's sips.
constexpr u8 kSips[] = { // 307 bytes
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x0c,
    0x00, 0x00, 0x00, 0x08, 0x08, 0x02, 0x00, 0x00, 0x00, 0x42, 0x86, 0x89, 0xa6, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47,
    0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00, 0x00, 0x78, 0x65, 0x58, 0x49, 0x66, 0x4d, 0x4d, 0x00, 0x2a, 0x00, 0x00,
    0x00, 0x08, 0x00, 0x04, 0x01, 0x1a, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3e, 0x01, 0x1b, 0x00, 0x05,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x46, 0x01, 0x28, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00,
    0x87, 0x69, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x4e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x48, 0x00, 0x00, 0x00, 0x01, 0x00, 0x03, 0xa0, 0x01, 0x00, 0x03, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xa0, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x0c, 0xa0, 0x03,
    0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0xd5, 0x03, 0x68, 0xaa, 0x00, 0x00,
    0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0b, 0x13, 0x00, 0x00, 0x0b, 0x13, 0x01, 0x00, 0x9a, 0x9c, 0x18, 0x00,
    0x00, 0x00, 0x54, 0x49, 0x44, 0x41, 0x54, 0x18, 0x19, 0x63, 0x64, 0x60, 0x60, 0x10, 0x61, 0x10, 0xc0, 0x8f, 0x58, 0x18,
    0xe4, 0x04, 0x18, 0x18, 0x3e, 0x30, 0x30, 0x28, 0xe0, 0x21, 0x21, 0x8a, 0x80, 0x2a, 0x2e, 0x30, 0x30, 0x00, 0x55, 0x03,
    0x11, 0x16, 0x36, 0xdc, 0x24, 0xa0, 0xf4, 0x07, 0xb0, 0x22, 0x2c, 0x24, 0xdc, 0x24, 0xa0, 0x22, 0x20, 0x9a, 0x00, 0x33,
    0x0f, 0xc2, 0x05, 0x9a, 0x0a, 0x62, 0xc0, 0x4d, 0x82, 0xb8, 0x09, 0x28, 0xf4, 0x01, 0xe6, 0x3e, 0x04, 0x1b, 0x6e, 0xd2,
    0x05, 0x98, 0x19, 0xe4, 0xba, 0x09, 0x00, 0x5e, 0x4e, 0x22, 0xbc, 0x34, 0xb5, 0xbd, 0xda, 0x00, 0x00, 0x00, 0x00, 0x49,
    0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};

// ---- Building PNGs ----

void be32(Buf& b, u32 v) {
    for (int s = 24; s >= 0; s -= 8) b.push_back(static_cast<u8>(v >> s));
}

u32 adler(const Buf& b) {
    u32 a = 1;
    u32 s = 0;
    for (const u8 v : b) {
        a = (a + v) % 65521;
        s = (s + a) % 65521;
    }
    return (s << 16) | a;
}

// `rows` as a zlib stream of stored blocks of at most `piece` bytes.
Buf stored(const Buf& rows, std::size_t piece = 65535) {
    Buf z{0x78, 0x01};
    std::size_t at = 0;
    do {
        const std::size_t n = std::min(piece, rows.size() - at);
        z.push_back(at + n == rows.size() ? 1 : 0);
        z.push_back(static_cast<u8>(n));
        z.push_back(static_cast<u8>(n >> 8));
        z.push_back(static_cast<u8>(~n));
        z.push_back(static_cast<u8>(~n >> 8));
        for (std::size_t i = 0; i < n; ++i) z.push_back(rows[at + i]);
        at += n;
    } while (at < rows.size());
    be32(z, adler(rows));
    return z;
}

using Chunk = std::pair<std::string, Buf>;

Buf png_of(u32 width, u32 height, int depth, int colour, int interlace, const Buf& zlib, const std::vector<Chunk>& extra = {},
           std::size_t idat = 0) {
    Buf out{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    const auto chunk = [&](const std::string& type, const u8* p, std::size_t n) {
        be32(out, static_cast<u32>(n));
        out.insert(out.end(), type.begin(), type.end());
        out.insert(out.end(), p, p + n);
        be32(out, 0); // the CRC is not checked on reading
    };
    Buf h;
    be32(h, width);
    be32(h, height);
    for (const int v : {depth, colour, 0, 0, interlace}) h.push_back(static_cast<u8>(v));
    chunk("IHDR", h.data(), h.size());
    for (const Chunk& c : extra) chunk(c.first, c.second.data(), c.second.size());
    if (idat == 0) idat = zlib.size() + 1;
    for (std::size_t at = 0; at < zlib.size(); at += idat) chunk("IDAT", zlib.data() + at, std::min(idat, zlib.size() - at));
    chunk("IEND", h.data(), 0);
    return out;
}

Buf png(u32 width, u32 height, int depth, int colour, int interlace, const Buf& rows, const std::vector<Chunk>& extra = {}) {
    return png_of(width, height, depth, colour, interlace, stored(rows), extra);
}

int channels_of(int colour) {
    return colour == 2 ? 3 : colour == 4 ? 2 : colour == 6 ? 4 : 1;
}

int predict(int filter, int a, int b, int c) {
    if (filter == 1) return a;
    if (filter == 2) return b;
    if (filter == 3) return (a + b) / 2;
    if (filter != 4) return 0;
    const int p = a + b - c;
    const int pa = std::abs(p - a);
    const int pb = std::abs(p - b);
    const int pc = std::abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

// The filtered rows of an image whose sample `c` at (x, y) is sample(x, y, c); a pass's row y has filter
// (first_filter + y) % 5.
Buf rows_of(u32 width, u32 height, int depth, int colour, bool interlaced, int first_filter,
            const std::function<unsigned(u32, u32, int)>& sample) {
    const int channels = channels_of(colour);
    const std::size_t bpp = static_cast<std::size_t>(std::max(1, channels * depth / 8));
    struct P {
        u32 x0, y0, dx, dy;
    };
    const std::vector<P> passes = interlaced ? std::vector<P>{{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                                              {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}}
                                             : std::vector<P>{{0, 0, 1, 1}};
    Buf out;
    for (const P& p : passes) {
        if (p.x0 >= width || p.y0 >= height) continue;
        Buf up;
        int filter = first_filter;
        for (u32 y = p.y0; y < height; y += p.dy, filter = (filter + 1) % 5) {
            Buf row;
            unsigned pending = 0;
            int bits = 0;
            for (u32 x = p.x0; x < width; x += p.dx) {
                for (int c = 0; c < channels; ++c) {
                    const unsigned v = sample(x, y, c);
                    if (depth == 16) row.push_back(static_cast<u8>(v >> 8));
                    if (depth >= 8) {
                        row.push_back(static_cast<u8>(v));
                        continue;
                    }
                    pending = (pending << depth) | v;
                    bits += depth;
                    if (bits == 8) {
                        row.push_back(static_cast<u8>(pending));
                        pending = 0;
                        bits = 0;
                    }
                }
            }
            if (bits > 0) row.push_back(static_cast<u8>(pending << (8 - bits)));
            up.resize(row.size());
            out.push_back(static_cast<u8>(filter));
            for (std::size_t i = 0; i < row.size(); ++i) {
                const int a = i >= bpp ? row[i - bpp] : 0;
                const int c = i >= bpp ? up[i - bpp] : 0;
                out.push_back(static_cast<u8>(row[i] - predict(filter, a, up[i], c)));
            }
            up = row;
        }
    }
    return out;
}

// ---- Reading ----

// Decodes a copy that ends exactly where the bytes do, so that a sanitizer sees a read past them.
Status read(const Buf& file, Rgba& out, u64 max_pixels = 64ull * 1024 * 1024) {
    std::unique_ptr<u8[]> exact(new u8[file.size()]);
    std::copy(file.begin(), file.end(), exact.get());
    return decode_png(exact.get(), file.size(), out, max_pixels);
}

Status read_scaled(const Buf& file, u32 side, Rgba& out, const std::function<bool()>& stop = {},
                   u64 max_pixels = 64ull * 1024 * 1024) {
    std::unique_ptr<u8[]> exact(new u8[file.size()]);
    std::copy(file.begin(), file.end(), exact.get());
    return decode_png_scaled(exact.get(), file.size(), side, out, stop, max_pixels);
}

bool same(const Rgba& a, const Rgba& b) {
    return a.width == b.width && a.height == b.height && a.data == b.data;
}

// v1's fitted: the longer side `side`, by floor(x + 0.5) as Math.round has it.
u32 fitted(u32 length, u32 longer, u32 side) {
    const double k = std::min(1.0, static_cast<double>(side) / longer);
    return std::max(1u, static_cast<u32>(length * k + 0.5));
}

// decode_png_scaled gives what decode_png and scale_down give, or the same refusal.
bool scaled_is_the_same(const Buf& file, u32 side, u64 max_pixels = 64ull * 1024 * 1024) {
    Rgba whole;
    Rgba scaled;
    const Status a = read(file, whole, max_pixels);
    const Status b = read_scaled(file, side, scaled, {}, max_pixels);
    CHECK(a.code() == b.code() && a.message() == b.message());
    if (!a.is_ok()) {
        CHECK(scaled.data.empty() && scaled.width == 0);
        return false;
    }
    const u32 longer = std::max(whole.width, whole.height);
    CHECK(same(scaled, scale_down(whole, fitted(whole.width, longer, side), fitted(whole.height, longer, side))));
    return true;
}

Rgba good(const Buf& file) {
    Rgba out;
    const Status s = read(file, out);
    if (!s.is_ok()) std::fprintf(stderr, "refused: %s\n", s.message().c_str());
    CHECK(s.is_ok());
    CHECK(out.data.size() == std::size_t{out.width} * out.height * 4);
    return out;
}

std::string refusal(const Buf& file) {
    Rgba out;
    out.width = 77;
    out.data = {1, 2, 3};
    const Status s = read(file, out);
    CHECK(s.code() == Status::Code::Refused);
    CHECK(out.width == 77 && out.height == 0 && out.data == Buf({1, 2, 3})); // left as it was
    return s.message();
}

Buf pixel(const Rgba& i, u32 x, u32 y) {
    const std::size_t o = (std::size_t{y} * i.width + x) * 4;
    return Buf(i.data.begin() + static_cast<std::ptrdiff_t>(o), i.data.begin() + static_cast<std::ptrdiff_t>(o + 4));
}

Rgba make(u32 width, u32 height, const std::function<Buf(u32, u32)>& at) {
    Rgba i;
    i.width = width;
    i.height = height;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const Buf p = at(x, y);
            i.data.insert(i.data.end(), p.begin(), p.end());
        }
    }
    return i;
}

struct Random { // splitmix64
    u64 state;
    u64 next() {
        u64 z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(next() % n); }
};

// ---- v1's cases ----

void test_v1_reading() {
    // Greyscale at each depth: the lowest and the highest value.
    for (const int depth : {1, 2, 4}) {
        const int max = (1 << depth) - 1;
        const Rgba i = good(png(2, 1, depth, 0, 0, {0, static_cast<u8>(max << (8 - 2 * depth))}));
        CHECK(pixel(i, 0, 0) == Buf({0, 0, 0, 255}));
        CHECK(pixel(i, 1, 0) == Buf({255, 255, 255, 255}));
    }
    CHECK(good(png(1, 1, 16, 0, 0, {0, 0x80, 0x01})).data == Buf({0x80, 0x80, 0x80, 255}));
    const Rgba keyed = good(png(2, 1, 8, 0, 0, {0, 7, 9}, {{"tRNS", {0, 7}}}));
    CHECK(keyed.data == Buf({7, 7, 7, 0, 9, 9, 9, 255}));
    // A palette and its transparency, grey with alpha, 16-bit RGBA.
    const Buf plte{255, 0, 0, 0, 255, 0, 0, 0, 255};
    CHECK(good(png(3, 1, 2, 3, 0, {0, 0x18}, {{"PLTE", plte}, {"tRNS", {128}}})).data ==
          Buf({255, 0, 0, 128, 0, 255, 0, 255, 0, 0, 255, 255}));
    CHECK(good(png(1, 1, 8, 4, 0, {0, 200, 50})).data == Buf({200, 200, 200, 50}));
    CHECK(good(png(1, 1, 16, 6, 0, {0, 1, 0, 2, 0, 3, 0, 4, 0})).data == Buf({1, 2, 3, 4}));
    // Each filter, its row's bytes worked out by hand.
    const Rgba f = good(png(2, 5, 8, 2, 0, {0, 10, 20, 30, 40, 50, 60,  // none
                                            1, 10, 20, 30, 1,  1,  1,   // sub
                                            2, 1,  1,  1,  1,  1,  1,   // up
                                            3, 2,  2,  2,  2,  2,  2,   // average
                                            4, 0,  0,  0,  0,  0,  0})); // Paeth
    CHECK(f.data == Buf({10, 20, 30, 255, 40, 50, 60, 255, 10, 20, 30, 255, 11, 21, 31, 255, 11, 21, 31, 255, 12, 22, 32, 255,
                         7,  12, 17, 255, 11, 19, 26, 255, 7,  12, 17, 255, 11, 19, 26, 255}));
}

void test_v1_refusals() {
    CHECK(refusal({'n', 'o', 't', ' ', 'a', ' ', 'p', 'n', 'g'}) == "not a PNG");
    CHECK(refusal({}) == "not a PNG");
    Rgba none;
    CHECK(decode_png(nullptr, 0, none).message() == "not a PNG");
    Buf cut = png(1, 1, 8, 2, 0, {0, 1, 2, 3});
    CHECK(good(cut).data == Buf({1, 2, 3, 255}));
    cut.resize(cut.size() - 16);
    CHECK(refusal(cut) == "a chunk runs past the end");
    CHECK(refusal(png(1, 1, 8, 2, 0, {0, 1})) == "its pixels end early");
    CHECK(refusal(png(1, 1, 8, 2, 0, {9, 1, 2, 3})) == "a row filter the standard does not have");
    CHECK(refusal(png(1, 1, 3, 2, 0, {0, 1, 2, 3})) == "bit depth 3 with colour type 2");
    CHECK(refusal(png(1, 1, 8, 3, 0, {0, 0})) == "no palette");
    CHECK(refusal(png(9000, 9000, 8, 2, 0, {0})) == "9000 x 9000 pixels is past the 67108864 decoded here");
}

void test_headers() {
    const Buf rows{0, 1, 2, 3};
    for (const int colour : {1, 5, 7, 255}) CHECK(refusal(png(1, 1, 8, colour, 0, rows)) == "colour type " + std::to_string(colour));
    for (int colour = 0; colour <= 6; ++colour) {
        if (colour == 1 || colour == 5) continue;
        for (int depth = 0; depth <= 33; ++depth) {
            const bool allowed = depth == 8 || (depth == 16 && colour != 3) ||
                                 ((colour == 0 || colour == 3) && (depth == 1 || depth == 2 || depth == 4));
            const Buf file = png(1, 1, depth, colour, 0, Buf(9), {{"PLTE", {1, 2, 3}}});
            if (allowed) {
                good(file); // rows past the size's need are ignored, as in v1
            } else {
                CHECK(refusal(file) == "bit depth " + std::to_string(depth) + " with colour type " + std::to_string(colour));
            }
        }
    }
    CHECK(refusal(png(1, 1, 8, 2, 2, rows)) == "interlace method 2");
    CHECK(refusal(png(0, 1, 8, 2, 0, rows)) == "no size");
    CHECK(refusal(png(1, 0, 8, 2, 0, rows)) == "no size");
    Buf short_header = png(1, 1, 8, 2, 0, rows);
    short_header[11] = 12;
    CHECK(refusal(short_header) == "a short header");
    const Buf signature(short_header.begin(), short_header.begin() + 8);
    CHECK(refusal(signature) == "no size");
    // The bound is the caller's, and inclusive.
    Rgba out;
    CHECK(read(png(2, 1, 8, 0, 0, {0, 1, 2}), out, 2).is_ok());
    CHECK(!read(png(2, 1, 8, 0, 0, {0, 1, 2}), out, 1).is_ok());
    // A size no file this short can hold is refused before any memory is taken for it, whatever the bound.
    CHECK(refusal(png(8000, 8000, 16, 6, 0, {0})) == "its pixels end early");
    const u64 any = ~u64{0};
    CHECK(read(png(0xffffffffu, 0xffffffffu, 16, 6, 1, {0}), out, any).code() == Status::Code::Refused);
    CHECK(read(png(0xffffffffu, 1000000, 16, 6, 0, {0}), out, any).code() == Status::Code::Refused);
    CHECK(read(png(1, 0xffffffffu, 1, 0, 0, {0}), out, any).code() == Status::Code::Refused);
    // A chunk whose length would wrap.
    Buf wrap = png(1, 1, 8, 2, 0, rows);
    for (std::size_t i = 33; i < 37; ++i) wrap[i] = 0xff;
    CHECK(refusal(wrap) == "a chunk runs past the end");
}

// ---- Every colour type, depth, filter and Adam7 ----

void test_every_form() {
    Random random{7};
    int forms = 0;
    for (const int colour : {0, 2, 3, 4, 6}) {
        for (const int depth : {1, 2, 4, 8, 16}) {
            if ((depth < 8 && colour != 0 && colour != 3) || (depth == 16 && colour == 3)) continue;
            for (const bool interlaced : {false, true}) {
                for (const bool trns : {false, true}) {
                    if (trns && (colour == 4 || colour == 6)) continue;
                    for (const auto& size : std::vector<std::pair<u32, u32>>{{1, 1}, {3, 2}, {5, 7}, {8, 8}, {17, 11}, {2, 9}, {33, 6}}) {
                        const u32 w = size.first;
                        const u32 h = size.second;
                        const std::size_t channels = static_cast<std::size_t>(channels_of(colour));
                        std::vector<unsigned> s(std::size_t{w} * h * channels);
                        for (unsigned& v : s) v = static_cast<unsigned>(random.next() & ((1u << depth) - 1));
                        const auto sample = [&](u32 x, u32 y, int c) {
                            return s[(std::size_t{y} * w + x) * channels + static_cast<std::size_t>(c)];
                        };
                        std::vector<Chunk> extra;
                        Buf plte;
                        Buf clear;
                        if (colour == 3) {
                            // Whole at the small depths; at 8 bits short, so that some indices are past it.
                            const std::size_t entries = std::min<std::size_t>(std::size_t{1} << depth, 200);
                            for (std::size_t i = 0; i < entries * 3; ++i) plte.push_back(static_cast<u8>(random.next()));
                            extra.push_back({"PLTE", plte});
                            if (trns) {
                                for (std::size_t i = 0; i < entries / 2; ++i) clear.push_back(static_cast<u8>(random.next()));
                            }
                        } else if (trns) { // the first pixel's own value
                            for (std::size_t c = 0; c < channels; ++c) {
                                clear.push_back(static_cast<u8>(s[c] >> 8));
                                clear.push_back(static_cast<u8>(s[c]));
                            }
                        }
                        if (trns) extra.push_back({"tRNS", clear});
                        const auto eight = [&](unsigned v) {
                            return static_cast<u8>(depth == 16 ? v >> 8 : v * 255 / ((1u << depth) - 1));
                        };
                        const Rgba want = make(w, h, [&](u32 x, u32 y) -> Buf {
                            const unsigned a = sample(x, y, 0);
                            if (colour == 3) {
                                const auto entry = [&](std::size_t i) { return i < plte.size() ? plte[i] : u8{0}; };
                                return {entry(a * 3), entry(a * 3 + 1), entry(a * 3 + 2), a < clear.size() ? clear[a] : u8{255}};
                            }
                            if (colour == 0) return {eight(a), eight(a), eight(a), trns && a == s[0] ? u8{0} : u8{255}};
                            if (colour == 4) return {eight(a), eight(a), eight(a), eight(sample(x, y, 1))};
                            const unsigned g = sample(x, y, 1);
                            const unsigned b = sample(x, y, 2);
                            const u8 alpha = colour == 6 ? eight(sample(x, y, 3))
                                             : trns && a == s[0] && g == s[1] && b == s[2] ? u8{0} : u8{255};
                            return {eight(a), eight(g), eight(b), alpha};
                        });
                        for (int filter = 0; filter < 5; ++filter) {
                            const Buf rows = rows_of(w, h, depth, colour, interlaced, filter, sample);
                            const Buf file = png(w, h, depth, colour, interlaced ? 1 : 0, rows, extra);
                            CHECK(same(good(file), want));
                            for (const u32 side : {1u, 3u, 7u, std::max(w, h) - 1, std::max(w, h), 2000u}) {
                                CHECK(scaled_is_the_same(file, side));
                            }
                            // One byte fewer is too few: the sizes of the passes are exact.
                            CHECK(refusal(png(w, h, depth, colour, interlaced ? 1 : 0, Buf(rows.begin(), rows.end() - 1), extra)) ==
                                  "its pixels end early");
                        }
                        ++forms;
                    }
                }
            }
        }
    }
    CHECK(forms == 7 * 2 * (15 + 11)); // 15 colour-and-depth pairs, 11 of them with a tRNS too
}

// ---- Inflate ----

Rgba picture(u32 width, u32 height) {
    return make(width, height, [](u32 x, u32 y) {
        return Buf{static_cast<u8>(x / 3 * 30), static_cast<u8>((x * y) & 0x30), static_cast<u8>(((x / 4 + y / 4) & 1) != 0 ? 200 : 30), 255};
    });
}

template <std::size_t N>
Buf bytes(const u8 (&a)[N]) {
    return Buf(std::begin(a), std::end(a));
}

void test_blocks() {
    const Rgba want = picture(24, 16);
    const Buf fixed = bytes(kZlibFixed);
    const Buf dynamic = bytes(kZlibDynamic);
    CHECK(((fixed[2] >> 1) & 3) == 1);
    CHECK(((dynamic[2] >> 1) & 3) == 2);
    CHECK(same(good(png_of(24, 16, 8, 2, 0, fixed)), want));
    CHECK(same(good(png_of(24, 16, 8, 2, 0, dynamic)), want));
    // Split over IDAT chunks anywhere, and stored in blocks of any size.
    const Buf rows = rows_of(24, 16, 8, 2, false, 0, [&](u32 x, u32 y, int c) { return unsigned{pixel(want, x, y)[static_cast<std::size_t>(c)]}; });
    for (const std::size_t n : {1, 2, 3, 7, 100}) {
        CHECK(same(good(png_of(24, 16, 8, 2, 0, dynamic, {}, n)), want));
        CHECK(same(good(png_of(24, 16, 8, 2, 0, stored(rows, n))), want));
    }
    // Bytes after the stream are ignored, as v1's zlib does; a stream cut anywhere is refused, its checksum included.
    for (const Buf& stream : {fixed, dynamic, stored(rows, 500)}) {
        Buf more = stream;
        more.insert(more.end(), 20, 0xaa);
        CHECK(same(good(png_of(24, 16, 8, 2, 0, more)), want));
        for (std::size_t n = 0; n < stream.size(); ++n) {
            const std::string why = refusal(png_of(24, 16, 8, 2, 0, Buf(stream.begin(), stream.begin() + static_cast<std::ptrdiff_t>(n))));
            CHECK(why == "its pixels do not inflate" || (n < 3 && why == "its pixels end early"));
        }
        for (std::size_t n = 1; n <= 4; ++n) {
            Buf sum = stream;
            sum[sum.size() - n] ^= 1;
            CHECK(refusal(png_of(24, 16, 8, 2, 0, sum)) == "its pixels do not inflate");
        }
    }
    // The zlib header: the method, the window, the check, a preset dictionary.
    for (const std::pair<int, int>& head : {std::pair<int, int>{0x77, 0}, {0x88, 0}, {0x78, 0x20}}) {
        Buf z = stored(rows);
        z[0] = static_cast<u8>(head.first);
        z[1] = static_cast<u8>(head.second);
        z[1] = static_cast<u8>(z[1] + (31 - (z[0] * 256 + z[1]) % 31) % 31);
        CHECK((z[0] * 256 + z[1]) % 31 == 0);
        CHECK(refusal(png_of(24, 16, 8, 2, 0, z)) == "its pixels do not inflate");
    }
    Buf z = stored(rows);
    z[1] ^= 1;
    CHECK(refusal(png_of(24, 16, 8, 2, 0, z)) == "its pixels do not inflate");
}

// A deflate stream written bit by bit.
struct Bits {
    Buf out{0x78, 0x01};
    unsigned used = 0;
    Bits& put(unsigned v, unsigned n) { // a number, the lowest bit first
        for (unsigned i = 0; i < n; ++i) {
            if (used % 8 == 0) out.push_back(0);
            out.back() = static_cast<u8>(out.back() | (((v >> i) & 1u) << (used % 8)));
            ++used;
        }
        return *this;
    }
    Bits& code(unsigned v, unsigned n) { // a Huffman code, the highest bit first
        for (unsigned i = n; i-- > 0;) put((v >> i) & 1u, 1);
        return *this;
    }
    Buf ended(const Buf& holds) const {
        Buf z = out;
        be32(z, adler(holds));
        return z;
    }
};

// A dynamic block's code lengths, each sent plain: the code-length code gives 0 to 15 four bits each.
Bits dynamic_header(const std::vector<unsigned>& literals, const std::vector<unsigned>& distances) {
    Bits b;
    b.put(1, 1).put(2, 2);
    b.put(static_cast<unsigned>(literals.size()) - 257, 5).put(static_cast<unsigned>(distances.size()) - 1, 5).put(19 - 4, 4);
    for (int i = 0; i < 19; ++i) b.put(i < 3 ? 0 : 4, 3); // the order begins with 16, 17, 18
    for (const unsigned l : literals) b.code(l, 4);
    for (const unsigned l : distances) b.code(l, 4);
    return b;
}

void test_bad_streams() {
    const auto reads = [](const Buf& z, const Buf& row) { // a grey picture of one row
        Rgba out;
        const Status s = read(png_of(static_cast<u32>(row.size()) - 1, 1, 8, 0, 0, z), out);
        if (!s.is_ok()) {
            CHECK(s.message() == "its pixels do not inflate");
            return false;
        }
        for (std::size_t i = 1; i < row.size(); ++i) CHECK(out.data[(i - 1) * 4] == row[i]);
        return true;
    };
    // Fixed codes: literal 0 is 00110000; length 3 is symbol 257, 0000001; end of block 0000000.
    const Buf four{0, 0, 0, 0};
    const auto fixed = [] {
        Bits b;
        b.put(1, 1).put(1, 2);
        return b;
    };
    CHECK(reads(fixed().code(0x30, 8).code(1, 7).code(0, 5).code(0, 7).ended(four), four));
    CHECK(!reads(fixed().code(0x30, 8).code(1, 7).code(1, 5).code(0, 7).ended(four), four));  // from before the start
    CHECK(!reads(fixed().code(0x30, 8).code(1, 7).code(30, 5).code(0, 7).ended(four), four)); // distance code 30
    CHECK(!reads(fixed().code(0x30, 8).code(0xc6, 8).code(0, 5).code(0, 7).ended(four), four)); // length symbol 286
    CHECK(!reads(fixed().code(1, 7).code(0, 5).code(0, 7).ended(four), four));                // a match with nothing before
    Bits three;
    CHECK(!reads(three.put(1, 1).put(3, 2).put(0, 32).ended(four), four)); // block type 3
    Buf inverse = stored(four);
    CHECK(reads(inverse, four));
    inverse[5] ^= 1;
    CHECK(!reads(inverse, four)); // a stored block's length and its inverse differ
    // The longest match, one byte over and over, past the end of what the size needs or not.
    const Buf run(259);
    CHECK(reads(fixed().code(0x30, 8).code(0xc5, 8).code(0, 5).code(0, 7).ended(run), run));
    CHECK(reads(fixed().code(0x30, 8).code(0xc5, 8).code(0, 5).code(0, 7).ended(run), four)); // more than is needed

    // Dynamic codes: literal 0 is 0, end of block 10, length 3 11.
    std::vector<unsigned> l(258);
    l[0] = 1;
    l[256] = 2;
    l[257] = 2;
    const auto body = [](Bits b) { return b.code(0, 1).code(3, 2).code(0, 1).code(2, 2); };
    CHECK(reads(body(dynamic_header(l, {1})).ended(four), four));     // a lone one-bit distance code is allowed
    CHECK(reads(body(dynamic_header(l, {1, 1})).ended(four), four));  // a whole code
    CHECK(!reads(body(dynamic_header(l, {2})).ended(four), four));    // a lone two-bit code is not
    CHECK(!reads(body(dynamic_header(l, {1, 1, 1})).ended(four), four)); // too many codes
    CHECK(!reads(body(dynamic_header(l, {0})).ended(four), four));    // no distance code, and one used
    CHECK(reads(dynamic_header(l, {0}).code(0, 1).code(0, 1).code(0, 1).code(0, 1).code(2, 2).ended(four), four)); // none used
    CHECK(!reads(dynamic_header(l, {1}).code(0, 1).code(3, 2).code(1, 1).code(2, 2).ended(four), four)); // the code not given
    std::vector<unsigned> bad = l;
    bad[1] = 2;
    CHECK(!reads(body(dynamic_header(bad, {1})).ended(four), four)); // more literal codes than fit
    bad = l;
    bad[257] = 0;
    CHECK(!reads(dynamic_header(bad, {1}).code(0, 1).code(0, 1).code(0, 1).code(0, 1).code(2, 2).ended(four), four)); // fewer
    bad = l;
    bad[256] = 0;
    bad[1] = 2;
    CHECK(!reads(body(dynamic_header(bad, {1})).ended(four), four)); // no end of block
    bad = l;
    bad.resize(287);
    CHECK(!reads(body(dynamic_header(bad, {1})).ended(four), four)); // over 286 literal codes
    CHECK(!reads(body(dynamic_header(l, std::vector<unsigned>{1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                              0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}))
                     .ended(four), four)); // over 30 distance codes
    // Repeats: code lengths 1 -> 0, 18 -> 10, 16 -> 11 (order 16 17 18 0 8 7 9 6 10 5 11 4 12 3 13 2 14 1).
    const auto repeats = [] {
        Bits b;
        b.put(1, 1).put(2, 2).put(0, 5).put(1, 5).put(18 - 4, 4); // 257 literal codes, 2 distance codes
        for (int i = 0; i < 18; ++i) b.put(i == 17 ? 1 : i == 0 || i == 2 ? 2 : 0, 3);
        return b;
    };
    // 1, then 255 zeros (138 + 117), 1, then the distances 1 1: literal 0 is 0, end of block 1.
    CHECK(reads(repeats().code(0, 1).code(3, 2).put(127, 7).code(3, 2).put(106, 7).code(0, 1).code(0, 1).code(0, 1)
                    .code(0, 4).code(1, 1).ended(four), four));
    CHECK(!reads(repeats().code(2, 2).put(0, 2).put(0, 32).ended(four), four)); // a repeat of nothing
    CHECK(!reads(repeats().code(0, 1).code(3, 2).put(127, 7).code(3, 2).put(127, 7).put(0, 32).ended(four), four)); // past the end
    // Codes of fifteen bits: longer than the quick table's.
    std::vector<unsigned> deep(258);
    for (unsigned i = 0; i < 14; ++i) deep[i] = i + 1;
    deep[14] = 15;
    deep[256] = 15;
    Buf row;
    Bits b = dynamic_header(deep, {0});
    for (unsigned i = 0; i < 15; ++i) { // symbol i is i ones and a zero; the fifteenth bit tells the last two apart
        const unsigned len = i < 14 ? i + 1 : 15;
        b.code((1u << len) - 2, len);
        row.push_back(static_cast<u8>(i));
    }
    CHECK(reads(b.code(0x7fff, 15).ended(row), row));
}

// ---- Work ----

// How often a call asks to be stopped: once a row, a block and a piece of the buffer, so a count of the work done.
struct Asked {
    u64 times = 0;
    u64 stop_at = 0; // the time it says yes; 0: never
    std::function<bool()> asker() {
        return [this] { return ++times == stop_at; };
    }
};

// The work of reading `file` both ways, and whether it is read.
bool work(const Buf& file, u64& times) {
    Rgba out;
    Asked whole;
    const Status a = decode_png(file.data(), file.size(), out, 64ull * 1024 * 1024, whole.asker());
    Asked scaled;
    const Status b = decode_png_scaled(file.data(), file.size(), 2000, out, scaled.asker());
    CHECK(a.code() == b.code() && a.message() == b.message());
    if (!a.is_ok()) CHECK(a.message() == "its pixels do not inflate");
    times = std::max(whole.times, scaled.times);
    return a.is_ok();
}

void test_work() {
    const Buf row{0, 1, 2, 3}; // 1 x 1 RGB
    const auto file = [&](const Buf& z) { return png_of(1, 1, 8, 2, 0, z); };
    const auto last_stored = [&](Bits b) {
        b.put(1, 3);
        b.used = (b.used + 7) / 8 * 8;
        b.put(4, 16).put(0xfffb, 16);
        for (const u8 v : row) b.put(v, 8);
        return b.ended(row);
    };
    const auto empty_fixed = [](Bits& b) { b.put(0, 1).put(1, 2).put(0, 7); };
    const auto empty_stored = [](Bits& b) {
        b.put(0, 3);
        b.used = (b.used + 7) / 8 * 8;
        b.put(0, 16).put(0xffff, 16);
    };
    // A dynamic block of an end alone: code lengths 18 -> 0, 1 -> 1; 256 zeros, 1, 1.
    const auto empty_dynamic = [](Bits& b) {
        b.put(0, 1).put(2, 2).put(0, 5).put(0, 5).put(18 - 4, 4);
        for (int i = 0; i < 18; ++i) b.put(i == 2 || i == 17 ? 1 : 0, 3);
        b.code(1, 1).put(127, 7).code(1, 1).put(107, 7).code(0, 1).code(0, 1).code(0, 1);
    };
    u64 times = 0;
    for (const std::function<void(Bits&)>& block : std::vector<std::function<void(Bits&)>>{empty_fixed, empty_stored, empty_dynamic}) {
        // As many as an encoder that flushes might write are read,
        Bits few;
        for (int n = 0; n < 1000; ++n) block(few);
        CHECK(work(file(last_stored(few)), times));
        CHECK(times < 1100);
        // and a file full of them is given up soon, however long it is.
        Bits many;
        for (int n = 0; n < 100000; ++n) block(many);
        CHECK(!work(file(last_stored(many)), times));
        CHECK(times < 1100);
    }
    // Two after every byte of the picture, though, is an encoder that flushes each byte: any number of them.
    Bits flushed;
    Buf line(3001, 0x30); // literal 0x30 is code 0x60, in eight bits
    line[0] = 0;
    for (const u8 v : line) {
        flushed.put(0, 1).put(1, 2).code(0x30u + v, 8).code(0, 7);
        empty_fixed(flushed);
        empty_stored(flushed);
    }
    flushed.put(1, 1).put(1, 2).code(0, 7);
    CHECK(work(png_of(3000, 1, 8, 0, 0, flushed.ended(line)), times));
    CHECK(times < 3001 * 3 + 100);
    // Thousands of chunks: work for the pixels, none for the chunks.
    const Buf z = stored(row);
    std::vector<Chunk> chunks(200000, Chunk{"IDAT", {}});
    chunks.insert(chunks.end(), 1000, Chunk{"tEXt", {'a'}});
    CHECK(work(png_of(1, 1, 8, 2, 0, z, chunks, 1), times));
    CHECK(times < 10);
}

void test_stop() {
    // Told to stop at any one of the times it asks, each call gives up at once, whatever it was doing.
    const Rgba p = picture(24, 16);
    Buf rows = rows_of(24, 16, 8, 2, true, 0, [&](u32 x, u32 y, int c) { return unsigned{pixel(p, x, y)[static_cast<std::size_t>(c)]}; });
    for (const Buf& file : {png_of(24, 16, 8, 2, 0, bytes(kZlibDynamic)), png_of(24, 16, 8, 2, 1, stored(rows, 100))}) {
        for (const bool scaled : {false, true}) {
            const auto call = [&](Rgba& out, Asked& asked) {
                return scaled ? decode_png_scaled(file.data(), file.size(), 10, out, asked.asker())
                              : decode_png(file.data(), file.size(), out, 1000, asked.asker());
            };
            Rgba out;
            Asked all;
            CHECK(call(out, all).is_ok());
            CHECK(all.times > 16); // each row, and more
            for (u64 n = 1; n <= all.times; ++n) {
                Asked some;
                some.stop_at = n;
                Rgba none;
                const Status s = call(none, some);
                CHECK(s.code() == Status::Code::Refused && s.message() == "stopped");
                CHECK(some.times == n && none.data.empty());
            }
        }
    }
    Asked all;
    CHECK(!encode_png(p, all.asker()).empty());
    CHECK(all.times > 16);
    for (u64 n = 1; n <= all.times; ++n) {
        Asked some;
        some.stop_at = n;
        CHECK(encode_png(p, some.asker()).empty() && some.times == n);
    }
    // A large picture is asked about more often than its rows: within a row of a megabyte too.
    const Rgba wide = make(400000, 1, [](u32 x, u32) { return Buf{static_cast<u8>(x), static_cast<u8>(x >> 8), 0, 255}; });
    Asked in_row;
    const Buf file = encode_png(wide, in_row.asker());
    CHECK(in_row.times > 30);
    Asked reading;
    Rgba out;
    CHECK(decode_png(file.data(), file.size(), out, 400000, reading.asker()).is_ok());
    CHECK(reading.times > 10);
}

void test_scaled_reading() {
    // Larger pictures, over many of the inflater's pieces, at sides that divide them and that do not.
    Random random{5};
    const Rgba big = make(620, 431, [&](u32 x, u32 y) {
        const u64 v = random.next();
        return Buf{static_cast<u8>(x + y), static_cast<u8>(v), static_cast<u8>(x * y), (v >> 60) == 0 ? u8{0} : static_cast<u8>(v >> 8)};
    });
    const auto sample = [&](u32 x, u32 y, int c) { return unsigned{big.data[(std::size_t{y} * 620 + x) * 4 + static_cast<std::size_t>(c)]}; };
    for (const Buf& file : {encode_png(big), png(620, 431, 8, 6, 1, rows_of(620, 431, 8, 6, true, 3, sample))}) {
        CHECK(same(good(file), big));
        for (const u32 side : {0u, 1u, 2u, 97u, 155u, 310u, 433u, 619u, 620u, 621u, 0xffffffffu}) CHECK(scaled_is_the_same(file, side));
    }
    // Long and thin, both ways; no side under one pixel.
    for (const auto& size : std::vector<std::pair<u32, u32>>{{5000, 1}, {1, 5000}, {3001, 2}, {2, 3001}}) {
        const Buf file = encode_png(make(size.first, size.second, [](u32 x, u32 y) { return Buf{static_cast<u8>(x), static_cast<u8>(y), 7, 255}; }));
        for (const u32 side : {1u, 9u, 1000u, 2999u}) CHECK(scaled_is_the_same(file, side));
    }
    Rgba out;
    CHECK(read_scaled(encode_png(big), 100, out).is_ok() && out.width == 100 && out.height == 70); // 69.5
    // Every way of cutting a pixel's edge: the one step back that a rounding asks for.
    for (u32 h = 1; h <= 120; ++h) {
        const Buf file = encode_png(make(1, h, [&](u32, u32) { return Buf{static_cast<u8>(random.next()), 1, 2, 255}; }));
        for (u32 side = 1; side <= h; ++side) CHECK(scaled_is_the_same(file, side));
    }
    // A side whose one row would be too much memory; the bound on pixels, the caller's.
    CHECK(read_scaled(png(1000001, 1, 1, 0, 0, Buf(125002)), 10, out).message() == "1000001 x 1 pixels has a side past the 1000000 scaled here");
    CHECK(read_scaled(png(1000000, 1, 1, 0, 0, Buf(125001)), 10, out).is_ok() && out.width == 10 && out.height == 1);
    CHECK(read_scaled(png(2, 1, 8, 0, 0, {0, 1, 2}), 1, out, {}, 1).message() == "2 x 1 pixels is past the 1 decoded here");
}

void test_not_ours() {
    // 12 x 8, written by macOS's sips from a bitmap.
    CHECK(same(good(bytes(kSips)), make(12, 8, [](u32 x, u32 y) {
                   return Buf{static_cast<u8>(x * 20), static_cast<u8>(y * 30), static_cast<u8>((x ^ y) * 16), 255};
               })));
}

// ---- Writing ----

u32 crc(const u8* p, std::size_t n) {
    u32 c = 0xffffffffu;
    for (std::size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xedb88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

u32 at32(const Buf& b, std::size_t i) {
    return (u32{b[i]} << 24) | (u32{b[i + 1]} << 16) | (u32{b[i + 2]} << 8) | b[i + 3];
}

// Written, its chunks checked, read back the same.
Buf round_trip(const Rgba& image) {
    const Buf file = encode_png(image);
    std::string types;
    for (std::size_t at = 8; at < file.size();) {
        const std::size_t n = at32(file, at);
        CHECK(at + 12 + n <= file.size());
        types += static_cast<char>(file[at + 5]); // H, D or E
        CHECK(at32(file, at + 8 + n) == crc(file.data() + at + 4, n + 4));
        at += 12 + n;
    }
    CHECK(types.size() >= 3 && types == "H" + std::string(types.size() - 2, 'D') + "E");
    CHECK(same(good(file), image));
    return file;
}

void test_writing() {
    CHECK(crc(reinterpret_cast<const u8*>("123456789"), 9) == 0xcbf43926u);
    // v1's: RGB when opaque, RGBA when not.
    Rgba i;
    i.width = 7;
    i.height = 5;
    for (int n = 0; n < 7 * 5 * 4; ++n) i.data.push_back(n % 4 == 3 ? u8{255} : static_cast<u8>(n * 37));
    CHECK(round_trip(i)[25] == 2);
    i.data[3] = 10;
    CHECK(round_trip(i)[25] == 6);

    Random random{11};
    for (u32 w = 1; w <= 20; ++w) {
        for (u32 h = 1; h <= 4; ++h) {
            round_trip(make(w, h, [&](u32, u32) {
                const u64 v = random.next();
                return Buf{static_cast<u8>(v), static_cast<u8>(v >> 8), static_cast<u8>(v >> 16), static_cast<u8>(v >> 24)};
            }));
        }
    }
    // One colour: long matches, one distance.
    CHECK(round_trip(make(700, 500, [](u32, u32) { return Buf{9, 9, 9, 255}; })).size() < 2500);
    // Noise: stored blocks, no larger than the pixels but for the blocks' heads, over more than one IDAT.
    const Rgba noise = make(700, 500, [&](u32, u32) {
        const u64 v = random.next();
        return Buf{static_cast<u8>(v), static_cast<u8>(v >> 8), static_cast<u8>(v >> 16), static_cast<u8>(v >> 24)};
    });
    const std::size_t size = round_trip(noise).size();
    CHECK(size > (std::size_t{1} << 20) && size < noise.data.size() + 500 + 1000);
    // Few values, very unevenly: codes cut to fifteen bits, over many blocks.
    round_trip(make(600, 400, [&](u32, u32) {
        u8 v = 0;
        while (v < 40 && (random.next() & 1) != 0) ++v;
        return Buf{v, static_cast<u8>(v * v), static_cast<u8>(random.below(50) == 0 ? random.next() : 0), 255};
    }));
    // The same noise again and again: matches far back, up to the window's edge and past it.
    for (const u32 period : {10900u, 10922u, 10923u, 10930u}) {
        std::vector<u8> once;
        for (u32 n = 0; n < period * 3; ++n) once.push_back(static_cast<u8>(random.next()));
        Rgba far = make(period, 3, [&](u32 x, u32) { return Buf{once[x * 3], once[x * 3 + 1], once[x * 3 + 2], 255}; });
        round_trip(far);
        std::reverse(far.data.begin(), far.data.end()); // alpha first: not opaque
        round_trip(far);
    }
    // Nothing to write.
    CHECK(encode_png(Rgba{}).empty());
    i.data.pop_back();
    CHECK(encode_png(i).empty());
    i.data.resize(7 * 5 * 4);
    i.width = 0;
    CHECK(encode_png(i).empty());
}

// ---- Scaling ----

void test_scaling() {
    // v1's: 4 x 2 to 2 x 1. The left block opaque, a plain average; in the right one the clear blue counts for alpha only.
    Rgba i;
    i.width = 4;
    i.height = 2;
    i.data = {0,   0,   0,   255, 100, 100, 100, 255, 255, 0, 0, 255, 0, 0, 255, 0,
              200, 200, 200, 255, 100, 100, 100, 255, 255, 0, 0, 255, 0, 0, 255, 0};
    const Rgba half = scale_down(i, 2, 1);
    CHECK(half.width == 2 && half.height == 1);
    CHECK(half.data == Buf({100, 100, 100, 255, 255, 0, 0, 128}));
    // v1's thirds: each pixel covers one and a third.
    Rgba line;
    line.width = 4;
    line.height = 1;
    line.data = {0, 0, 0, 255, 90, 90, 90, 255, 180, 180, 180, 255, 255, 255, 255, 255};
    CHECK(scale_down(line, 3, 1).data == Buf({22, 22, 22, 255, 135, 135, 135, 255, 236, 236, 236, 255}));
    // The same down a column.
    std::swap(line.width, line.height);
    CHECK(scale_down(line, 1, 3).data == Buf({22, 22, 22, 255, 135, 135, 135, 255, 236, 236, 236, 255}));
    // Alpha weighs: (100 * 51 + 200 * 204) / 255 = 180, alpha (51 + 204) / 2 = 127.5.
    Rgba two;
    two.width = 2;
    two.height = 1;
    two.data = {100, 0, 10, 51, 200, 0, 10, 204};
    CHECK(scale_down(two, 1, 1).data == Buf({180, 0, 10, 128}));
    two.data = {100, 1, 2, 0, 200, 3, 4, 0};
    CHECK(scale_down(two, 1, 1).data == Buf({0, 0, 0, 0})); // all clear
    // The same size is the same picture; one colour stays that colour at any size.
    const Rgba p = picture(31, 17);
    CHECK(same(scale_down(p, 31, 17), p));
    const Rgba plain = make(37, 23, [](u32, u32) { return Buf{255, 254, 3, 255}; });
    for (u32 w = 1; w <= 37; ++w) {
        const u32 h = 1 + w % 23;
        CHECK(same(scale_down(plain, w, h), make(w, h, [](u32, u32) { return Buf{255, 254, 3, 255}; })));
    }
    // Nothing for nothing.
    CHECK(scale_down(p, 0, 5).data.empty() && scale_down(p, 0, 5).width == 0);
    CHECK(scale_down(p, 5, 0).data.empty());
    CHECK(scale_down(Rgba{}, 5, 5).data.empty());
    Rgba wrong = p;
    wrong.data.pop_back();
    CHECK(scale_down(wrong, 5, 5).data.empty());
    wrong = p;
    wrong.height = 0xffffffffu;
    CHECK(scale_down(wrong, 5, 5).data.empty());
}

// ---- Damage ----

// Refused with a reason, or a whole picture that can be scaled and written.
bool harmless(const Buf& file) {
    Rgba out;
    const Status s = read(file, out, 1u << 16);
    CHECK(scaled_is_the_same(file, 1 + static_cast<u32>(file.size() % 23), 1u << 16) == s.is_ok());
    if (!s.is_ok()) {
        CHECK(s.code() == Status::Code::Refused && !s.message().empty() && out.data.empty());
        return false;
    }
    CHECK(out.width > 0 && out.height > 0 && out.data.size() == std::size_t{out.width} * out.height * 4);
    const Rgba small = scale_down(out, (out.width + 1) / 2, (out.height + 2) / 3);
    CHECK(same(good(encode_png(small)), small));
    return true;
}

void damage(Buf& b, Random& random) {
    for (std::size_t n = 1 + random.below(4); n > 0 && !b.empty(); --n) {
        const std::size_t at = random.below(b.size());
        switch (random.below(6)) {
        case 0: b[at] = static_cast<u8>(random.next()); break;
        case 1: b[at] = static_cast<u8>(b[at] ^ (1u << random.below(8))); break;
        case 2: b[at] = random.below(2) == 0 ? u8{0} : u8{255}; break;
        case 3: b.erase(b.begin() + static_cast<std::ptrdiff_t>(at)); break;
        case 4: b.insert(b.begin() + static_cast<std::ptrdiff_t>(at), static_cast<u8>(random.next())); break;
        default: b.resize(at); break;
        }
    }
}

void test_damage() {
    Random random{20261224};
    const Rgba p = picture(24, 16);
    std::vector<Buf> files{bytes(kSips), encode_png(p), png_of(24, 16, 8, 2, 0, bytes(kZlibFixed)),
                           png_of(24, 16, 8, 2, 0, bytes(kZlibDynamic), {}, 40)};
    const Buf palette(48, 99);
    const auto grey = [](u32 x, u32 y, int) { return (x + y) & 15u; };
    files.push_back(png(24, 16, 4, 3, 1, rows_of(24, 16, 4, 3, true, 1, grey), {{"PLTE", palette}, {"tRNS", {1, 2, 3}}}));
    files.push_back(png(24, 16, 16, 0, 0, rows_of(24, 16, 16, 0, false, 2, grey), {{"tRNS", {0, 5}}}));
    int read_all = 0;
    int refused = 0;
    for (int n = 0; n < 6000; ++n) { // anywhere in the file
        Buf file = files[static_cast<std::size_t>(n) % files.size()];
        damage(file, random);
        ++(harmless(file) ? read_all : refused);
    }
    CHECK(read_all > 100 && refused > 1000);

    // The header and the rows only, the stream and its checksum whole: what comes after inflating.
    read_all = refused = 0;
    for (int n = 0; n < 6000; ++n) {
        constexpr int kColours[] = {0, 2, 3, 4, 6};
        constexpr int kDepths[] = {1, 2, 4, 8, 16};
        const int colour = kColours[random.below(5)];
        const int depth = kDepths[random.below(5)];
        const u32 w = static_cast<u32>(1 + random.below(20));
        const u32 h = static_cast<u32>(1 + random.below(20));
        Buf rows(random.below(2500));
        for (u8& v : rows) v = static_cast<u8>(random.below(random.below(8) == 0 ? 256 : 5));
        Buf plte(random.below(800));
        Buf trns(random.below(300));
        ++(harmless(png(w, h, depth, colour, static_cast<int>(random.below(2)), rows, {{"PLTE", plte}, {"tRNS", trns}})) ? read_all : refused);
    }
    CHECK(read_all > 100 && refused > 1000);

    // Random bits as a deflate stream, which reach every kind of block.
    for (int n = 0; n < 6000; ++n) {
        Buf z{0x78, 0x01};
        for (std::size_t k = random.below(200); k > 0; --k) z.push_back(static_cast<u8>(random.next()));
        if (z.size() > 2 && random.below(2) == 0) z[2] = static_cast<u8>((z[2] & 0xf8)| 5); // a last, dynamic block
        harmless(png_of(static_cast<u32>(1 + random.below(30)), 3, 8, 0, 0, z));
    }
}

// ---- By hand ----

// Like a screenshot: panels, lines of text-like marks, a soft shadow, and one part a photograph (a gradient and noise).
Rgba screenshot(u32 width, u32 height) {
    Rgba i;
    i.width = width;
    i.height = height;
    i.data.resize(std::size_t{width} * height * 4);
    Random random{3};
    std::vector<u64> glyphs(96);
    for (u64& g : glyphs) g = random.next() & random.next();
    std::size_t o = 0;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x, o += 4) {
            u32 r = 30, g = 33, b = 39;
            if (x > width / 5) r = g = b = 250;
            const u32 column = x / 8;
            const u32 line = y / 20;
            if (x > width * 3 / 4 && y > height * 2 / 3) {
                const u32 n = static_cast<u32>(random.next() & 7);
                r = 40 + x * 160 / width + n;
                g = 60 + y * 120 / height + n;
                b = 200 - x * 100 / width + n;
            } else if (y % 20 < 16 && (line * 7) % 100 + 40 > column % 160) {
                const u64 glyph = glyphs[(column * 31 + line * 17 + column * line) % 96];
                if (((glyph >> ((y % 20) / 2 * 8 + x % 8)) & 1) != 0) {
                    r = x > width / 5 ? 40 + (x % 3) * 20 : 210;
                    g = b = x > width / 5 ? 40 : 210;
                }
            } else if (x > width / 5 && x < width / 5 + 40) {
                r = g = b = 210 + x - width / 5;
            }
            i.data[o] = static_cast<u8>(r);
            i.data[o + 1] = static_cast<u8>(g);
            i.data[o + 2] = static_cast<u8>(b);
            i.data[o + 3] = 255;
        }
    }
    return i;
}

void save(const char* path, const Buf& b) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    CHECK(f.good());
}

int speed(const char* path) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
        return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count());
    };
    Rgba big = screenshot(8000, 6000);
    big.data[3] = 254; // RGBA
    const Clock::time_point t0 = Clock::now();
    const Buf file = encode_png(big);
    const Clock::time_point t1 = Clock::now();
    const Rgba read_back = good(file);
    const Clock::time_point t2 = Clock::now();
    const Rgba small = scale_down(read_back, 2000, 1500);
    const Clock::time_point t3 = Clock::now();
    const Buf out = encode_png(small);
    const Clock::time_point t4 = Clock::now();
    CHECK(same(read_back, big));
    std::printf("8000 x 6000 RGBA, %zu bytes: decode %lld ms, scale to 2000 x 1500 %lld ms, encode that %lld ms (%zu bytes); encode the whole %lld ms\n",
                file.size(), ms(t1, t2), ms(t2, t3), ms(t3, t4), out.size(), ms(t0, t1));
    save(path, encode_png(screenshot(2000, 1500)));
    return 0;
}

int recode(const char* from, const char* to) {
    std::ifstream f(from, std::ios::binary);
    const Buf file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    save(to, round_trip(good(file)));
    return 0;
}

int scale(const char* from, const char* side) {
    using Clock = std::chrono::steady_clock;
    std::ifstream f(from, std::ios::binary | std::ios::ate);
    Buf file(static_cast<std::size_t>(f.tellg()));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
    Rgba out;
    Asked asked;
    const Clock::time_point t = Clock::now();
    const Status s = decode_png_scaled(file.data(), file.size(), static_cast<u32>(std::strtoul(side, nullptr, 10)), out, asked.asker());
    std::printf("%s: %s, %u x %u, %lld ms, asked %llu times\n", from, s.is_ok() ? "ok" : s.message().c_str(), out.width, out.height,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count()),
                static_cast<unsigned long long>(asked.times));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--speed") == 0) return speed(argv[2]);
    if (argc == 4 && std::strcmp(argv[1], "--recode") == 0) return recode(argv[2], argv[3]);
    if (argc == 4 && std::strcmp(argv[1], "--scale") == 0) return scale(argv[2], argv[3]);
    test_v1_reading();
    test_v1_refusals();
    test_headers();
    test_every_form();
    test_blocks();
    test_bad_streams();
    test_work();
    test_stop();
    test_scaled_reading();
    test_not_ours();
    test_writing();
    test_scaling();
    test_damage();
    std::printf("png_scale: %d checks passed\n", g_checks);
    return 0;
}
