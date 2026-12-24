#include "png_scale.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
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

u32 adler32(const u8* p, std::size_t n, u32 sum = 1) { // `sum`: that of the bytes before
    u32 a = sum & 0xffff;
    u32 b = sum >> 16;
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

// The bodies of a file's IDAT chunks one after another, up to `end`, which the scan of the chunks has checked. Read
// where they are: a file of thousands of chunks costs no memory.
struct IdatWalk {
    const u8* file = nullptr;
    std::size_t at = 0;
    std::size_t end = 0;

    bool next(const u8*& p, const u8*& stop) { // the next one that is not empty
        while (end - at >= 12) {
            const std::size_t length = read_be32(file + at);
            if (length > end - at - 12) break;
            const u8* chunk = file + at;
            at += 12 + length;
            if (length == 0 || std::memcmp(chunk + 4, "IDAT", 4) != 0) continue;
            p = chunk + 8;
            stop = p + length;
            return true;
        }
        at = end;
        return false;
    }
};

// Bits, the lowest of each byte first. `count` bits of `buf` are real; a caller checks it before it uses any, so the
// end of the input is an error and never a read past it. (Above them `buf` may hold more of the next byte, which the
// next refill puts there again.)
struct BitReader {
    IdatWalk idat;
    const u8* p = nullptr;
    const u8* end = nullptr;
    u64 buf = 0;
    unsigned count = 0;

    void refill() { // to at least 56 bits, or all there are
        if (count >= 56) return;
        if (end - p >= 8) {
            u64 v = 0;
            for (unsigned i = 0; i < 8; ++i) v |= u64{p[i]} << (8 * i);
            buf |= v << count;
            const unsigned bytes = (63 - count) >> 3;
            p += bytes;
            count += bytes * 8;
        } else {
            while (count <= 56 && (p != end || idat.next(p, end))) {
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
    void to_byte() { drop(count & 7); }
    bool copy(u8* out, std::size_t n) { // whole bytes, after to_byte
        for (; n > 0 && count >= 8; --n) {
            *out++ = static_cast<u8>(buf);
            drop(8);
        }
        if (n == 0) return true;
        buf = 0;
        while (n > 0) {
            if (p == end && !idat.next(p, end)) return false;
            const std::size_t part = std::min(n, static_cast<std::size_t>(end - p));
            std::memcpy(out, p, part);
            p += part;
            out += part;
            n -= part;
        }
        return true;
    }
};

class Decoder {
public:
    // Takes n (<= 288) code lengths (each <= 15). As zlib does: more codes than fit are refused, fewer too, except a
    // single one-bit code or none at all (whose use is then an error) where `may_be_incomplete`.
    bool build(const u8* lengths, std::size_t n, bool may_be_incomplete) {
        counts_.fill(0);
        for (std::size_t i = 0; i < n; ++i) {
            if (lengths[i] != 0) ++counts_[lengths[i]]; // most are 0, and one counter bumped over and over is slow
        }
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
        std::memset(lengths.data() + n, value, repeat);
        n += repeat;
    }
    if (lengths[kEndOfBlock] == 0) return false;
    return literals.build(lengths.data(), hlit, true) && distances.build(lengths.data() + hlit, hdist, true);
}

struct FixedCodes {
    Decoder literals;
    Decoder distances;
    FixedCodes() {
        const std::array<u8, 288> l = fixed_lengths();
        std::array<u8, 32> d{};
        d.fill(5);
        literals.build(l.data(), l.size(), false);
        distances.build(d.data(), d.size(), false);
    }
};

const FixedCodes& fixed_codes() { // built once
    static const FixedCodes codes;
    return codes;
}

using Stop = std::function<bool()>;

bool asked_to_stop(const Stop& stop) {
    return stop && stop();
}

// A zlib stream (RFC 1950) read a piece at a time, at most `limit` bytes of it, keeping only deflate's window.
class Inflater {
public:
    enum class State {
        Running,
        Whole,   // the stream ended, its checksum right
        Surplus, // `limit` bytes are out and the stream holds more: the rest is not read
        Bad,
        Stopped,
    };

    Inflater(const IdatWalk& idat, u64 limit, const Stop& stop)
        : left_(limit), stop_(stop), buffer_(static_cast<std::size_t>(std::min<u64>(limit, kBuffer))) {
        in_.idat = idat;
        unsigned cmf = 0;
        unsigned flags = 0;
        // Deflate, a window of at most 32 KiB, the header's own check, no preset dictionary.
        if (!in_.take(8, cmf) || !in_.take(8, flags) || (cmf & 15) != 8 || (cmf >> 4) > 7 ||
            (cmf * 256 + flags) % 31 != 0 || (flags & 0x20) != 0) {
            state_ = State::Bad;
        }
    }
    Inflater(const Inflater&) = delete;
    Inflater& operator=(const Inflater&) = delete;

    State state() const { return state_; }

    // The next `n` bytes, to `out` (null: passed over). False when the stream gives fewer; state() says why.
    bool read(u8* out, std::size_t n) {
        while (n > 0) {
            if (state_ == State::Stopped) return false; // what was made before is not wanted
            if (read_ == pos_) {
                if (state_ != State::Running) return false;
                produce();
                continue;
            }
            const std::size_t part = std::min(n, pos_ - read_);
            if (out != nullptr) {
                std::memcpy(out, buffer_.data() + read_, part);
                out += part;
            }
            read_ += part;
            n -= part;
        }
        return true;
    }

    // Once `limit` bytes are read: whether the stream ends there, and well, or holds more.
    State finish() {
        while (state_ == State::Running) produce();
        return state_;
    }

private:
    static constexpr std::size_t kWindow = 32768;
    static constexpr std::size_t kMaxMatch = 258;
    static constexpr std::size_t kBuffer = 4 * kWindow;
    // Blocks that give nothing cost time and no bytes of picture. An encoder that flushes writes one or two after
    // some output; more than that, past a first thousand, is no encoder's.
    static constexpr u64 kEmptyBlocks = 1024;

    enum class Phase { Header, Stored, Codes };

    u64 total() const { return gone_ + pos_; }

    // Makes more bytes: until the buffer is nearly full or the state changes. All made before have been read.
    void produce() {
        if (asked_to_stop(stop_)) {
            state_ = State::Stopped;
            return;
        }
        if (pos_ > kWindow) {
            const std::size_t old = pos_ - kWindow;
            std::memmove(buffer_.data(), buffer_.data() + old, kWindow);
            gone_ += old;
            pos_ = read_ = kWindow;
        }
        const std::size_t from = pos_;
        cap_ = left_ > kBuffer ? kBuffer * 2 : pos_ + static_cast<std::size_t>(left_);
        while (state_ == State::Running && pos_ + kMaxMatch <= kBuffer) {
            switch (phase_) {
            case Phase::Header:
                if (last_ != 0) {
                    sum(from);
                    state_ = trailer() ? State::Whole : State::Bad;
                    return;
                }
                if (asked_to_stop(stop_)) {
                    state_ = State::Stopped;
                } else if (!header()) {
                    state_ = State::Bad;
                }
                block_start_ = total();
                break;
            case Phase::Stored: stored(); break;
            case Phase::Codes: codes(); break;
            }
        }
        sum(from);
    }

    void sum(std::size_t from) {
        adler_ = adler32(buffer_.data() + from, pos_ - from, adler_);
        left_ -= pos_ - from;
    }

    bool trailer() {
        in_.to_byte();
        u32 want = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned v = 0;
            if (!in_.take(8, v)) return false;
            want = (want << 8) | v;
        }
        return want == adler_;
    }

    bool header() {
        unsigned type = 0;
        if (!in_.take(1, last_) || !in_.take(2, type)) return false;
        if (type == 0) {
            in_.to_byte();
            unsigned len = 0;
            unsigned inverse = 0;
            if (!in_.take(16, len) || !in_.take(16, inverse) || (len ^ inverse) != 0xffff) return false;
            stored_left_ = len;
            phase_ = Phase::Stored;
            return true;
        }
        phase_ = Phase::Codes;
        if (type == 1) {
            literals_ = &fixed_codes().literals;
            distances_ = &fixed_codes().distances;
            return true;
        }
        literals_ = &own_literals_;
        distances_ = &own_distances_;
        return type == 2 && read_dynamic_codes(in_, own_literals_, own_distances_);
    }

    void end_block() {
        phase_ = Phase::Header;
        if (total() == block_start_ && ++empty_ > kEmptyBlocks + 2 * total()) state_ = State::Bad;
    }

    void stored() {
        const std::size_t n = std::min({stored_left_, kBuffer - pos_, cap_ - pos_});
        if (!in_.copy(buffer_.data() + pos_, n)) {
            state_ = State::Bad;
            return;
        }
        pos_ += n;
        stored_left_ -= n;
        if (stored_left_ == 0) {
            end_block();
        } else if (pos_ == cap_) {
            state_ = State::Surplus;
        }
    }

    void codes() {
        // Copies, which the bytes written cannot alias.
        BitReader in = in_;
        std::size_t pos = pos_;
        const State state = codes(in, *literals_, *distances_, buffer_.data(), pos);
        in_ = in;
        pos_ = pos;
        state_ = state;
        if (state == State::Whole) {
            state_ = State::Running;
            end_block();
        }
    }

    // Whole: the block's end. Running: the buffer is nearly full.
    State codes(BitReader& in, const Decoder& literals, const Decoder& distances, u8* out, std::size_t& pos) const {
        const std::size_t cap = cap_;
        while (pos + kMaxMatch <= kBuffer) {
            if (in.count < 48) in.refill(); // one length and distance with their extra bits: 15 + 5 + 15 + 13
            const int symbol = literals.decode(in);
            if (symbol < 0) return State::Bad;
            if (symbol < 256) {
                if (pos == cap) return State::Surplus;
                out[pos++] = static_cast<u8>(symbol);
                continue;
            }
            if (symbol == static_cast<int>(kEndOfBlock)) return State::Whole;
            const std::size_t l = static_cast<std::size_t>(symbol) - 257;
            if (l >= kLenBase.size()) return State::Bad;
            unsigned extra = 0;
            if (!in.take(kLenExtra[l], extra)) return State::Bad;
            std::size_t len = std::size_t{kLenBase[l]} + extra;
            const int d = distances.decode(in);
            if (d < 0 || static_cast<std::size_t>(d) >= kDistBase.size()) return State::Bad;
            if (!in.take(kDistExtra[static_cast<std::size_t>(d)], extra)) return State::Bad;
            const std::size_t dist = std::size_t{kDistBase[static_cast<std::size_t>(d)]} + extra;
            if (dist > pos) return State::Bad; // the buffer holds the whole window, or all there has been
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
            if (surplus) return State::Surplus;
        }
        return State::Running;
    }

    State state_ = State::Running;
    Phase phase_ = Phase::Header;
    BitReader in_;
    u64 left_;             // of `limit`, before this piece
    std::size_t cap_ = 0;  // where in the buffer `limit` is, or further than this piece goes
    const Stop& stop_;
    std::vector<u8> buffer_; // kBuffer long, or `limit` where that is less: nothing is written past `limit`
    std::size_t pos_ = 0;  // made up to here,
    std::size_t read_ = 0; // and read up to here
    u64 gone_ = 0;         // bytes made that are no longer in the buffer
    u32 adler_ = 1;
    unsigned last_ = 0;
    std::size_t stored_left_ = 0;
    u64 block_start_ = 0;
    u64 empty_ = 0;
    const Decoder* literals_ = nullptr;
    const Decoder* distances_ = nullptr;
    Decoder own_literals_;
    Decoder own_distances_;
};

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

// What the chunks say, checked.
struct Layout {
    Header header;
    Pixels convert;
    IdatWalk idat;
    unsigned bits = 0; // a pixel
    const Pass* passes = nullptr;
    std::size_t pass_count = 0;

    std::size_t stride(u64 pixels) const { return static_cast<std::size_t>((pixels * bits + 7) / 8); }
};

Status read_layout(const u8* data, std::size_t size, u64 max_pixels, Layout& out) {
    if (data == nullptr || size < 8 || std::memcmp(data, kSignature.data(), 8) != 0) return Status::refused("not a PNG");
    Header h;
    bool header = false;
    bool has_palette = false;
    Body palette;
    Body trns;
    u64 idat = 0;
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
            idat += length;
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

    out.header = h;
    out.idat = IdatWalk{data, 8, at};
    out.bits = channels * h.depth;
    out.passes = h.interlace == 1 ? kAdam7.data() : kPlain.data();
    out.pass_count = h.interlace == 1 ? kAdam7.size() : kPlain.size();
    u64 need = 0;
    for (std::size_t i = 0; i < out.pass_count; ++i) {
        const Pass& pass = out.passes[i];
        const u64 pw = steps(h.width, pass.x0, pass.dx);
        if (pw > 0) need += steps(h.height, pass.y0, pass.dy) * (out.stride(pw) + 1);
    }
    if (idat < 2) return Status::refused("its pixels do not inflate");
    if (need / kMaxInflateRatio > idat) return Status::refused("its pixels end early");

    Pixels& convert = out.convert;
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
    return Status::ok();
}

// The picture's rows as RGBA from the top, two raw rows and deflate's window in memory.
//
// Adam7 stores seven smaller pictures one after another, and a row needs up to four of them. Each has an Inflater of
// its own that passes over what comes before it: seven windows in place of the whole picture, and about twice the
// inflating, for the pictures before each are together about as long as the whole.
class Rows {
public:
    Rows(const Layout& layout, const Stop& stop) : layout_(layout), stop_(stop) {
        const Header& h = layout.header;
        u64 at = 0;
        for (std::size_t i = 0; i < layout.pass_count; ++i) {
            const Pass& pass = layout.passes[i];
            const u64 pw = steps(h.width, pass.x0, pass.dx);
            const u64 ph = steps(h.height, pass.y0, pass.dy);
            if (pw == 0 || ph == 0) continue;
            Part& part = parts_[i];
            part.width = static_cast<std::size_t>(pw);
            part.skip = static_cast<std::size_t>(at);
            const std::size_t stride = layout.stride(pw);
            at += ph * (stride + 1);
            part.row.resize(stride);
            part.up.resize(stride);
            part.in.emplace(layout.idat, at, stop);
            last_ = &part;
        }
    }
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;

    // The next row, width * 4 bytes at `out`. Not after the last.
    Status next(u8* out) {
        if (asked_to_stop(stop_)) return Status::refused("stopped");
        for (std::size_t i = 0; i < layout_.pass_count; ++i) {
            const Pass& pass = layout_.passes[i];
            Part& part = parts_[i];
            if (part.width == 0 || y_ < pass.y0 || (y_ - pass.y0) % pass.dy != 0) continue;
            u8 filter = 0;
            if (!part.in->read(nullptr, part.skip) || !part.in->read(&filter, 1) ||
                !part.in->read(part.row.data(), part.row.size())) {
                return why(part.in->state());
            }
            part.skip = 0;
            // Told at the end, for a stream that is itself damaged says so first.
            if (bad_filter_ || !unfilter(filter, part.row.data(), part.up.data(), part.row.size(),
                                         std::max<std::size_t>(1, layout_.bits / 8))) {
                bad_filter_ = true;
                continue;
            }
            layout_.convert.write(part.row.data(), part.width, out + std::size_t{pass.x0} * 4, std::size_t{pass.dx} * 4);
            part.row.swap(part.up);
        }
        ++y_;
        return Status::ok();
    }

    // After the last row: whether all of it was sound.
    Status finish() {
        const Inflater::State end = last_->in->finish();
        if (end == Inflater::State::Bad || end == Inflater::State::Stopped) return why(end);
        if (bad_filter_) return Status::refused("a row filter the standard does not have");
        return Status::ok();
    }

private:
    struct Part {
        std::size_t width = 0;
        std::size_t skip = 0; // bytes of the pictures before it, not passed over yet
        std::vector<u8> row;
        std::vector<u8> up;
        std::optional<Inflater> in;
    };

    static Status why(Inflater::State state) {
        if (state == Inflater::State::Stopped) return Status::refused("stopped");
        return Status::refused(state == Inflater::State::Bad ? "its pixels do not inflate" : "its pixels end early");
    }

    const Layout& layout_;
    const Stop& stop_;
    std::array<Part, 7> parts_;
    Part* last_ = nullptr;
    u32 y_ = 0;
    bool bad_filter_ = false;
};

Status decode(const u8* data, std::size_t size, Rgba& out, u64 max_pixels, const Stop& stop) {
    Layout layout;
    Status s = read_layout(data, size, max_pixels, layout);
    if (!s.is_ok()) return s;
    Rows rows(layout, stop);
    Rgba image;
    image.width = layout.header.width;
    image.height = layout.header.height;
    const std::size_t stride = std::size_t{image.width} * 4;
    image.data.resize(stride * image.height);
    for (u32 y = 0; y < image.height; ++y) {
        s = rows.next(image.data.data() + y * stride);
        if (!s.is_ok()) return s;
    }
    s = rows.finish();
    if (s.is_ok()) out = std::move(image);
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scaling.

// `source` scaled into `out`, whose size is set: v1's scaleDown, in v1's order, so in its very numbers. row(y) gives
// a source row or null, to give up. For a smaller picture the rows are asked for in order, but for one step back
// where a pixel's edge is on a row's and the two sums of it differ in the last bit.
template <class Row>
bool scale_rows(u32 source_width, u32 source_height, Rgba& out, const Row& row) {
    const u32 width = out.width;
    const u32 height = out.height;
    out.data.resize(std::size_t{width} * height * 4);
    const double sx = static_cast<double>(source_width) / width;
    const double sy = static_cast<double>(source_height) / height;

    // The source columns each output column covers, and how much of each: the same for every row.
    struct Span {
        std::size_t first, count, weights;
    };
    std::vector<Span> spans(width);
    std::vector<double> weights;
    weights.reserve(std::size_t{source_width} + 2 * std::size_t{width});
    for (u32 ox = 0; ox < width; ++ox) {
        const double left = ox * sx;
        const double right = left + sx;
        const std::size_t end = std::min<std::size_t>(source_width, static_cast<std::size_t>(std::ceil(right)));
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
        const std::size_t end = std::min<std::size_t>(source_height, static_cast<std::size_t>(std::ceil(bottom)));
        for (std::size_t y = static_cast<std::size_t>(top); y < end; ++y) {
            const double at = static_cast<double>(y);
            const double wy = std::min(bottom, at + 1) - std::max(top, at);
            if (wy <= 0) continue;
            const u8* from = row(y);
            if (from == nullptr) return false;
            for (u32 ox = 0; ox < width; ++ox) {
                const Span& span = spans[ox];
                const u8* p = from + span.first * 4;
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
    return true;
}

// v1's fitted (images.ts): the longer side `side` at most, the ratio kept, no side under one pixel.
u32 fitted(u32 length, u32 longer, u32 side) {
    const double k = std::min(1.0, static_cast<double>(side) / longer);
    return static_cast<u32>(std::max(1LL, std::llround(length * k)));
}

constexpr u32 kMaxScaledSide = 1000000;

Status decode_scaled(const u8* data, std::size_t size, u32 side, Rgba& out, const Stop& stop, u64 max_pixels) {
    Layout layout;
    Status s = read_layout(data, size, max_pixels, layout);
    if (!s.is_ok()) return s;
    const u32 width = layout.header.width;
    const u32 height = layout.header.height;
    const u32 longer = std::max(width, height);
    if (longer > kMaxScaledSide) {
        return Status::refused(std::to_string(width) + " x " + std::to_string(height) + " pixels has a side past the " +
                               std::to_string(kMaxScaledSide) + " scaled here");
    }
    Rgba image;
    image.width = fitted(width, longer, side);
    image.height = fitted(height, longer, side);
    Rows rows(layout, stop);
    std::array<std::vector<u8>, 2> kept; // the last two rows, by y % 2
    for (std::vector<u8>& k : kept) k.resize(std::size_t{width} * 4);
    std::size_t made = 0;
    const auto row = [&](std::size_t y) -> const u8* {
        for (; made <= y; ++made) {
            s = rows.next(kept[made % 2].data());
            if (!s.is_ok()) return nullptr;
        }
        return kept[y % 2].data();
    };
    if (!scale_rows(width, height, image, row) || row(height - 1) == nullptr) return s;
    s = rows.finish();
    if (s.is_ok()) out = std::move(image);
    return s;
}

// `f`'s answer, or that memory ran out.
template <class F>
Status without_throwing(const F& f) {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        return Status::failed("no memory for its pixels");
    } catch (const std::length_error&) {
        return Status::failed("no memory for its pixels");
    }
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
    // Appends `n` bytes of `data` (n > 0) to `out` as a zlib stream. False: stopped.
    static bool zlib(const u8* data, std::size_t n, std::vector<u8>& out, const Stop& stop) {
        out.push_back(0x78);
        out.push_back(0x9c);
        if (!Deflater(data, n, out).run(stop)) return false;
        const u32 sum = adler32(data, n);
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<u8>(sum >> shift));
        return true;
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

    bool run(const Stop& stop) {
        std::size_t pos = 0;
        bool waiting = false; // the byte before pos is not written yet: a match there may give way to a longer one here
        std::size_t waiting_len = 0;
        std::size_t waiting_distance = 0;
        std::size_t ask = 0;
        while (pos < n_) {
            if (pos >= ask) {
                if (asked_to_stop(stop)) return false;
                ask = pos + kWindow;
            }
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
        return true;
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

Status decode_png(const std::uint8_t* data, std::size_t size, Rgba& out, std::uint64_t max_pixels,
                  const std::function<bool()>& stop) {
    return without_throwing([&] { return decode(data, size, out, max_pixels, stop); });
}

Status decode_png_scaled(const std::uint8_t* data, std::size_t size, std::uint32_t side, Rgba& out,
                         const std::function<bool()>& stop, std::uint64_t max_pixels) {
    return without_throwing([&] { return decode_scaled(data, size, side, out, stop, max_pixels); });
}

Rgba scale_down(const Rgba& image, std::uint32_t width, std::uint32_t height) {
    Rgba out;
    if (!well_formed(image) || width == 0 || height == 0) return out;
    out.width = width;
    out.height = height;
    scale_rows(image.width, image.height, out, [&](std::size_t y) { return image.data.data() + y * image.width * 4; });
    return out;
}

std::vector<std::uint8_t> encode_png(const Rgba& image, const std::function<bool()>& stop) {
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
        if (asked_to_stop(stop)) return out;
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
    if (!Deflater::zlib(filtered.data(), filtered.size(), pixels, stop)) return out;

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
