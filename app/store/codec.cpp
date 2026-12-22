#include "codec.h"

#include <cstring>

namespace nexus::app::store {

namespace {

// Slicing-by-8 tables: t[0] is the byte-at-a-time table; t[k][i] is the CRC of byte i followed by k zero bytes. Eight
// bytes are folded per step, three to four times the byte loop's speed (a multi-GiB snapshot is summed twice on
// writing and twice on opening, journal.h).
struct CrcTables {
    std::uint32_t t[8][256]{};
    constexpr CrcTables() {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) != 0 ? ((c >> 1) ^ 0x82F63B78u) : (c >> 1);
            }
            t[0][i] = c;
        }
        for (std::uint32_t i = 0; i < 256; ++i) {
            for (int k = 1; k < 8; ++k) {
                t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 0xFFu];
            }
        }
    }
};

constexpr CrcTables kCrc{};

} // namespace

std::uint32_t crc32c(ByteSpan data, std::uint32_t init) {
    std::uint32_t c = ~init;
    const std::uint8_t* p = data.data();
    std::size_t n = data.size();
    while (n >= 8) {
        const std::uint32_t lo = c ^ (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                                      (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24));
        const std::uint32_t hi = static_cast<std::uint32_t>(p[4]) | (static_cast<std::uint32_t>(p[5]) << 8) |
                                 (static_cast<std::uint32_t>(p[6]) << 16) | (static_cast<std::uint32_t>(p[7]) << 24);
        c = kCrc.t[7][lo & 0xFFu] ^ kCrc.t[6][(lo >> 8) & 0xFFu] ^ kCrc.t[5][(lo >> 16) & 0xFFu] ^ kCrc.t[4][lo >> 24] ^
            kCrc.t[3][hi & 0xFFu] ^ kCrc.t[2][(hi >> 8) & 0xFFu] ^ kCrc.t[1][(hi >> 16) & 0xFFu] ^ kCrc.t[0][hi >> 24];
        p += 8;
        n -= 8;
    }
    for (; n != 0; --n, ++p) {
        c = (c >> 8) ^ kCrc.t[0][(c ^ *p) & 0xFFu];
    }
    return ~c;
}

void put_u16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void put_u32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

void put_u64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

std::uint16_t get_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t get_u32(const std::uint8_t* p) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<std::uint32_t>(p[i]) << (i * 8);
    }
    return v;
}

std::uint64_t get_u64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(p[i]) << (i * 8);
    }
    return v;
}

void Writer::u16(std::uint16_t v) {
    std::uint8_t buf[2];
    put_u16(buf, v);
    raw(buf);
}

void Writer::u32(std::uint32_t v) {
    std::uint8_t buf[4];
    put_u32(buf, v);
    raw(buf);
}

void Writer::u64(std::uint64_t v) {
    std::uint8_t buf[8];
    put_u64(buf, v);
    raw(buf);
}

void Writer::bytes(ByteSpan v) {
    u32(static_cast<std::uint32_t>(v.size()));
    raw(v);
}

void Writer::str(std::string_view v) {
    bytes(ByteSpan(reinterpret_cast<const std::uint8_t*>(v.data()), v.size()));
}

bool Reader::take(std::size_t n) {
    if (!ok_ || n > in_.size() - pos_) {
        ok_ = false;
        return false;
    }
    pos_ += n;
    return true;
}

std::uint8_t Reader::u8() {
    const std::size_t at = pos_;
    return take(1) ? in_[at] : 0;
}

std::uint16_t Reader::u16() {
    const std::size_t at = pos_;
    return take(2) ? get_u16(in_.data() + at) : 0;
}

std::uint32_t Reader::u32() {
    const std::size_t at = pos_;
    return take(4) ? get_u32(in_.data() + at) : 0;
}

std::uint64_t Reader::u64() {
    const std::size_t at = pos_;
    return take(8) ? get_u64(in_.data() + at) : 0;
}

ByteSpan Reader::span_bytes() {
    const std::uint32_t n = u32();
    const std::size_t at = pos_;
    if (!take(n)) {
        return {};
    }
    return in_.subspan(at, n);
}

Bytes Reader::bytes() {
    auto s = span_bytes();
    return Bytes(s.begin(), s.end());
}

std::string Reader::str() {
    auto s = span_bytes();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

Bytes Reader::bytes_at_most(std::size_t max) {
    const std::size_t at = pos_;
    const std::uint32_t n = u32();
    if (ok_ && n > max) {
        pos_ = at;
        ok_ = false;
        return {};
    }
    if (!take(n)) return {};
    return Bytes(in_.data() + pos_ - n, in_.data() + pos_);
}

std::string Reader::str_at_most(std::size_t max) {
    const Bytes b = bytes_at_most(max);
    return std::string(b.begin(), b.end());
}

} // namespace nexus::app::store
