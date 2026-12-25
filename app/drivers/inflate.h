// A small, strict gzip (RFC 1952) and DEFLATE (RFC 1951) reader, and a ustar reader that finds one member, for the
// archives nexus fetches itself (vendor_fetch.h): v2 has no zlib. Everything is read from memory and nothing is written
// to disk. Output is bounded: a stream that would inflate past its limit is refused, never truncated.
//
// Strict where the formats allow a choice: a gzip header's reserved flag bits must be zero, its header CRC (FHCRC) is
// checked, and each member's CRC-32 and ISIZE must match what it inflated to. Members may follow one another (RFC
// 1952 2.2); zero bytes after the last are padding (as Python's gzip, v1's reader, skips them); anything else after it
// is refused. DEFLATE: stored, fixed and dynamic Huffman blocks; an over-subscribed code, an incomplete code other than
// a single one-bit code, a distance before the start, a length or distance symbol past
// the table, a code-length repeat with nothing before it, or a stream that ends early is refused.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::drivers::inflate {

// Why a stream was refused (scripts/policy/vendor_updates.star says each).
enum class Fault {
    None,
    Truncated,   // the input ended before the stream did
    Header,      // not a gzip member: magic, method, reserved flags, header CRC
    Block,       // a block type 3, or a stored block whose length does not match its complement
    Code,        // a Huffman code that is over-subscribed, incomplete or has no end-of-block
    Symbol,      // a length or distance symbol past the table, or no code matches the bits
    Distance,    // a back reference before the start of the output
    TooLarge,    // the output would pass the limit
    Crc,         // a member's CRC-32 is not that of what it inflated to
    Size,        // a member's ISIZE is not the length it inflated to (mod 2^32)
    Trailing,    // bytes after the last member that are neither a member nor zero padding
    Tar,         // not a ustar archive nexus reads (vendor_fetch: a bad header, a GNU or global extension)
};
std::string_view fault_name(Fault f);

// CRC-32 (ISO 3309, as gzip uses it) of `data`, continuing from `crc` (0 to start).
std::uint32_t crc32(std::string_view data, std::uint32_t crc = 0);

// A raw DEFLATE stream from the start of `in`, appended to `out` (whose size counts toward `limit`). `used`: the bytes
// of `in` it took, to the end of its last byte.
Fault inflate_raw(std::string_view in, std::size_t limit, std::string* out, std::size_t* used);

// A gzip file: every member inflated into `out` (cleared first), at most `limit` bytes in all.
Fault gunzip(std::string_view in, std::size_t limit, std::string* out);

// A ustar archive (`tar` whole in memory): the one member whose name is `name` or "./" + `name`, which must be a
// regular file. Members are read as Python's tarfile reads them (v1): the ustar prefix joined to the name, a directory's
// trailing slashes dropped, a pax extended header's `path` and `size` taken for the member after it, the archive ended
// by its first zero block. A GNU long name or link, a GNU sparse file, a pax global header, a base-256 size or a header
// whose checksum is wrong is refused (Fault::Tar). `found`: how many members bear the name (0, or more than 1, or 1
// that is not a regular file, is no program: `out` is left empty and the answer is still Fault::None).
struct Member {
    std::size_t found = 0;
    bool regular = false;
    std::string data;
};
Fault tar_member(std::string_view tar, std::string_view name, Member* out);

} // namespace nexus::app::drivers::inflate
