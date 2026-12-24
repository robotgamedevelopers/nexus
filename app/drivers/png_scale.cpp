#include "png_scale.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>

namespace nexus::app::drivers {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr std::array<u8, 8> kSignature{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};

// Deflate's tables (RFC 1951, 3.2.5 and 3.2.7).
constexpr unsigned kMaxBits = 15;
constexpr unsigned kEndOfBlock = 256;
constexpr std::array<u16, 29> kLenBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                       31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<u8, 29> kLenExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<u16, 30> kDistBase{1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<u8, 30> kDistExtra{0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr std::array<u8, 19> kCodeLengthOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

// The most bytes one compressed byte can stand for: 258 bytes for a one-bit length code and a one-bit distance code.
constexpr u64 kMaxInflateRatio = 1032;

u32 read_be32(const u8* p) {
    return (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
}

u32 adler32(const u8* p, std::size_t n) {
    u32 a = 1;
    u32 b = 0;
    while (n > 0) {
        const std::size_t run = std::min<std::size_t>(n, 5552); // the most before b can pass 32 bits
        for (std::size_t i = 0; i < run; ++i) {
            a += p[i];
            b += a;
        }
        a %= 65521;
        b %= 65521;
        p += run;
        n -= run;
    }
    return (b << 16) | a;
}

std::array<u8, 288> fixed_lengths() {
    std::array<u8, 288> l{};
    for (std::size_t i = 0; i < l.size(); ++i) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    return l;
}

// ---------------------------------------------------------------------------------------------------------------------
// Inflate.

// Bits, the lowest of each byte first. `count` bits of `buf` are real; a caller checks it before it uses any, so the
// end of the input is an error and never a read past it. (Above them `buf` may hold more of the next byte, which the
// next refill puts there again.)
struct BitReader {
    const u8* p;
    const u8* end;
    u64 buf = 0;
    unsigned count = 0;

    void refill() { // to at least 56 bits, or all there are
        if (end - p >= 8) {
            u64 v = 0;
            for (unsigned i = 0; i < 8; ++i) v |= u64{p[i]} << (8 * i);
            buf |= v << count;
            const unsigned bytes = (63 - count) >> 3;
            p += bytes;
            count += bytes * 8;
        } else {
            while (count <= 56 && p < end) {
                buf |= u64{*p++} << count;
                count += 8;
            }
        }
    }
    void drop(unsigned n) {
        buf >>= n;
        count -= n;
    }
    bool take(unsigned n, unsigned& v) { // n <= 16
        if (count < n) refill();
        if (count < n) return false;
        v = static_cast<unsigned>(buf & ((u64{1} << n) - 1));
        drop(n);
        return true;
    }
    void to_byte() { // gives back the whole bytes not used
        p -= count / 8;
        buf = 0;
        count = 0;
    }
};

class Decoder {
public:
    // Takes n (<= 288) code lengths (each <= 15). As zlib does: more codes than fit are refused, fewer too, except a
    // single one-bit code or none at all (whose use is then an error) where `may_be_incomplete`.
    bool build(const u8* lengths, std::size_t n, bool may_be_incomplete) {
        counts_.fill(0);
        for (std::size_t i = 0; i < n; ++i) ++counts_[lengths[i]];
        counts_[0] = 0;
        int left = 1;
        unsigned longest = 0;
        for (unsigned len = 1; len <= kMaxBits; ++len) {
            left = left * 2 - counts_[len];
            if (left < 0) return false;
            if (counts_[len] != 0) longest = len;
        }
        if (left > 0 && !(may_be_incomplete && longest <= 1)) return false;

        std::array<u16, kMaxBits + 2> at{};
        std::array<u32, kMaxBits + 2> next{};
        for (unsigned len = 1; len <= kMaxBits; ++len) {
            at[len + 1] = static_cast<u16>(at[len] + counts_[len]);
            next[len + 1] = (next[len] + counts_[len]) << 1;
        }
        fast_.fill(0);
        for (std::size_t s = 0; s < n; ++s) {
            const unsigned len = lengths[s];
            if (len == 0) continue;
            symbols_[at[len]++] = static_cast<u16>(s);
            const u32 code = next[len]++;
            if (len > kFastBits) continue;
            u32 reversed = 0;
            for (unsigned i = 0; i < len; ++i) reversed |= ((code >> i) & 1u) << (len - 1 - i);
            for (u32 i = reversed; i < fast_.size(); i += 1u << len) fast_[i] = static_cast<u16>((s << 4) | len);
        }
        return true;
    }

    // The next symbol, or -1 for a code that is not one or the end of the input. The caller has refilled.
    int decode(BitReader& in) const {
        const unsigned entry = fast_[in.buf & (fast_.size() - 1)];
        if (entry != 0) {
            const unsigned len = entry & 15;
            if (len > in.count) return -1;
            in.drop(len);
            return static_cast<int>(entry >> 4);
        }
        int code = 0;
        int first = 0;
        int index = 0;
        for (unsigned len = 1; len <= kMaxBits && len <= in.count; ++len) {
            code |= static_cast<int>((in.buf >> (len - 1)) & 1);
            const int count = counts_[len];
            if (code - first < count) {
                in.drop(len);
                return symbols_[static_cast<std::size_t>(index + code - first)];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

private:
    static constexpr unsigned kFastBits = 10;
    std::array<u16, std::size_t{1} << kFastBits> fast_{}; // symbol << 4 | length by the next bits; 0: a longer code or none
    std::array<u16, kMaxBits + 1> counts_{};
    std::array<u16, 288> symbols_{};
};

bool read_dynamic_codes(BitReader& in, Decoder& literals, Decoder& distances) {
    unsigned hlit = 0;
    unsigned hdist = 0;
    unsigned hclen = 0;
    if (!in.take(5, hlit) || !in.take(5, hdist) || !in.take(4, hclen)) return false;
    hlit += 257;
    hdist += 1;
    hclen += 4;
    if (hlit > 286 || hdist > 30) return false;
    std::array<u8, 19> cl{};
    for (unsigned i = 0; i < hclen; ++i) {
        unsigned v = 0;
        if (!in.take(3, v)) return false;
        cl[kCodeLengthOrder[i]] = static_cast<u8>(v);
    }
    Decoder lengths_code;
    if (!lengths_code.build(cl.data(), cl.size(), false)) return false;
    std::array<u8, 286 + 30> lengths{};
    const unsigned total = hlit + hdist;
    unsigned n = 0;
    while (n < total) {
        in.refill();
        const int symbol = lengths_code.decode(in);
        if (symbol < 0) return false;
        if (symbol < 16) {
            lengths[n++] = static_cast<u8>(symbol);
            continue;
        }
        u8 value = 0;
        unsigned repeat = 0;
        if (symbol == 16) {
            if (n == 0 || !in.take(2, repeat)) return false;
            value = lengths[n - 1];
            repeat += 3;
        } else if (symbol == 17) {
            if (!in.take(3, repeat)) return false;
            repeat += 3;
        } else {
            if (!in.take(7, repeat)) return false;
            repeat += 11;
        }
        if (repeat > total - n) return false;
        for (; repeat > 0; --repeat) lengths[n++] = value;
    }
    if (lengths[kEndOfBlock] == 0) return false;
    return literals.build(lengths.data(), hlit, true) && distances.build(lengths.data() + hlit, hdist, true);
}

enum class Inflated {
    Whole,   // the stream ended, its checksum right
    Surplus, // `out` is full and the stream holds more: the rest is not read
    Bad,
};

Inflated inflate_block(BitReader& in, const Decoder& literals, const Decoder& distances, u8* out, std::size_t cap,
                       std::size_t& pos) {
    for (;;) {
        if (in.count < 48) in.refill(); // one length and distance with their extra bits: 15 + 5 + 15 + 13
        const int symbol = literals.decode(in);
        if (symbol < 0) return Inflated::Bad;
        if (symbol < 256) {
            if (pos == cap) return Inflated::Surplus;
            out[pos++] = static_cast<u8>(symbol);
            continue;
        }
        if (symbol == static_cast<int>(kEndOfBlock)) return Inflated::Whole;
        const std::size_t l = static_cast<std::size_t>(symbol) - 257;
        if (l >= kLenBase.size()) return Inflated::Bad;
        unsigned extra = 0;
        if (!in.take(kLenExtra[l], extra)) return Inflated::Bad;
        std::size_t len = std::size_t{kLenBase[l]} + extra;
        const int d = distances.decode(in);
        if (d < 0 || static_cast<std::size_t>(d) >= kDistBase.size()) return Inflated::Bad;
        if (!in.take(kDistExtra[static_cast<std::size_t>(d)], extra)) return Inflated::Bad;
        const std::size_t dist = std::size_t{kDistBase[static_cast<std::size_t>(d)]} + extra;
        if (dist > pos) return Inflated::Bad;
        const bool surplus = len > cap - pos;
        if (surplus) len = cap - pos;
        u8* to = out + pos;
        const u8* from = to - dist;
        if (dist >= len) {
            if (len > 0) std::memcpy(to, from, len);
        } else if (dist == 1) {
            std::memset(to, *from, len);
        } else {
            for (std::size_t i = 0; i < len; ++i) to[i] = from[i];
        }
        pos += len;
        if (surplus) return Inflated::Surplus;
    }
}

// Inflates a zlib stream (RFC 1950) into out[0, cap); `got` is how many bytes it gave.
Inflated inflate_zlib(const u8* data, std::size_t size, u8* out, std::size_t cap, std::size_t& got) {
    got = 0;
    if (size < 2) return Inflated::Bad;
    const unsigned cmf = data[0];
    const unsigned flags = data[1];
    // Deflate, a window of at most 32 KiB, the header's own check, no preset dictionary.
    if ((cmf & 15) != 8 || (cmf >> 4) > 7 || (cmf * 256 + flags) % 31 != 0 || (flags & 0x20) != 0) return Inflated::Bad;
    BitReader in{data + 2, data + size};
    Decoder literals;
    Decoder distances;
    unsigned last = 0;
    while (last == 0) {
        unsigned type = 0;
        if (!in.take(1, last) || !in.take(2, type)) return Inflated::Bad;
        if (type == 0) {
            in.to_byte();
            if (in.end - in.p < 4) return Inflated::Bad;
            const std::size_t len = std::size_t{in.p[0]} | (std::size_t{in.p[1]} << 8);
            const std::size_t inverse = std::size_t{in.p[2]} | (std::size_t{in.p[3]} << 8);
            in.p += 4;
            if ((len ^ inverse) != 0xffff || static_cast<std::size_t>(in.end - in.p) < len) return Inflated::Bad;
            const std::size_t n = std::min(len, cap - got);
            if (n > 0) std::memcpy(out + got, in.p, n);
            got += n;
            in.p += len;
            if (n < len) return Inflated::Surplus;
            continue;
        }
        if (type == 1) {
            const std::array<u8, 288> l = fixed_lengths();
            std::array<u8, 32> d{};
            d.fill(5);
            if (!literals.build(l.data(), l.size(), false) || !distances.build(d.data(), d.size(), false)) {
                return Inflated::Bad;
            }
        } else if (type != 2 || !read_dynamic_codes(in, literals, distances)) {
            return Inflated::Bad;
        }
        const Inflated block = inflate_block(in, literals, distances, out, cap, got);
        if (block != Inflated::Whole) return block;
    }
    in.to_byte();
    if (in.end - in.p < 4 || read_be32(in.p) != adler32(out, got)) return Inflated::Bad;
    return Inflated::Whole;
}

// ---------------------------------------------------------------------------------------------------------------------
// The PNG's rows and pixels.

inline int paeth(int a, int b, int c) {
    const int pa = std::abs(b - c);
    const int pb = std::abs(a - c);
    const int pc = std::abs(a + b - 2 * c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

// Undoes one row's filter in place; `up` is the row above, undone (zeros above the first). False for a filter the
// standard does not have. bpp <= stride.
bool unfilter(unsigned filter, u8* row, const u8* up, std::size_t stride, std::size_t bpp) {
    switch (filter) {
    case 0:
        return true;
    case 1:
        for (std::size_t x = bpp; x < stride; ++x) row[x] = static_cast<u8>(row[x] + row[x - bpp]);
        return true;
    case 2:
        for (std::size_t x = 0; x < stride; ++x) row[x] = static_cast<u8>(row[x] + up[x]);
        return true;
    case 3:
        for (std::size_t x = 0; x < bpp; ++x) row[x] = static_cast<u8>(row[x] + (up[x] >> 1));
        for (std::size_t x = bpp; x < stride; ++x) row[x] = static_cast<u8>(row[x] + ((row[x - bpp] + up[x]) >> 1));
        return true;
    case 4:
        for (std::size_t x = 0; x < bpp; ++x) row[x] = static_cast<u8>(row[x] + up[x]);
        for (std::size_t x = bpp; x < stride; ++x) {
            row[x] = static_cast<u8>(row[x] + paeth(row[x - bpp], up[x], up[x - bpp]));
        }
        return true;
    default:
        return false;
    }
}

struct Header {
    u32 width = 0;
    u32 height = 0;
    unsigned depth = 0;
    unsigned colour = 0;
    unsigned interlace = 0;
};

// A chunk's body within the file.
struct Body {
    const u8* p = nullptr;
    std::size_t size = 0;
};

// What turns a row's samples into RGBA.
struct Pixels {
    unsigned depth = 0;
    unsigned colour = 0;
    unsigned channels = 0;
    bool keyed = false;          // tRNS names one grey or RGB value that is clear
    std::array<unsigned, 3> key{};
    std::array<u8, 256 * 4> palette{};

    // `n` pixels of `row` written at `out`, each `step` bytes after the last.
    void write(const u8* row, std::size_t n, u8* out, std::size_t step) const {
        if (depth == 8 && !keyed && (colour == 2 || colour == 6)) { // the common case, a screenshot
            for (std::size_t x = 0; x < n; ++x, row += channels, out += step) {
                out[0] = row[0];
                out[1] = row[1];
                out[2] = row[2];
                out[3] = colour == 6 ? row[3] : u8{255};
            }
            return;
        }
        // Sample i of the row, whole.
        const auto sample = [&](std::size_t i) -> unsigned {
            if (depth == 8) return row[i];
            if (depth == 16) return (unsigned{row[i * 2]} << 8) | row[i * 2 + 1];
            const std::size_t bit = i * depth;
            return (unsigned{row[bit >> 3]} >> (8 - depth - (bit & 7))) & ((1u << depth) - 1);
        };
        // Scaled to 8 bits: 16-bit samples keep their high byte (255 divides evenly by 1, 3 and 15).
        const unsigned shift = depth == 16 ? 8 : 0;
        const unsigned scale = depth < 8 ? 255 / ((1u << depth) - 1) : 1;
        for (std::size_t x = 0; x < n; ++x, out += step) {
            const std::size_t i = x * channels;
            const unsigned first = sample(i);
            if (colour == 3) {
                std::memcpy(out, palette.data() + std::size_t{first} * 4, 4); // first <= 255: the depth is at most 8
            } else if (colour == 0 || colour == 4) {
                out[0] = out[1] = out[2] = static_cast<u8>((first >> shift) * scale);
                out[3] = colour == 4 ? static_cast<u8>(sample(i + 1) >> shift) : keyed && first == key[0] ? u8{0} : u8{255};
            } else {
                const unsigned g = sample(i + 1);
                const unsigned b = sample(i + 2);
                out[0] = static_cast<u8>(first >> shift);
                out[1] = static_cast<u8>(g >> shift);
                out[2] = static_cast<u8>(b >> shift);
                out[3] = colour == 6                                              ? static_cast<u8>(sample(i + 3) >> shift)
                         : keyed && first == key[0] && g == key[1] && b == key[2] ? u8{0}
                                                                                  : u8{255};
            }
        }
    }
};

struct Pass {
    u32 x0, y0, dx, dy;
};
constexpr std::array<Pass, 7> kAdam7{
    {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}}};
constexpr std::array<Pass, 1> kPlain{{{0, 0, 1, 1}}};

constexpr u64 steps(u32 size, u32 from, u32 by) {
    return size > from ? (u64{size} - from + by - 1) / by : 0;
}

bool depth_allowed(unsigned colour, unsigned depth) {
    if (depth == 8) return true;
    if (depth == 16) return colour != 3;
    return (colour == 0 || colour == 3) && (depth == 1 || depth == 2 || depth == 4);
}

Status decode(const u8* data, std::size_t size, Rgba& out, u64 max_pixels) {
    if (data == nullptr || size < 8 || std::memcmp(data, kSignature.data(), 8) != 0) return Status::refused("not a PNG");
    Header h;
    bool header = false;
    bool has_palette = false;
    Body palette;
    Body trns;
    std::vector<u8> idat; // never more than the file
    std::size_t at = 8;
    while (size - at >= 8) {
        const std::size_t length = read_be32(data + at);
        const char* type = reinterpret_cast<const char*>(data + at + 4);
        const auto is = [&](const char* name) { return std::memcmp(type, name, 4) == 0; };
        const std::size_t left = size - at - 8;
        if (left < 4 || length > left - 4) return Status::refused("a chunk runs past the end");
        const Body body{data + at + 8, length};
        if (is("IHDR")) {
            if (length < 13) return Status::refused("a short header");
            h.width = read_be32(body.p);
            h.height = read_be32(body.p + 4);
            h.depth = body.p[8];
            h.colour = body.p[9];
            h.interlace = body.p[12];
            header = true;
        } else if (is("PLTE")) {
            palette = body;
            has_palette = true;
        } else if (is("tRNS")) {
            trns = body;
        } else if (is("IDAT")) {
            idat.insert(idat.end(), body.p, body.p + length);
        } else if (is("IEND")) {
            break;
        }
        at += 12 + length;
    }
    if (!header || h.width == 0 || h.height == 0) return Status::refused("no size");
    // The second bound keeps every size below within size_t, whatever max_pixels is: a pixel is at most 8 bytes, and
    // its row's filter byte one more.
    const u64 pixels = u64{h.width} * h.height;
    if (pixels > max_pixels || pixels > std::numeric_limits<std::size_t>::max() / 64) {
        return Status::refused(std::to_string(h.width) + " x " + std::to_string(h.height) + " pixels is past the " +
                               std::to_string(max_pixels) + " decoded here");
    }
    constexpr std::array<unsigned, 7> kChannels{1, 0, 3, 1, 2, 0, 4};
    const unsigned channels = h.colour < kChannels.size() ? kChannels[h.colour] : 0;
    if (channels == 0) return Status::refused("colour type " + std::to_string(h.colour));
    if (!depth_allowed(h.colour, h.depth)) {
        return Status::refused("bit depth " + std::to_string(h.depth) + " with colour type " + std::to_string(h.colour));
    }
    if (h.colour == 3 && !has_palette) return Status::refused("no palette");
    if (h.interlace > 1) return Status::refused("interlace method " + std::to_string(h.interlace));

    const unsigned bits = channels * h.depth;
    const std::size_t bpp = std::max(1u, bits / 8);
    const Pass* passes = h.interlace == 1 ? kAdam7.data() : kPlain.data();
    const std::size_t pass_count = h.interlace == 1 ? kAdam7.size() : kPlain.size();
    const auto stride_of = [&](u64 pixels_wide) { return static_cast<std::size_t>((pixels_wide * bits + 7) / 8); };
    std::size_t need = 0;
    for (std::size_t i = 0; i < pass_count; ++i) {
        const u64 pw = steps(h.width, passes[i].x0, passes[i].dx);
        const u64 ph = steps(h.height, passes[i].y0, passes[i].dy);
        if (pw > 0) need += static_cast<std::size_t>(ph) * (stride_of(pw) + 1);
    }
    if (idat.size() < 2) return Status::refused("its pixels do not inflate");
    if (need / kMaxInflateRatio > idat.size()) return Status::refused("its pixels end early");

    std::vector<u8> raw(need);
    std::size_t got = 0;
    if (inflate_zlib(idat.data(), idat.size(), raw.data(), need, got) == Inflated::Bad) {
        return Status::refused("its pixels do not inflate");
    }
    if (got < need) return Status::refused("its pixels end early");
    std::vector<u8>().swap(idat);

    Pixels convert;
    convert.depth = h.depth;
    convert.colour = h.colour;
    convert.channels = channels;
    if (h.colour == 3) {
        // An index past the palette is black, and one past tRNS opaque.
        for (std::size_t i = 0; i < 256; ++i) {
            for (std::size_t c = 0; c < 3; ++c) convert.palette[i * 4 + c] = i * 3 + c < palette.size ? palette.p[i * 3 + c] : u8{0};
            convert.palette[i * 4 + 3] = i < trns.size ? trns.p[i] : u8{255};
        }
    } else if ((h.colour == 0 || h.colour == 2) && trns.size >= std::size_t{channels} * 2) {
        convert.keyed = true;
        for (std::size_t c = 0; c < channels; ++c) convert.key[c] = (unsigned{trns.p[c * 2]} << 8) | trns.p[c * 2 + 1];
    }

    Rgba image;
    image.width = h.width;
    image.height = h.height;
    image.data.resize(static_cast<std::size_t>(pixels) * 4);
    const std::vector<u8> zeros(stride_of(h.width));
    u8* row = raw.data();
    for (std::size_t i = 0; i < pass_count; ++i) {
        const Pass& pass = passes[i];
        const std::size_t pw = static_cast<std::size_t>(steps(h.width, pass.x0, pass.dx));
        const std::size_t ph = static_cast<std::size_t>(steps(h.height, pass.y0, pass.dy));
        if (pw == 0 || ph == 0) continue;
        const std::size_t stride = stride_of(pw);
        const u8* up = zeros.data();
        for (std::size_t y = 0; y < ph; ++y) {
            const unsigned filter = *row++;
            if (!unfilter(filter, row, up, stride, bpp)) {
                return Status::refused("a row filter the standard does not have");
            }
            const std::size_t first = ((pass.y0 + y * pass.dy) * h.width + pass.x0) * 4;
            convert.write(row, pw, image.data.data() + first, std::size_t{pass.dx} * 4);
            up = row;
            row += stride;
        }
    }
    out = std::move(image);
    return Status::ok();
}

bool well_formed(const Rgba& image) {
    const u64 pixels = u64{image.width} * image.height;
    return pixels != 0 && image.data.size() % 4 == 0 && image.data.size() / 4 == pixels;
}

// ---------------------------------------------------------------------------------------------------------------------
// Deflate: hash chains and one step of lazy matching with zlib level 6's limits, a block every 16 Ki tokens in
// whichever of the three forms is smallest.

class BitWriter {
public:
    explicit BitWriter(std::vector<u8>& out) : out_(out) {}
    void put(u32 v, unsigned n) { // n <= 16
        buf_ |= u64{v} << count_;
        count_ += n;
        while (count_ >= 8) {
            out_.push_back(static_cast<u8>(buf_));
            buf_ >>= 8;
            count_ -= 8;
        }
    }
    void to_byte() {
        if (count_ > 0) put(0, 8 - count_);
    }

private:
    std::vector<u8>& out_;
    u64 buf_ = 0;
    unsigned count_ = 0;
};

// Huffman codes for some frequencies, none longer than `limit`, their bits ready to be written lowest first.
template <std::size_t N>
struct Codes {
    std::array<u8, N> lengths{};
    std::array<u16, N> bits{};

    void assign_bits() {
        std::array<u32, kMaxBits + 1> counts{};
        for (const u8 l : lengths) ++counts[l];
        counts[0] = 0;
        std::array<u32, kMaxBits + 2> next{};
        for (unsigned l = 1; l <= kMaxBits; ++l) next[l + 1] = (next[l] + counts[l]) << 1;
        for (std::size_t s = 0; s < N; ++s) {
            const unsigned len = lengths[s];
            if (len == 0) continue;
            const u32 code = next[len]++;
            u32 reversed = 0;
            for (unsigned i = 0; i < len; ++i) reversed |= ((code >> i) & 1u) << (len - 1 - i);
            bits[s] = static_cast<u16>(reversed);
        }
    }

    void build(std::array<u32, N> freq, unsigned limit) {
        lengths.fill(0);
        std::vector<std::pair<u32, std::size_t>> used; // frequency, symbol
        for (std::size_t s = 0; s < N; ++s) {
            if (freq[s] != 0) used.emplace_back(freq[s], s);
        }
        // Never fewer than two codes: a lone code is incomplete, which inflaters refuse in places.
        for (std::size_t s = 0; used.size() < 2; ++s) {
            if (freq[s] == 0) used.emplace_back(1u, s);
        }
        std::sort(used.begin(), used.end());
        // The two lightest nodes joined until one is left. The leaves are sorted and the joined nodes come out in
        // order, so the lightest is always at the front of one of the two runs.
        const std::size_t n = used.size();
        std::vector<u64> weight(2 * n - 1);
        std::vector<std::size_t> parent(2 * n - 1);
        for (std::size_t i = 0; i < n; ++i) weight[i] = used[i].first;
        std::size_t leaf = 0;
        std::size_t joined = n;
        for (std::size_t made = n; made < 2 * n - 1; ++made) {
            for (int k = 0; k < 2; ++k) {
                const bool take_leaf = leaf < n && (joined == made || weight[leaf] <= weight[joined]);
                const std::size_t node = take_leaf ? leaf++ : joined++;
                weight[made] += weight[node];
                parent[node] = made;
            }
        }
        std::vector<unsigned> level(2 * n - 1);
        std::array<u32, kMaxBits + 1> counts{};
        for (std::size_t i = 2 * n - 2; i-- > 0;) {
            level[i] = level[parent[i]] + 1;
            if (i < n) ++counts[std::min(level[i], limit)];
        }
        // Codes cut to the limit take more room than there is: lengthen the longest shorter code until they fit.
        u64 room = 0;
        for (unsigned l = 1; l <= limit; ++l) room += u64{counts[l]} << (limit - l);
        for (; room > (u64{1} << limit); --room) {
            unsigned l = limit - 1;
            while (counts[l] == 0) --l;
            --counts[limit];
            --counts[l];
            counts[l + 1] += 2;
        }
        std::size_t at = 0;
        for (unsigned l = limit; l > 0; --l) {
            for (u32 k = counts[l]; k > 0; --k) lengths[used[at++].second] = static_cast<u8>(l);
        }
        assign_bits();
    }
};

class Deflater {
public:
    // Appends `n` bytes of `data` (n > 0) to `out` as a zlib stream.
    static void zlib(const u8* data, std::size_t n, std::vector<u8>& out) {
        out.push_back(0x78);
        out.push_back(0x9c);
        Deflater(data, n, out).run();
        const u32 sum = adler32(data, n);
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<u8>(sum >> shift));
    }

private:
    static constexpr std::size_t kWindow = 32768;
    static constexpr std::size_t kMinMatch = 3;
    static constexpr std::size_t kMaxMatch = 258;
    static constexpr std::size_t kBlockTokens = 16384;
    static constexpr std::size_t kHashSize = 32768;
    static constexpr std::size_t kGood = 8;   // a match this long: the search for a better one is cut to a quarter
    static constexpr std::size_t kLazy = 16;  // this long: no search for a better one
    static constexpr std::size_t kNice = 128; // this long: taken at once
    static constexpr unsigned kChain = 128;
    static constexpr std::size_t kTooFar = 4096; // a match of 3 further back costs more than its literals

    struct Token {
        u16 distance; // 0: a literal
        u16 value;    // the literal, or the length
    };

    Deflater(const u8* data, std::size_t n, std::vector<u8>& out)
        : data_(data), n_(n), out_(out), bits_(out), head_(kHashSize), prev_(kWindow) {
        tokens_.reserve(kBlockTokens);
        for (std::size_t c = 0; c < kLenBase.size(); ++c) {
            for (std::size_t l = kLenBase[c]; l <= kMaxMatch; ++l) length_code_[l] = static_cast<u8>(c);
        }
        fixed_literals_.lengths = fixed_lengths();
        fixed_literals_.assign_bits();
        fixed_distances_.lengths.fill(5);
        fixed_distances_.assign_bits();
    }

    static unsigned distance_code(std::size_t distance) { // distance >= 1
        std::size_t v = distance - 1;
        if (v < 4) return static_cast<unsigned>(v);
        unsigned log = 1;
        while (v >= 4) {
            v >>= 1;
            ++log;
        }
        return 2 * log + static_cast<unsigned>(v & 1);
    }

    // Notes that the three bytes at `pos` are there, and gives the last place before with the same hash (+ 1; 0: none).
    std::size_t insert(std::size_t pos) {
        const u32 three = (u32{data_[pos]} << 16) | (u32{data_[pos + 1]} << 8) | data_[pos + 2];
        std::size_t& slot = head_[(three * 0x9E3779B1u) >> 17];
        const std::size_t before = slot;
        prev_[pos % kWindow] = before;
        slot = pos + 1;
        return before;
    }

    // The longest match for `pos` longer than `best`, along the chain from `candidate`; 0 when there is none.
    std::size_t longest(std::size_t pos, std::size_t candidate, std::size_t best, std::size_t& distance) const {
        const std::size_t limit = std::min(kMaxMatch, n_ - pos);
        if (best >= limit) return 0;
        const u8* here = data_ + pos;
        std::size_t found = 0;
        // Strictly nearer than the window, so that no chain entry read here has been written over.
        for (unsigned chain = best >= kGood ? kChain / 4 : kChain;
             chain > 0 && candidate != 0 && pos - (candidate - 1) < kWindow; --chain) {
            const std::size_t at = candidate - 1;
            const u8* there = data_ + at;
            if (there[best] == here[best] && there[0] == here[0]) {
                std::size_t len = 0;
                while (len < limit && there[len] == here[len]) ++len;
                if (len > best) {
                    best = found = len;
                    distance = pos - at;
                    if (len >= kNice || len == limit) break;
                }
            }
            candidate = prev_[at % kWindow];
        }
        return found;
    }

    void token(std::size_t distance, std::size_t value, std::size_t bytes) {
        tokens_.push_back({static_cast<u16>(distance), static_cast<u16>(value)});
        if (distance == 0) {
            ++literal_freq_[value];
        } else {
            ++literal_freq_[257u + length_code_[value]];
            ++distance_freq_[distance_code(distance)];
        }
        done_ += bytes;
        if (tokens_.size() == kBlockTokens && done_ < n_) end_block(false);
    }

    void run() {
        std::size_t pos = 0;
        bool waiting = false; // the byte before pos is not written yet: a match there may give way to a longer one here
        std::size_t waiting_len = 0;
        std::size_t waiting_distance = 0;
        while (pos < n_) {
            std::size_t len = 0;
            std::size_t distance = 0;
            if (n_ - pos >= kMinMatch) {
                const std::size_t candidate = insert(pos);
                if (waiting_len < kLazy) {
                    len = longest(pos, candidate, std::max(waiting_len, kMinMatch - 1), distance);
                    if (len == kMinMatch && distance > kTooFar) len = 0;
                }
            }
            if (waiting && waiting_len >= kMinMatch && len == 0) {
                const std::size_t end = pos - 1 + waiting_len;
                token(waiting_distance, waiting_len, waiting_len);
                for (++pos; pos < end; ++pos) {
                    if (n_ - pos >= kMinMatch) insert(pos);
                }
                waiting = false;
                waiting_len = 0;
                continue;
            }
            if (waiting) token(0, data_[pos - 1], 1);
            waiting = true;
            waiting_len = len;
            waiting_distance = distance;
            ++pos;
        }
        if (waiting) token(0, data_[n_ - 1], 1);
        end_block(true);
    }

    template <std::size_t L, std::size_t D>
    void write_tokens(const Codes<L>& literals, const Codes<D>& distances) {
        for (const Token& t : tokens_) {
            if (t.distance == 0) {
                bits_.put(literals.bits[t.value], literals.lengths[t.value]);
                continue;
            }
            const std::size_t l = length_code_[t.value];
            bits_.put(literals.bits[257 + l], literals.lengths[257 + l]);
            bits_.put(static_cast<u32>(t.value - kLenBase[l]), kLenExtra[l]);
            const std::size_t d = distance_code(t.distance);
            bits_.put(distances.bits[d], distances.lengths[d]);
            bits_.put(static_cast<u32>(t.distance - kDistBase[d]), kDistExtra[d]);
        }
        bits_.put(literals.bits[kEndOfBlock], literals.lengths[kEndOfBlock]);
    }

    template <std::size_t L, std::size_t D>
    u64 cost(const Codes<L>& literals, const Codes<D>& distances) const { // in bits, but for the extra ones
        u64 sum = 0;
        for (std::size_t s = 0; s < literal_freq_.size(); ++s) sum += u64{literal_freq_[s]} * literals.lengths[s];
        for (std::size_t s = 0; s < distance_freq_.size(); ++s) sum += u64{distance_freq_[s]} * distances.lengths[s];
        return sum;
    }

    void end_block(bool last) {
        literal_freq_[kEndOfBlock] = 1;
        Codes<286> literals;
        Codes<30> distances;
        literals.build(literal_freq_, kMaxBits);
        distances.build(distance_freq_, kMaxBits);

        // The two codes' lengths, run-length coded (RFC 1951, 3.2.7).
        std::size_t hlit = literals.lengths.size();
        while (hlit > 257 && literals.lengths[hlit - 1] == 0) --hlit;
        std::size_t hdist = distances.lengths.size();
        while (hdist > 1 && distances.lengths[hdist - 1] == 0) --hdist;
        std::vector<u8> lengths(literals.lengths.begin(), literals.lengths.begin() + static_cast<std::ptrdiff_t>(hlit));
        lengths.insert(lengths.end(), distances.lengths.begin(), distances.lengths.begin() + static_cast<std::ptrdiff_t>(hdist));
        struct Run {
            u8 symbol, extra, extra_bits;
        };
        std::vector<Run> runs;
        std::array<u32, 19> run_freq{};
        const auto add = [&](std::size_t symbol, std::size_t extra, unsigned extra_bits) {
            runs.push_back({static_cast<u8>(symbol), static_cast<u8>(extra), static_cast<u8>(extra_bits)});
            ++run_freq[symbol];
        };
        for (std::size_t i = 0; i < lengths.size();) {
            const u8 value = lengths[i];
            std::size_t same = 1;
            while (i + same < lengths.size() && lengths[i + same] == value) ++same;
            i += same;
            if (value != 0) {
                add(value, 0, 0);
                --same;
            }
            while (same >= 3) {
                const std::size_t most = value != 0 ? 6 : same >= 11 ? 138 : 10;
                const std::size_t n = std::min(same, most);
                if (value != 0) {
                    add(16, n - 3, 2);
                } else if (n >= 11) {
                    add(18, n - 11, 7);
                } else {
                    add(17, n - 3, 3);
                }
                same -= n;
            }
            for (; same > 0; --same) add(value, 0, 0);
        }
        Codes<19> run_codes;
        run_codes.build(run_freq, 7);
        std::size_t hclen = kCodeLengthOrder.size();
        while (hclen > 4 && run_codes.lengths[kCodeLengthOrder[hclen - 1]] == 0) --hclen;

        u64 extra = 0;
        for (std::size_t c = 0; c < kLenExtra.size(); ++c) extra += u64{literal_freq_[257 + c]} * kLenExtra[c];
        for (std::size_t c = 0; c < kDistExtra.size(); ++c) extra += u64{distance_freq_[c]} * kDistExtra[c];
        u64 dynamic = 14 + 3 * u64{hclen} + extra + cost(literals, distances);
        for (const Run& r : runs) dynamic += u64{run_codes.lengths[r.symbol]} + r.extra_bits;
        const u64 fixed = extra + cost(fixed_literals_, fixed_distances_);
        const std::size_t bytes = done_ - block_start_;
        const u64 stored = (u64{bytes} + 5 * (bytes / 65535 + 1)) * 8;

        if (stored < dynamic && stored < fixed) {
            for (std::size_t at = block_start_; at < done_;) {
                const std::size_t n = std::min<std::size_t>(done_ - at, 65535);
                bits_.put(last && at + n == done_ ? 1u : 0u, 3);
                bits_.to_byte();
                bits_.put(static_cast<u32>(n), 16);
                bits_.put(static_cast<u32>(n ^ 0xffff), 16);
                out_.insert(out_.end(), data_ + at, data_ + at + n);
                at += n;
            }
        } else if (fixed <= dynamic) {
            bits_.put((last ? 1u : 0u) | (1u << 1), 3);
            write_tokens(fixed_literals_, fixed_distances_);
        } else {
            bits_.put((last ? 1u : 0u) | (2u << 1), 3);
            bits_.put(static_cast<u32>(hlit - 257), 5);
            bits_.put(static_cast<u32>(hdist - 1), 5);
            bits_.put(static_cast<u32>(hclen - 4), 4);
            for (std::size_t i = 0; i < hclen; ++i) bits_.put(run_codes.lengths[kCodeLengthOrder[i]], 3);
            for (const Run& r : runs) {
                bits_.put(run_codes.bits[r.symbol], run_codes.lengths[r.symbol]);
                bits_.put(r.extra, r.extra_bits);
            }
            write_tokens(literals, distances);
        }
        if (last) bits_.to_byte();
        tokens_.clear();
        literal_freq_.fill(0);
        distance_freq_.fill(0);
        block_start_ = done_;
    }

    const u8* data_;
    std::size_t n_;
    std::vector<u8>& out_;
    BitWriter bits_;
    std::vector<std::size_t> head_; // by hash: the last place with it, + 1
    std::vector<std::size_t> prev_; // by place, modulo the window: the place before it with the same hash, + 1
    std::vector<Token> tokens_;
    std::array<u32, 286> literal_freq_{};
    std::array<u32, 30> distance_freq_{};
    std::array<u8, kMaxMatch + 1> length_code_{};
    Codes<288> fixed_literals_;
    Codes<30> fixed_distances_;
    std::size_t done_ = 0; // bytes the tokens so far stand for
    std::size_t block_start_ = 0;
};

constexpr std::array<u32, 256> make_crc_table() {
    std::array<u32, 256> t{};
    for (u32 n = 0; n < 256; ++n) {
        u32 c = n;
        for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xedb88320u ^ (c >> 1) : c >> 1;
        t[n] = c;
    }
    return t;
}
constexpr std::array<u32, 256> kCrcTable = make_crc_table();

void put_be32(std::vector<u8>& out, u32 v) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<u8>(v >> shift));
}

void put_chunk(std::vector<u8>& out, const char* type, const u8* body, std::size_t size) {
    put_be32(out, static_cast<u32>(size));
    const std::size_t from = out.size();
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(type[i]));
    if (size > 0) out.insert(out.end(), body, body + size);
    u32 crc = 0xffffffffu;
    for (std::size_t i = from; i < out.size(); ++i) crc = kCrcTable[(crc ^ out[i]) & 0xff] ^ (crc >> 8);
    put_be32(out, ~crc);
}

// `row` with filter `f` at `out`; the sum of its bytes taken as signed, without their signs.
u64 filter_row(int f, const u8* row, const u8* up, std::size_t stride, std::size_t bpp, u8* out) {
    const auto each = [&](auto predict) {
        for (std::size_t x = 0; x < bpp; ++x) out[x] = static_cast<u8>(row[x] - predict(0, up[x], 0));
        for (std::size_t x = bpp; x < stride; ++x) out[x] = static_cast<u8>(row[x] - predict(row[x - bpp], up[x], up[x - bpp]));
    };
    switch (f) {
    case 0: each([](int, int, int) { return 0; }); break;
    case 1: each([](int a, int, int) { return a; }); break;
    case 2: each([](int, int b, int) { return b; }); break;
    case 3: each([](int a, int b, int) { return (a + b) >> 1; }); break;
    default: each([](int a, int b, int c) { return paeth(a, b, c); }); break;
    }
    u64 sum = 0;
    for (std::size_t x = 0; x < stride; ++x) sum += out[x] < 128 ? out[x] : 256u - out[x];
    return sum;
}

} // namespace

Status decode_png(const std::uint8_t* data, std::size_t size, Rgba& out, std::uint64_t max_pixels) {
    try {
        return decode(data, size, out, max_pixels);
    } catch (const std::bad_alloc&) {
        return Status::failed("no memory for its pixels");
    } catch (const std::length_error&) {
        return Status::failed("no memory for its pixels");
    }
}

Rgba scale_down(const Rgba& image, std::uint32_t width, std::uint32_t height) {
    Rgba out;
    if (!well_formed(image) || width == 0 || height == 0) return out;
    out.width = width;
    out.height = height;
    out.data.resize(std::size_t{width} * height * 4);
    const double sx = static_cast<double>(image.width) / width;
    const double sy = static_cast<double>(image.height) / height;

    // The source columns each output column covers, and how much of each: the same for every row.
    struct Span {
        std::size_t first, count, weights;
    };
    std::vector<Span> spans(width);
    std::vector<double> weights;
    weights.reserve(std::size_t{image.width} + 2 * std::size_t{width});
    for (u32 ox = 0; ox < width; ++ox) {
        const double left = ox * sx;
        const double right = left + sx;
        const std::size_t end = std::min<std::size_t>(image.width, static_cast<std::size_t>(std::ceil(right)));
        Span span{0, 0, weights.size()};
        for (std::size_t x = static_cast<std::size_t>(left); x < end; ++x) {
            const double at = static_cast<double>(x);
            const double w = std::min(right, at + 1) - std::max(left, at);
            if (w <= 0) continue;
            if (span.count++ == 0) span.first = x;
            weights.push_back(w);
        }
        spans[ox] = span;
    }

    struct Sum {
        double r, g, b, a, weight;
    };
    std::vector<Sum> sums(width);
    const auto byte = [](double v) { return static_cast<u8>(std::min(255L, std::lround(v))); };
    for (u32 oy = 0; oy < height; ++oy) {
        std::fill(sums.begin(), sums.end(), Sum{0, 0, 0, 0, 0});
        const double top = oy * sy;
        const double bottom = top + sy;
        const std::size_t end = std::min<std::size_t>(image.height, static_cast<std::size_t>(std::ceil(bottom)));
        for (std::size_t y = static_cast<std::size_t>(top); y < end; ++y) {
            const double at = static_cast<double>(y);
            const double wy = std::min(bottom, at + 1) - std::max(top, at);
            if (wy <= 0) continue;
            const u8* row = image.data.data() + y * image.width * 4;
            for (u32 ox = 0; ox < width; ++ox) {
                const Span& span = spans[ox];
                const u8* p = row + span.first * 4;
                const double* wx = weights.data() + span.weights;
                Sum s = sums[ox];
                for (std::size_t i = 0; i < span.count; ++i, p += 4) {
                    const double w = wy * wx[i];
                    const double a = p[3] * w;
                    s.r += p[0] * a;
                    s.g += p[1] * a;
                    s.b += p[2] * a;
                    s.a += a;
                    s.weight += w;
                }
                sums[ox] = s;
            }
        }
        u8* o = out.data.data() + std::size_t{oy} * width * 4;
        for (u32 ox = 0; ox < width; ++ox, o += 4) {
            const Sum& s = sums[ox];
            if (s.a <= 0) continue; // clear: all four stay 0
            o[0] = byte(s.r / s.a);
            o[1] = byte(s.g / s.a);
            o[2] = byte(s.b / s.a);
            o[3] = byte(s.a / s.weight);
        }
    }
    return out;
}

std::vector<std::uint8_t> encode_png(const Rgba& image) {
    std::vector<u8> out;
    constexpr u32 kMaxSide = 0x7fffffff;
    if (!well_formed(image) || image.width > kMaxSide || image.height > kMaxSide) return out;
    bool opaque = true;
    for (std::size_t i = 3; i < image.data.size() && opaque; i += 4) opaque = image.data[i] == 255;
    const std::size_t bpp = opaque ? 3 : 4;
    const std::size_t stride = image.width * bpp;

    // Each row's filter is the one whose bytes sum least (the standard's own heuristic).
    std::vector<u8> filtered;
    filtered.reserve(image.height * (stride + 1));
    std::vector<u8> up(stride);
    std::vector<u8> row(stride);
    std::vector<u8> trial(stride);
    std::vector<u8> best(stride);
    const u8* p = image.data.data();
    for (u32 y = 0; y < image.height; ++y) {
        for (std::size_t o = 0; o < stride; o += bpp, p += 4) std::memcpy(row.data() + o, p, bpp);
        int best_filter = 0;
        u64 best_sum = std::numeric_limits<u64>::max();
        for (int f = 0; f < 5; ++f) {
            const u64 sum = filter_row(f, row.data(), up.data(), stride, bpp, trial.data());
            if (sum < best_sum) {
                best_sum = sum;
                best_filter = f;
                best.swap(trial);
            }
        }
        filtered.push_back(static_cast<u8>(best_filter));
        filtered.insert(filtered.end(), best.begin(), best.end());
        up.swap(row);
    }
    std::vector<u8> pixels;
    Deflater::zlib(filtered.data(), filtered.size(), pixels);

    out.insert(out.end(), kSignature.begin(), kSignature.end());
    std::vector<u8> header;
    put_be32(header, image.width);
    put_be32(header, image.height);
    for (const int v : {8, opaque ? 2 : 6, 0, 0, 0}) header.push_back(static_cast<u8>(v));
    put_chunk(out, "IHDR", header.data(), header.size());
    constexpr std::size_t kIdat = std::size_t{1} << 20; // a chunk's length has 31 bits: the pixels go in pieces
    for (std::size_t at = 0; at < pixels.size(); at += kIdat) {
        put_chunk(out, "IDAT", pixels.data() + at, std::min(kIdat, pixels.size() - at));
    }
    put_chunk(out, "IEND", nullptr, 0);
    return out;
}

} // namespace nexus::app::drivers
