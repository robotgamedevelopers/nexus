#pragma once

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <vector>

#define FUZZ_CHECK(cond)                                                                         \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "FUZZ_CHECK failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            std::abort();                                                                        \
        }                                                                                        \
    } while (0)

namespace nexus::core::fuzz {

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size) noexcept : data_(data), size_(size) {}

    bool empty() const noexcept { return pos_ >= size_; }
    std::size_t remaining() const noexcept { return pos_ < size_ ? size_ - pos_ : 0; }

    std::uint8_t u8(std::uint8_t def = 0) noexcept {
        if (pos_ >= size_) return def;
        return data_[pos_++];
    }

    std::uint16_t u16(std::uint16_t def = 0) noexcept {
        if (remaining() < 2) return def;
        std::uint16_t v = static_cast<std::uint16_t>(
            static_cast<std::uint32_t>(data_[pos_]) | (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8u));
        pos_ += 2;
        return v;
    }

    std::uint32_t u32(std::uint32_t def = 0) noexcept {
        if (remaining() < 4) return def;
        std::uint32_t v = static_cast<std::uint32_t>(data_[pos_]) |
                          (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8) |
                          (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16) |
                          (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return v;
    }

    std::uint64_t u64(std::uint64_t def = 0) noexcept {
        if (remaining() < 8) return def;
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(data_[pos_ + i]) << (i * 8u);
        pos_ += 8;
        return v;
    }

    std::vector<std::uint8_t> take_bytes(std::size_t max_len) {
        std::size_t n = remaining();
        if (n > max_len) n = max_len;
        std::vector<std::uint8_t> out(data_ + pos_, data_ + pos_ + n);
        pos_ += n;
        return out;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

inline const std::uint32_t* crc32c_table() noexcept {
    static const struct Table {
        std::uint32_t t[256]{};
        constexpr Table() {
            for (std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t c = i;
                for (int k = 0; k < 8; ++k) {
                    c = (c & 1u) ? ((c >> 1) ^ 0x82F63B78u) : (c >> 1);
                }
                t[i] = c;
            }
        }
    } tbl;
    return tbl.t;
}

inline std::uint32_t crc32c(const std::uint8_t* data, std::size_t bytes) noexcept {
    const std::uint32_t* t = crc32c_table();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < bytes; ++i) {
        crc = (crc >> 8) ^ t[(crc ^ data[i]) & 0xFFu];
    }
    return ~crc;
}

inline void put_le32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

inline void put_u16_be(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<std::uint8_t>(v & 0xFFu);
}

inline void put_u64_be(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<std::uint8_t>(v & 0xFFu);
        v >>= 8;
    }
}

// Rewrites a copy of `data[0..size)` into a form-1 schema wire buffer with a valid Castagnoli CRC-32C trailer
// so LibFuzzer penetrates past `schema_integrity_holds` into deep table decoding.
inline std::vector<std::uint8_t> make_crc_patched_table(const std::uint8_t* data, std::size_t size) {
    if (size < 5) return {};
    std::vector<std::uint8_t> out(data, data + size);
    out[0] = 1;  // kTableWireForm
    const std::uint32_t c = crc32c(out.data(), out.size() - 4);
    put_le32(out.data() + out.size() - 4, c);
    return out;
}

}  // namespace nexus::core::fuzz
