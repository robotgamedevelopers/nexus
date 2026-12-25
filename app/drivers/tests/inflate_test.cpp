// Unit tests of the gzip / DEFLATE / ustar reader (app/drivers/inflate.h): known vectors made with Python's gzip, zlib
// and tarfile when these tests were written (tests/inflate_vectors.h, embedded as bytes), streams built here bit by bit
// for what a compressor never writes (a bomb, a distance before the start, a bad block), and every refusal: a truncated
// stream at every length, a bad CRC-32 or ISIZE, a bad header, trailing bytes, an output past its limit. No files, no
// time, no network.

#include "inflate.h"
#include "inflate_vectors.h"
#include "pq_sign.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers::inflate;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string sha(const std::string& s) {
    return nexus::app::drivers::sha256_hex(
        nexus::app::drivers::ByteSpan(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
}

// Bits as DEFLATE packs them: values least significant bit first; Huffman codes most significant bit first.
struct BitWriter {
    std::string out;
    unsigned buf = 0;
    int cnt = 0;
    void bits(unsigned v, int n) {
        for (int i = 0; i < n; ++i) {
            buf |= ((v >> i) & 1u) << cnt;
            if (++cnt == 8) flush();
        }
    }
    void code(unsigned c, int n) {
        for (int i = n - 1; i >= 0; --i) bits((c >> i) & 1u, 1);
    }
    void flush() {
        out.push_back(static_cast<char>(buf));
        buf = 0;
        cnt = 0;
    }
    std::string done() {
        if (cnt > 0) flush();
        return out;
    }
    // A fixed-Huffman literal/length symbol (RFC 1951 3.2.6).
    void fixed(unsigned sym) {
        if (sym < 144) code(0x30 + sym, 8);
        else if (sym < 256) code(0x190 + (sym - 144), 9);
        else if (sym < 280) code(sym - 256, 7);
        else code(0xc0 + (sym - 280), 8);
    }
};

std::string le32(std::uint32_t v) {
    std::string s;
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
    return s;
}

// A gzip member around a raw DEFLATE stream of `data`.
std::string member(const std::string& raw, const std::string& data) {
    return std::string("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10) + raw + le32(crc32(data)) +
           le32(static_cast<std::uint32_t>(data.size()));
}

// A fixed block: one literal 'A', then `n` copies of 258 bytes at distance 1 (a bomb when n is large).
std::string bomb(int n) {
    BitWriter w;
    w.bits(1, 1);   // last
    w.bits(1, 2);   // fixed
    w.fixed('A');
    for (int i = 0; i < n; ++i) {
        w.fixed(285);   // length 258, no extra bits
        w.code(0, 5);   // distance 1, no extra bits
    }
    w.fixed(256);
    return w.done();
}

void testVectors() {
    CHECK(crc32("123456789") == 0xcbf43926u);   // the CRC-32 check value
    CHECK(crc32("") == 0u);
    std::string out;
    // Python's gzip.compress(b"hello hello hello\n", 9, mtime=0): a fixed-Huffman block with a back reference.
    CHECK(gunzip(kFixed, 1 << 20, &out) == Fault::None && out == "hello hello hello\n");
    // A dynamic-Huffman block (3000 bytes of a skewed alphabet).
    std::string d2;
    for (int i = 0; i < 3000; ++i) d2.push_back(static_cast<char>(((i * i * 7 + i / 3) % 61) + 32));
    CHECK(gunzip(kDynamic, 1 << 20, &out) == Fault::None && out == d2);
    CHECK(sha(out) == kDynamicSha);
    // Stored blocks (compresslevel 0).
    std::string d3;
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 256; ++i) d3.push_back(static_cast<char>(i));
    }
    CHECK(gunzip(kStored, 1 << 20, &out) == Fault::None && out == d3);
    // A header with FNAME and a correct FHCRC (zlib's raw deflate inside).
    CHECK(gunzip(kNamed, 1 << 20, &out) == Fault::None && out == "hello hello hello\n");
    // Two members one after the other, then zero padding: both, in order.
    CHECK(gunzip(kFixed + kStored + std::string(7, '\0'), 1 << 20, &out) == Fault::None && out == "hello hello hello\n" + d3);
    // Python's tarfile archive (PAX format: the program's member has a pax header before it).
    std::string tar;
    CHECK(gunzip(kTarGz, 1 << 24, &tar) == Fault::None && sha(kTarGz) == kTarGzSha);
    Member m;
    CHECK(tar_member(tar, "codex-x86_64-unknown-linux-musl", &m) == Fault::None);
    CHECK(m.found == 1 && m.regular && m.data == "#!/bin/sh\necho codex-cli 0.154.0\n");
    CHECK(tar_member(tar, "README", &m) == Fault::None && m.found == 1 && m.data == "not the program\n");
    CHECK(tar_member(tar, "codex", &m) == Fault::None && m.found == 0 && m.data.empty());
}

