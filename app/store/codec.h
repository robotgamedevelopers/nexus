#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::store {

using Bytes = std::vector<std::uint8_t>;

// Non-owning read-only byte view (C++17-portable equivalent of std::span<const uint8_t>).
class ByteSpan {
public:
    ByteSpan() = default;
    ByteSpan(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    ByteSpan(const Bytes& v) : data_(v.data()), size_(v.size()) {}
    template <std::size_t N>
    ByteSpan(const std::uint8_t (&arr)[N]) : data_(arr), size_(N) {}
    template <std::size_t N>
    ByteSpan(const std::array<std::uint8_t, N>& arr) : data_(arr.data()), size_(N) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    const std::uint8_t* begin() const { return data_; }
    const std::uint8_t* end() const { return data_ + size_; }
    std::uint8_t operator[](std::size_t i) const { return data_[i]; }
    ByteSpan subspan(std::size_t off, std::size_t len) const {
        return off <= size_ ? ByteSpan(data_ + off, (len < size_ - off) ? len : (size_ - off)) : ByteSpan();
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

// Hardware-independent Castagnoli CRC-32C (polynomial 0x82F63B78).
std::uint32_t crc32c(ByteSpan data, std::uint32_t init = 0);

void put_u16(std::uint8_t* p, std::uint16_t v);
void put_u32(std::uint8_t* p, std::uint32_t v);
void put_u64(std::uint8_t* p, std::uint64_t v);
std::uint16_t get_u16(const std::uint8_t* p);
std::uint32_t get_u32(const std::uint8_t* p);
std::uint64_t get_u64(const std::uint8_t* p);

// Little-endian binary writer for framed journal batches, snapshots, and additive records.
class Writer {
public:
    void u8(std::uint8_t v) { out_.push_back(v); }
    void u16(std::uint16_t v);
    void u32(std::uint32_t v);
    void u64(std::uint64_t v);
    void bytes(ByteSpan v);
    void str(std::string_view v);
    void raw(ByteSpan v) { out_.insert(out_.end(), v.begin(), v.end()); }

    const Bytes& out() const { return out_; }
    Bytes& out() { return out_; }
    Bytes take() { return std::move(out_); }

private:
    Bytes out_;
};

// Bounds-checked little-endian binary reader. Past-end reads latch ok() = false.
class Reader {
public:
    explicit Reader(ByteSpan in) : in_(in) {}

    std::uint8_t u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::uint64_t u64();
    Bytes bytes();
    std::string str();
    // As bytes() and str(), but a length past `max` is refused (latches ok() = false) before anything is taken.
    Bytes bytes_at_most(std::size_t max);
    std::string str_at_most(std::size_t max);
    ByteSpan span_bytes();

    bool ok() const { return ok_; }
    bool done() const { return pos_ == in_.size(); }
    std::size_t remaining() const { return in_.size() - pos_; }

private:
    bool take(std::size_t n);

    ByteSpan in_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

} // namespace nexus::app::store
