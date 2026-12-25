// gzip, DEFLATE and ustar, read strictly from memory (inflate.h). The DEFLATE decoder follows the structure of Mark
// Adler's puff.c (zlib's contrib/puff, the reference decoder written to RFC 1951), rewritten here: canonical Huffman
// codes decoded a bit at a time, counts and symbols per length.

#include "inflate.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>

namespace nexus::app::drivers::inflate {

namespace {

constexpr int kMaxBits = 15;
constexpr int kMaxLCodes = 286;
constexpr int kMaxDCodes = 30;
constexpr int kFixLCodes = 288;

struct Stop {
    Fault fault;
};

struct Huffman {
    std::array<short, kMaxBits + 1> count{};
    std::array<short, kFixLCodes> symbol{};
};

// Builds a canonical code from `n` lengths: 0 complete, positive incomplete (codes left), negative over-subscribed.
int construct(Huffman* h, const short* length, int n) {
    h->count.fill(0);
    for (int s = 0; s < n; ++s) h->count[static_cast<std::size_t>(length[s])]++;
    if (h->count[0] == n) return 0;   // no codes: complete, and a decode of it fails
    int left = 1;
    for (int len = 1; len <= kMaxBits; ++len) {
        left <<= 1;
        left -= h->count[static_cast<std::size_t>(len)];
        if (left < 0) return left;
    }
    std::array<short, kMaxBits + 1> offs{};
    for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = static_cast<short>(offs[len] + h->count[len]);
    for (int s = 0; s < n; ++s) {
        if (length[s] != 0) h->symbol[static_cast<std::size_t>(offs[static_cast<std::size_t>(length[s])]++)] = static_cast<short>(s);
    }
    return left;
}

class Reader {
public:
    Reader(std::string_view in, std::size_t limit, std::string* out) : in_(in), limit_(limit), out_(out) {}

    void run() {
        int last = 0;
        do {
            last = bits(1);
            const int type = bits(2);
            if (type == 0) stored();
            else if (type == 1) fixed();
            else if (type == 2) dynamic();
            else throw Stop{Fault::Block};
        } while (last == 0);
    }
    std::size_t used() const { return pos_; }

private:
    int bits(int need) {
        std::uint32_t val = buf_;
        while (cnt_ < need) {
            if (pos_ >= in_.size()) throw Stop{Fault::Truncated};
            val |= static_cast<std::uint32_t>(static_cast<unsigned char>(in_[pos_++])) << cnt_;
            cnt_ += 8;
        }
        buf_ = val >> need;
        cnt_ -= need;
        return static_cast<int>(val & ((1u << need) - 1u));
    }

    void put(char c) {
        if (out_->size() >= limit_) throw Stop{Fault::TooLarge};
        out_->push_back(c);
    }

    void stored() {
        buf_ = 0;   // to the next byte
        cnt_ = 0;
        if (in_.size() - pos_ < 4) throw Stop{Fault::Truncated};
        const auto byte = [&](std::size_t i) { return static_cast<unsigned>(static_cast<unsigned char>(in_[pos_ + i])); };
        const unsigned len = byte(0) | (byte(1) << 8);
        const unsigned nlen = byte(2) | (byte(3) << 8);
        if (len != (~nlen & 0xffffu)) throw Stop{Fault::Block};
        pos_ += 4;
        if (in_.size() - pos_ < len) throw Stop{Fault::Truncated};
        if (limit_ - out_->size() < len) throw Stop{Fault::TooLarge};
        out_->append(in_.data() + pos_, len);
        pos_ += len;
    }

    int decode(const Huffman& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code |= bits(1);
            const int count = h.count[static_cast<std::size_t>(len)];
            if (code - count < first) return h.symbol[static_cast<std::size_t>(index + (code - first))];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        throw Stop{Fault::Symbol};   // ran out of codes
    }