void testBuilt() {
    std::string out;
    std::size_t used = 0;
    // The bomb: 1 + 258 * 4000 bytes from about 6.5 KB; inflated whole under a limit that holds it, refused under one
    // that does not, never truncated.
    const std::string b = bomb(4000);
    CHECK(b.size() < 6600);
    CHECK(inflate_raw(b, 1 + 258 * 4000, &out, &used) == Fault::None && out.size() == 1 + 258 * 4000u && used == b.size());
    CHECK(out.find_first_not_of('A') == std::string::npos);
    out.clear();
    CHECK(inflate_raw(b, 1 + 258 * 4000 - 1, &out, &used) == Fault::TooLarge);
    CHECK(gunzip(member(b, std::string(1 + 258 * 4000, 'A')), 100000, &out) == Fault::TooLarge);
    CHECK(gunzip(member(b, std::string(1 + 258 * 4000, 'A')), 1 << 20, &out) == Fault::None);
    // A gzip bomb under a limit: Python's dynamic vector under a limit one short of its output.
    CHECK(gunzip(kDynamic, 2999, &out) == Fault::TooLarge);
    CHECK(gunzip(kStored, 767, &out) == Fault::TooLarge);
    // A distance before the start of the output.
    {
        BitWriter w;
        w.bits(1, 1);
        w.bits(1, 2);
        w.fixed('A');
        w.fixed(257);    // length 3
        w.code(1, 5);    // distance 2: one byte exists
        w.fixed(256);
        out.clear();
        CHECK(inflate_raw(w.done(), 1000, &out, &used) == Fault::Distance);
    }
    // A length symbol past the table (286), a distance symbol past it (30).
    {
        BitWriter w;
        w.bits(1, 1);
        w.bits(1, 2);
        w.fixed(286);
        out.clear();
        CHECK(inflate_raw(w.done(), 1000, &out, &used) == Fault::Symbol);
        BitWriter v;
        v.bits(1, 1);
        v.bits(1, 2);
        v.fixed('A');
        v.fixed(257);
        v.code(30, 5);
        out.clear();
        CHECK(inflate_raw(v.done() + std::string(8, '\0'), 1000, &out, &used) == Fault::Symbol);
    }
    // Block type 3; a stored block whose length is not its complement's.
    {
        BitWriter w;
        w.bits(1, 1);
        w.bits(3, 2);
        out.clear();
        CHECK(inflate_raw(w.done(), 1000, &out, &used) == Fault::Block);
        const std::string stored = std::string("\x01\x03\x00\xfc\xff", 5) + "abc";
        out.clear();
        CHECK(inflate_raw(stored, 1000, &out, &used) == Fault::None && out == "abc");
        const std::string bad = std::string("\x01\x03\x00\xfd\xff", 5) + "abc";
        out.clear();
        CHECK(inflate_raw(bad, 1000, &out, &used) == Fault::Block);
    }
    // A dynamic block whose code-length code is over-subscribed (every one of the 19 lengths 1).
    {
        BitWriter w;
        w.bits(1, 1);
        w.bits(2, 2);
        w.bits(0, 5);
        w.bits(0, 5);
        w.bits(15, 4);
        for (int i = 0; i < 19; ++i) w.bits(1, 3);
        out.clear();
        CHECK(inflate_raw(w.done() + std::string(64, '\0'), 1000, &out, &used) == Fault::Code);
    }
    // A dynamic block with a repeat-previous (16) before any length.
    {
        // Code-length code: symbols 16 and 0 of length 1 each (complete): order is 16, 17, 18, 0, ...
        BitWriter w;
        w.bits(1, 1);
        w.bits(2, 2);
        w.bits(0, 5);    // 257 literal/length codes
        w.bits(0, 5);    // 1 distance code
        w.bits(0, 4);    // 4 code-length codes: 16, 17, 18, 0
        w.bits(1, 3);    // 16: length 1
        w.bits(0, 3);    // 17: none
        w.bits(0, 3);    // 18: none
        w.bits(1, 3);    // 0: length 1
        w.code(1, 1);    // canonical: symbol 0 is code 0, 16 is code 1: a 16 first
        w.bits(0, 2);
        out.clear();
        CHECK(inflate_raw(w.done() + std::string(64, '\0'), 1000, &out, &used) == Fault::Code);
    }
}

