#pragma once

// The streamed forms of Writer and Reader, for a store snapshot of any size (audit 2026-12-22 06-engine-bus-starlark
// M9: a snapshot was one buffer with a 32-bit length, so a store past 2 GiB could never compact again, and every
// commit built and dropped that buffer). StreamWriter hands its bytes to a sink in pieces and StreamReader takes them
// from a source in pieces, each holding at most its piece size plus the one field being written or read (a field is
// at most kMaxValueBytes, store.h). Both keep the CRC-32C and the count of every byte that passed, so the journal
// can put both in a snapshot's header and check them on reading. Same encoding, field for field, as Writer and
// Reader (codec.h).

#include "codec.h"
#include "fs.h"
#include "status.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::store {

class StreamWriter {
public:
    static constexpr std::size_t kDefaultPieceBytes = 1u << 20;

    // An empty sink only counts and sums the bytes (the pass that sizes a snapshot before it is written).
    explicit StreamWriter(PieceSink sink, std::size_t piece_bytes = kDefaultPieceBytes);

    void u8(std::uint8_t v);
    void u16(std::uint16_t v);
    void u32(std::uint32_t v);
    void u64(std::uint64_t v);
    void bytes(ByteSpan v);
    void str(std::string_view v);

    // Hands the sink what is held. The first error the sink returned, if any (after one, nothing more is handed on).
    [[nodiscard]] Status finish();

    std::uint64_t written() const { return written_; }
    std::uint32_t crc() const { return crc_; }
    // The most this writer has held at once, in bytes of buffer capacity.
    std::size_t peak_buffer() const { return peak_; }

private:
    void put(const std::uint8_t* p, std::size_t n);
    void flush();
    void hand(ByteSpan piece);

    PieceSink sink_;
    std::size_t piece_bytes_;
    Bytes buf_;
    std::uint64_t written_ = 0;
    std::uint32_t crc_ = 0;
    std::size_t peak_ = 0;
    Status err_;
};

// Reads `total` bytes from `source` (a source that ends sooner is a truncated payload). Past-end reads and source
// errors latch ok() = false, as Reader's do; status() then names the source's error, if it had one.
class StreamReader {
public:
    static constexpr std::size_t kDefaultPieceBytes = 1u << 20;

    StreamReader(PieceSource source, std::uint64_t total, std::size_t piece_bytes = kDefaultPieceBytes);

    std::uint8_t u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::uint64_t u64();
    Bytes bytes();
    std::string str();
    // As bytes() and str(), but a length past `max` is refused (latches ok() = false) before anything is read or held.
    Bytes bytes_at_most(std::size_t max);
    std::string str_at_most(std::size_t max);

    bool ok() const { return ok_; }
    bool done() const { return consumed_ == total_; }
    std::uint64_t remaining() const { return total_ - consumed_; }
    // CRC-32C of every byte taken from the source so far (all `total` of them once done()).
    std::uint32_t crc() const { return crc_; }
    const Status& status() const { return err_; }
    std::size_t peak_buffer() const { return peak_; }

private:
    // Makes n bytes readable at pos_, or latches ok_ = false.
    bool need(std::size_t n);
    // need(n), then takes them: their start in buf_.
    const std::uint8_t* take(std::size_t n);

    PieceSource source_;
    std::uint64_t total_;
    std::size_t piece_bytes_;
    Bytes buf_;
    std::size_t pos_ = 0;           // the first unread byte in buf_
    std::uint64_t fetched_ = 0;     // bytes taken from the source
    std::uint64_t consumed_ = 0;    // bytes read by the caller
    std::uint32_t crc_ = 0;
    std::size_t peak_ = 0;
    bool ok_ = true;
    Status err_;
};

} // namespace nexus::app::store
