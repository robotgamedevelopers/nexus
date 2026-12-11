#include "codec.h"

#include <cstring>

namespace nexus::app::store {

namespace {

struct CrcTable {
    std::uint32_t entry[256]{};
    constexpr CrcTable() {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) != 0 ? ((c >> 1) ^ 0x82F63B78u) : (c >> 1);
            }
            entry[i] = c;
        }
    }
};

constexpr CrcTable kCrcTable{};

} // namespace

std::uint32_t crc32c(ByteSpan data, std::uint32_t init) {
    std::uint32_t c = ~init;
    for (std::uint8_t b : data) {
        c = (c >> 8) ^ kCrcTable.entry[(c ^ b) & 0xFFu];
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
    return static_cast<std::uint16_t>(static_cast<unsigned>(p[0]) | (static_cast<unsigned>(p[1]) << 8));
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

} // namespace nexus::app::store