void testRefusals() {
    std::string out;
    // Every prefix of a stream is truncated, at every length (the header, the data, the trailer).
    for (const std::string* v : {&kFixed, &kDynamic, &kStored, &kNamed}) {
        int wrong = 0;
        for (std::size_t n = 0; n < v->size(); ++n) {
            if (gunzip(v->substr(0, n), 1 << 20, &out) != Fault::Truncated) ++wrong;
        }
        CHECK(wrong == 0);
    }
    const std::size_t n = kDynamic.size();
    // A bad CRC-32, a bad ISIZE.
    std::string bad = kDynamic;
    bad[n - 8] = static_cast<char>(bad[n - 8] ^ 1);
    CHECK(gunzip(bad, 1 << 20, &out) == Fault::Crc);
    bad = kDynamic;
    bad[n - 4] = static_cast<char>(bad[n - 4] ^ 1);
    CHECK(gunzip(bad, 1 << 20, &out) == Fault::Size);
    // A changed data byte: refused, by its code or its CRC; never answered with other bytes (a flipped padding bit
    // after the end-of-block code changes nothing, and may answer the same).
    std::string d2;
    for (int i = 0; i < 3000; ++i) d2.push_back(static_cast<char>(((i * i * 7 + i / 3) % 61) + 32));
    int wrongly = 0, refused = 0;
    for (std::size_t at = 10; at < n - 8; ++at) {
        bad = kDynamic;
        bad[at] = static_cast<char>(bad[at] ^ 0x10);
        const Fault f = gunzip(bad, 1 << 20, &out);
        if (f == Fault::None && out != d2) ++wrongly;
        if (f != Fault::None) ++refused;
    }
    CHECK(wrongly == 0 && refused > 0);
    // The header: magic, method, reserved flags, header CRC.
    for (const std::size_t at : {std::size_t{0}, std::size_t{1}, std::size_t{2}}) {
        bad = kFixed;
        bad[at] = static_cast<char>(bad[at] ^ 1);
        CHECK(gunzip(bad, 1 << 20, &out) == Fault::Header);
    }
    bad = kFixed;
    bad[3] = static_cast<char>(0x20);
    CHECK(gunzip(bad, 1 << 20, &out) == Fault::Header);
    bad = kNamed;
    bad[12] = static_cast<char>(bad[12] ^ 1);   // a letter of its name: the header CRC no longer matches
    CHECK(gunzip(bad, 1 << 20, &out) == Fault::Header);
    // Bytes after the last member that are neither a member nor zero padding.
    CHECK(gunzip(kFixed + "x", 1 << 20, &out) == Fault::Trailing);
    CHECK(gunzip(kFixed + std::string(3, '\0') + "x", 1 << 20, &out) == Fault::Trailing);
    CHECK(gunzip(kFixed + std::string("\x1f\x8b", 2), 1 << 20, &out) == Fault::Truncated);
    CHECK(gunzip("", 1 << 20, &out) == Fault::Truncated);
}

// ---- ustar ----

std::string octal(std::uint64_t v, std::size_t width) {
    std::string s(width - 1, '0');
    for (std::size_t i = width - 1; i-- > 0;) {
        s[i] = static_cast<char>('0' + (v & 7u));
        v >>= 3;
    }
    return s + '\0';
}

