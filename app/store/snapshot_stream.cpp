#include "snapshot_stream.h"

#include <algorithm>
#include <utility>

namespace nexus::app::store {

StreamWriter::StreamWriter(PieceSink sink, std::size_t piece_bytes)
    : sink_(std::move(sink)), piece_bytes_(piece_bytes == 0 ? 1 : piece_bytes) {
    buf_.reserve(piece_bytes_);
    peak_ = buf_.capacity();
}

void StreamWriter::hand(ByteSpan piece) {
    crc_ = crc32c(piece, crc_);
    if (sink_ && err_.is_ok()) err_ = sink_(piece);
}

void StreamWriter::flush() {
    if (buf_.empty()) return;
    hand(ByteSpan(buf_));
    buf_.clear();
}

void StreamWriter::put(const std::uint8_t* p, std::size_t n) {
    written_ += n;
    if (buf_.size() + n > piece_bytes_) flush();
    if (n >= piece_bytes_) {
        // A field as large as a piece goes to the sink as it is, never copied.
        hand(ByteSpan(p, n));
        return;
    }
    buf_.insert(buf_.end(), p, p + n);
    peak_ = std::max(peak_, buf_.capacity());
}

void StreamWriter::u8(std::uint8_t v) { put(&v, 1); }

void StreamWriter::u16(std::uint16_t v) {
    std::uint8_t b[2];
    put_u16(b, v);
    put(b, sizeof b);
}

void StreamWriter::u32(std::uint32_t v) {
    std::uint8_t b[4];
    put_u32(b, v);
    put(b, sizeof b);
}

void StreamWriter::u64(std::uint64_t v) {
    std::uint8_t b[8];
    put_u64(b, v);
    put(b, sizeof b);
}

void StreamWriter::bytes(ByteSpan v) {
    u32(static_cast<std::uint32_t>(v.size()));
    if (!v.empty()) put(v.data(), v.size());
}

void StreamWriter::str(std::string_view v) {
    bytes(ByteSpan(reinterpret_cast<const std::uint8_t*>(v.data()), v.size()));
}

Status StreamWriter::finish() {
    flush();
    return err_;
}

StreamReader::StreamReader(PieceSource source, std::uint64_t total, std::size_t piece_bytes)
    : source_(std::move(source)), total_(total), piece_bytes_(piece_bytes == 0 ? 1 : piece_bytes) {
    buf_.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(piece_bytes_, total_)));
    peak_ = buf_.capacity();
}

bool StreamReader::need(std::size_t n) {
    if (!ok_) return false;
    if (n > total_ - consumed_) {
        ok_ = false;
        return false;
    }
    if (buf_.size() - pos_ >= n) return true;
    if (pos_ > 0) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(pos_));
        pos_ = 0;
    }
    if (buf_.capacity() > 2 * piece_bytes_ && n <= piece_bytes_) {
        // A large field is behind: give its buffer back.
        Bytes fresh;
        fresh.reserve(piece_bytes_);
        fresh.assign(buf_.begin(), buf_.end());
        buf_.swap(fresh);
    }
    while (buf_.size() < n) {
        const std::uint64_t left = total_ - fetched_;
        std::size_t want = std::max(n - buf_.size(), piece_bytes_);
        if (want > left) want = static_cast<std::size_t>(left);
        if (want == 0) {
            ok_ = false;
            err_ = Status::failed("snapshot payload: read past its length");
            return false;
        }
        const std::size_t at = buf_.size();
        buf_.resize(at + want);
        peak_ = std::max(peak_, buf_.capacity());
        std::size_t got = 0;
        const Status s = source_(buf_.data() + at, want, got);
        if (!s.is_ok()) {
            buf_.resize(at);
            ok_ = false;
            err_ = s;
            return false;
        }
        if (got > want) got = want;
        buf_.resize(at + got);
        if (got == 0) {
            ok_ = false;
            err_ = Status::failed("snapshot payload ends " + std::to_string(total_ - fetched_) +
                                  " bytes before its length");
            return false;
        }
        crc_ = crc32c(ByteSpan(buf_.data() + at, got), crc_);
        fetched_ += got;
    }
    return true;
}

const std::uint8_t* StreamReader::take(std::size_t n) {
    if (!need(n)) return nullptr;
    const std::uint8_t* at = buf_.data() + pos_;
    pos_ += n;
    consumed_ += n;
    return at;
}

std::uint8_t StreamReader::u8() {
    const std::uint8_t* p = take(1);
    return p != nullptr ? p[0] : 0;
}

std::uint16_t StreamReader::u16() {
    const std::uint8_t* p = take(2);
    return p != nullptr ? get_u16(p) : 0;
}

std::uint32_t StreamReader::u32() {
    const std::uint8_t* p = take(4);
    return p != nullptr ? get_u32(p) : 0;
}

std::uint64_t StreamReader::u64() {
    const std::uint8_t* p = take(8);
    return p != nullptr ? get_u64(p) : 0;
}

Bytes StreamReader::bytes() {
    const std::uint32_t n = u32();
    if (!ok_ || n == 0) return {};
    const std::uint8_t* p = take(n);
    return p != nullptr ? Bytes(p, p + n) : Bytes{};
}

std::string StreamReader::str() {
    const std::uint32_t n = u32();
    if (!ok_ || n == 0) return {};
    const std::uint8_t* p = take(n);
    return p != nullptr ? std::string(reinterpret_cast<const char*>(p), n) : std::string{};
}

Bytes StreamReader::bytes_at_most(std::size_t max) {
    const std::uint32_t n = u32();
    if (!ok_ || n == 0) return {};
    if (n > max) {
        ok_ = false;
        return {};
    }
    const std::uint8_t* p = take(n);
    return p != nullptr ? Bytes(p, p + n) : Bytes{};
}

std::string StreamReader::str_at_most(std::size_t max) {
    const Bytes b = bytes_at_most(max);
    return std::string(b.begin(), b.end());
}

} // namespace nexus::app::store