    void codes(const Huffman& lencode, const Huffman& distcode) {
        static constexpr short kLBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                             31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr short kLExt[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr short kDBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                             193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr short kDExt[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        while (true) {
            int symbol = decode(lencode);
            if (symbol < 256) {
                put(static_cast<char>(symbol));
                continue;
            }
            if (symbol == 256) return;
            symbol -= 257;
            if (symbol >= 29) throw Stop{Fault::Symbol};
            const std::size_t len = static_cast<std::size_t>(kLBase[symbol] + bits(kLExt[symbol]));
            const int dsym = decode(distcode);
            if (dsym >= 30) throw Stop{Fault::Symbol};
            const std::size_t dist = static_cast<std::size_t>(kDBase[dsym] + bits(kDExt[dsym]));
            if (dist > out_->size()) throw Stop{Fault::Distance};
            if (limit_ - out_->size() < len) throw Stop{Fault::TooLarge};
            for (std::size_t i = 0; i < len; ++i) {
                const char c = (*out_)[out_->size() - dist];   // a copy: push_back may move the string
                out_->push_back(c);
            }
        }
    }

    void fixed() {
        static const auto tables = [] {
            std::array<Huffman, 2> t{};
            short lengths[kFixLCodes];
            int s = 0;
            for (; s < 144; ++s) lengths[s] = 8;
            for (; s < 256; ++s) lengths[s] = 9;
            for (; s < 280; ++s) lengths[s] = 7;
            for (; s < kFixLCodes; ++s) lengths[s] = 8;
            construct(&t[0], lengths, kFixLCodes);
            for (s = 0; s < kMaxDCodes; ++s) lengths[s] = 5;
            construct(&t[1], lengths, kMaxDCodes);
            return t;
        }();
        codes(tables[0], tables[1]);
    }

    void dynamic() {
        static constexpr short kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        short lengths[kMaxLCodes + kMaxDCodes] = {};
        const int nlen = bits(5) + 257;
        const int ndist = bits(5) + 1;
        const int ncode = bits(4) + 4;
        if (nlen > kMaxLCodes || ndist > kMaxDCodes) throw Stop{Fault::Code};
        int index = 0;
        for (; index < ncode; ++index) lengths[kOrder[index]] = static_cast<short>(bits(3));
        for (; index < 19; ++index) lengths[kOrder[index]] = 0;
        Huffman lencode, distcode;
        if (construct(&lencode, lengths, 19) != 0) throw Stop{Fault::Code};   // the code-length code must be complete
        index = 0;
        while (index < nlen + ndist) {
            int symbol = decode(lencode);
            if (symbol < 0) throw Stop{Fault::Symbol};
            if (symbol < 16) {
                lengths[index++] = static_cast<short>(symbol);
                continue;
            }
            short len = 0;
            if (symbol == 16) {
                if (index == 0) throw Stop{Fault::Code};   // a repeat with nothing before it
                len = lengths[index - 1];
                symbol = 3 + bits(2);
            } else if (symbol == 17) {
                symbol = 3 + bits(3);
            } else {
                symbol = 11 + bits(7);
            }
            if (index + symbol > nlen + ndist) throw Stop{Fault::Code};
            while (symbol-- > 0) lengths[index++] = len;
        }
        if (lengths[256] == 0) throw Stop{Fault::Code};   // no end-of-block code
        // An incomplete code is allowed only when it is a single code of one bit (as puff, RFC 1951 3.2.7).
        int err = construct(&lencode, lengths, nlen);
        if (err < 0 || (err > 0 && nlen != lencode.count[0] + lencode.count[1])) throw Stop{Fault::Code};
        err = construct(&distcode, lengths + nlen, ndist);
        if (err < 0 || (err > 0 && ndist != distcode.count[0] + distcode.count[1])) throw Stop{Fault::Code};
        codes(lencode, distcode);
    }

    std::string_view in_;
    std::size_t limit_;
    std::string* out_;
    std::size_t pos_ = 0;
    std::uint32_t buf_ = 0;
    int cnt_ = 0;
};

const std::array<std::uint32_t, 256>& crc_table() {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    return table;
}

std::uint32_t le32(std::string_view s, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | static_cast<unsigned char>(s[at + static_cast<std::size_t>(i)]);
    return v;
}

// One gzip member's header from `at`; where its DEFLATE data starts.
Fault member_header(std::string_view in, std::size_t at, std::size_t* data) {
    if (in.size() - at < 10) return Fault::Truncated;
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(in[at + i]); };
    if (byte(0) != 0x1f || byte(1) != 0x8b || byte(2) != 8) return Fault::Header;
    const unsigned flags = byte(3);
    if ((flags & 0xe0u) != 0) return Fault::Header;
    std::size_t pos = at + 10;
    if (flags & 0x04u) {   // FEXTRA
        if (in.size() - pos < 2) return Fault::Truncated;
        const std::size_t xlen = static_cast<unsigned char>(in[pos]) | (static_cast<std::size_t>(static_cast<unsigned char>(in[pos + 1])) << 8);
        pos += 2;
        if (in.size() - pos < xlen) return Fault::Truncated;
        pos += xlen;
    }
    for (const unsigned flag : {0x08u, 0x10u}) {   // FNAME, FCOMMENT: zero-terminated
        if ((flags & flag) == 0) continue;
        const std::size_t end = in.find('\0', pos);
        if (end == std::string_view::npos) return Fault::Truncated;
        pos = end + 1;
    }
    if (flags & 0x02u) {   // FHCRC: the low 16 bits of the CRC-32 of the header before it
        if (in.size() - pos < 2) return Fault::Truncated;
        const unsigned want = static_cast<unsigned char>(in[pos]) | (static_cast<unsigned>(static_cast<unsigned char>(in[pos + 1])) << 8);
        if ((crc32(in.substr(at, pos - at)) & 0xffffu) != want) return Fault::Header;
        pos += 2;
    }
    *data = pos;
    return Fault::None;
}

// An octal number field of a tar header (NUL or space ended, leading spaces); false when it is not one.
bool octal(std::string_view field, std::uint64_t* out) {
    if (!field.empty() && (static_cast<unsigned char>(field[0]) & 0x80u)) return false;   // base-256: refused
    std::size_t i = 0;
    while (i < field.size() && field[i] == ' ') ++i;
    std::uint64_t v = 0;
    bool any = false;
    for (; i < field.size() && field[i] >= '0' && field[i] <= '7'; ++i) {
        if (v > (UINT64_MAX >> 3)) return false;
        v = (v << 3) | static_cast<std::uint64_t>(field[i] - '0');
        any = true;
    }
    for (; i < field.size(); ++i) {
        if (field[i] != ' ' && field[i] != '\0') return false;
    }
    *out = any ? v : 0;
    return true;
}

std::string text_of(std::string_view field) { return std::string(field.substr(0, field.find('\0'))); }

// A pax extended header's records: `path` and `size` taken, the rest skipped; false when malformed.
bool pax(std::string_view data, std::string* path, std::optional<std::uint64_t>* size, bool* has_path) {
    std::size_t at = 0;
    while (at < data.size()) {
        const std::size_t space = data.find(' ', at);
        if (space == std::string_view::npos || space == at) return false;
        std::uint64_t len = 0;
        for (std::size_t i = at; i < space; ++i) {
            if (data[i] < '0' || data[i] > '9' || len > 1'000'000'000) return false;
            len = len * 10 + static_cast<std::uint64_t>(data[i] - '0');
        }
        if (len <= space - at + 1 || len > data.size() - at || data[at + len - 1] != '\n') return false;
        const std::string_view record = data.substr(space + 1, at + len - 1 - (space + 1));
        const std::size_t eq = record.find('=');
        if (eq == std::string_view::npos) return false;
        const std::string_view key = record.substr(0, eq), value = record.substr(eq + 1);
        if (key == "path") {
            *path = std::string(value);
            *has_path = true;
        } else if (key == "size") {
            std::uint64_t v = 0;
            if (value.empty()) return false;
            for (const char c : value) {
                if (c < '0' || c > '9' || v > (UINT64_MAX / 10) - 9) return false;
                v = v * 10 + static_cast<std::uint64_t>(c - '0');
            }
            *size = v;
        }
        at += len;
    }
    return true;
}

} // namespace

std::string_view fault_name(Fault f) {
    switch (f) {
        case Fault::None: return "none";
        case Fault::Truncated: return "truncated";
        case Fault::Header: return "header";
        case Fault::Block: return "block";
        case Fault::Code: return "code";
        case Fault::Symbol: return "symbol";
        case Fault::Distance: return "distance";
        case Fault::TooLarge: return "too-large";
        case Fault::Crc: return "crc";
        case Fault::Size: return "size";
        case Fault::Trailing: return "trailing";
        case Fault::Tar: return "tar";
    }
    return "none";
}

std::uint32_t crc32(std::string_view data, std::uint32_t crc) {
    const auto& t = crc_table();
    crc = ~crc;
    for (const char c : data) crc = t[(crc ^ static_cast<unsigned char>(c)) & 0xffu] ^ (crc >> 8);
    return ~crc;
}

Fault inflate_raw(std::string_view in, std::size_t limit, std::string* out, std::size_t* used) {
    if (out->size() > limit) return Fault::TooLarge;
    Reader r(in, limit, out);
    try {
        r.run();
    } catch (const Stop& s) {
        return s.fault;
    }
    *used = r.used();
    return Fault::None;
}

Fault gunzip(std::string_view in, std::size_t limit, std::string* out) {
    out->clear();
    std::size_t at = 0;
    bool first = true;
    while (first || at < in.size()) {
        if (!first) {
            // Zero padding after a member is skipped (as Python's gzip); anything else must be another member.
            std::size_t z = at;
            while (z < in.size() && in[z] == '\0') ++z;
            if (z == in.size()) break;
            if (z != at) return Fault::Trailing;
            if (in.size() - at < 2 || static_cast<unsigned char>(in[at]) != 0x1f ||
                static_cast<unsigned char>(in[at + 1]) != 0x8b)
                return Fault::Trailing;
        }
        first = false;
        std::size_t data = 0;
        if (const Fault f = member_header(in, at, &data); f != Fault::None) return f;
        const std::size_t start = out->size();
        std::size_t used = 0;
        if (const Fault f = inflate_raw(in.substr(data), limit, out, &used); f != Fault::None) return f;
        at = data + used;
        if (in.size() - at < 8) return Fault::Truncated;
        const std::string_view made(out->data() + start, out->size() - start);
        if (crc32(made) != le32(in, at)) return Fault::Crc;
        if (static_cast<std::uint32_t>(made.size() & 0xffffffffu) != le32(in, at + 4)) return Fault::Size;
        at += 8;
    }
    return Fault::None;
}

Fault tar_member(std::string_view tar, std::string_view name, Member* out) {
    *out = Member{};
    const std::string dotted = "./" + std::string(name);
    std::size_t at = 0;
    std::string next_path;
    bool has_next_path = false;
    std::optional<std::uint64_t> next_size;
    while (true) {
        if (at == tar.size()) break;   // the end without its zero blocks: as tarfile, the end
        if (tar.size() - at < 512) return Fault::Tar;
        const std::string_view h = tar.substr(at, 512);
        if (h.find_first_not_of('\0') == std::string_view::npos) break;   // the first zero block ends the archive
        std::uint64_t sum = 0;
        if (!octal(h.substr(148, 8), &sum)) return Fault::Tar;
        std::uint64_t unsigned_sum = 0;
        std::int64_t signed_sum = 0;
        for (std::size_t i = 0; i < 512; ++i) {
            const bool in_sum = i >= 148 && i < 156;
            const unsigned char c = in_sum ? static_cast<unsigned char>(' ') : static_cast<unsigned char>(h[i]);
            unsigned_sum += c;
            signed_sum += static_cast<signed char>(c);
        }
        if (sum != unsigned_sum && static_cast<std::int64_t>(sum) != signed_sum) return Fault::Tar;
        std::uint64_t size = 0;
        if (!octal(h.substr(124, 12), &size)) return Fault::Tar;
        const char type = h[156];
        if (type == 'L' || type == 'K' || type == 'S' || type == 'g') return Fault::Tar;
        if (next_size && type != 'x') size = *next_size;
        const std::size_t data = at + 512;
        if (size > tar.size() - data) return Fault::Tar;
        const std::size_t padded = static_cast<std::size_t>((size + 511) / 512 * 512);
        if (padded > tar.size() - data) return Fault::Tar;
        if (type == 'x') {
            std::string path;
            bool has = false;
            std::optional<std::uint64_t> psize;
            if (!pax(tar.substr(data, static_cast<std::size_t>(size)), &path, &psize, &has)) return Fault::Tar;
            next_path = path;
            has_next_path = has;
            next_size = psize;
            at = data + padded;
            continue;
        }
        std::string member = text_of(h.substr(0, 100));
        const std::string prefix = text_of(h.substr(345, 155));
        if (!prefix.empty()) member = prefix + "/" + member;
        if (has_next_path) member = next_path;
        has_next_path = false;
        next_size.reset();
        bool regular = type == '0' || type == '\0';
        if (!member.empty() && member.back() == '/') {
            regular = false;   // a directory (old tars mark one by its slash)
            while (!member.empty() && member.back() == '/') member.pop_back();
        }
        if (member == name || member == dotted) {
            ++out->found;
            out->regular = regular;
            if (regular) out->data.assign(tar.data() + data, static_cast<std::size_t>(size));
        }
        at = data + padded;
    }
    if (out->found != 1 || !out->regular) out->data.clear();
    return Fault::None;
}

} // namespace nexus::app::drivers::inflate