// One ustar header (and its data, padded), as tar writes it.
std::string entry(const std::string& name, char type, const std::string& data, const std::string& prefix = {},
                  const std::string& link = {}) {
    std::string h(512, '\0');
    h.replace(0, name.size(), name);
    h.replace(100, 8, octal(0755, 8));
    h.replace(108, 8, octal(0, 8));
    h.replace(116, 8, octal(0, 8));
    h.replace(124, 12, octal(data.size(), 12));
    h.replace(136, 12, octal(0, 12));
    h[156] = type;
    h.replace(157, link.size(), link);
    h.replace(257, 6, std::string("ustar\0", 6));
    h.replace(263, 2, "00");
    h.replace(345, prefix.size(), prefix);
    h.replace(148, 8, std::string(8, ' '));
    unsigned sum = 0;
    for (const char c : h) sum += static_cast<unsigned char>(c);
    h.replace(148, 8, octal(sum, 7) + ' ');
    std::string padded = data;
    padded.resize((data.size() + 511) / 512 * 512, '\0');
    return h + padded;
}

std::string pax_record(const std::string& key, const std::string& value) {
    const std::string body = " " + key + "=" + value + "\n";
    std::size_t len = body.size() + 1;
    while (std::to_string(len).size() + body.size() != len) ++len;
    return std::to_string(len) + body;
}

const std::string kEnd(1024, '\0');

void testTar() {
    Member m;
    const std::string name = "codex-aarch64-apple-darwin";
    CHECK(tar_member(entry(name, '0', "prog") + kEnd, name, &m) == Fault::None && m.found == 1 && m.data == "prog");
    CHECK(tar_member(entry("./" + name, '0', "prog") + kEnd, name, &m) == Fault::None && m.data == "prog");
    CHECK(tar_member(entry(name, '\0', "old") + kEnd, name, &m) == Fault::None && m.regular && m.data == "old");
    // The ustar prefix is part of the name: dir/codex-... is not it.
    CHECK(tar_member(entry(name, '0', "prog", "dir") + kEnd, name, &m) == Fault::None && m.found == 0);
    // A link, a directory, two of them: no program.
    CHECK(tar_member(entry(name, '2', "", {}, "/bin/sh") + kEnd, name, &m) == Fault::None && m.found == 1 &&
          !m.regular && m.data.empty());
    CHECK(tar_member(entry(name, '1', "", {}, "other") + kEnd, name, &m) == Fault::None && !m.regular);
    CHECK(tar_member(entry(name + "/", '5', "") + kEnd, name, &m) == Fault::None && m.found == 1 && !m.regular);
    CHECK(tar_member(entry(name + "/", '0', "") + kEnd, name, &m) == Fault::None && m.found == 1 && !m.regular);
    CHECK(tar_member(entry(name, '0', "a") + entry("./" + name, '0', "b") + kEnd, name, &m) == Fault::None &&
          m.found == 2 && m.data.empty());
    // A pax header names the member after it, and its size.
    CHECK(tar_member(entry("PaxHeader", 'x', pax_record("path", name)) + entry("short", '0', "prog") + kEnd, name, &m) ==
              Fault::None &&
          m.found == 1 && m.data == "prog");
    CHECK(tar_member(entry("PaxHeader", 'x', pax_record("path", "other")) + entry(name, '0', "prog") + kEnd, name, &m) ==
              Fault::None &&
          m.found == 0);
    CHECK(tar_member(entry("PaxHeader", 'x', "garbage") + entry(name, '0', "prog") + kEnd, name, &m) == Fault::Tar);
    // The archive ends at its first zero block: a member after it is not in it.
    CHECK(tar_member(entry("a", '0', "x") + kEnd + entry(name, '0', "prog"), name, &m) == Fault::None && m.found == 0);
    // Refused: GNU long names and links, a global header, a bad checksum, a size past the end, a short header.
    for (const char t : {'L', 'K', 'g', 'S'}) {
        CHECK(tar_member(entry("././@LongLink", t, name) + entry("x", '0', "prog") + kEnd, name, &m) == Fault::Tar);
    }
    std::string bad = entry(name, '0', "prog");
    bad[0] = 'C';
    CHECK(tar_member(bad + kEnd, name, &m) == Fault::Tar);
    bad = entry(name, '0', "prog");
    CHECK(tar_member(bad.substr(0, 512) + "pr", name, &m) == Fault::Tar);
    CHECK(tar_member(bad.substr(0, 300), name, &m) == Fault::Tar);
    CHECK(tar_member("", name, &m) == Fault::None && m.found == 0);
}

} // namespace

int main() {
    testVectors();
    testBuilt();
    testRefusals();
    testTar();
    if (failures > 0) std::fprintf(stderr, "inflate_test: %d failures\n", failures);
    else std::printf("inflate_test: every check passed\n");
    return failures == 0 ? 0 : 1;
}
