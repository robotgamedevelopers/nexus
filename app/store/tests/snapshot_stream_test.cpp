// app_store_snapshot_stream_*: a store snapshot is written and read a piece at a time, whatever its size (audit
// 2026-12-22 06-engine-bus-starlark M9, swap row 3.6).
//
//   --unit        CRC-32C (eight bytes at a time) against its bitwise definition; StreamWriter and StreamReader against
//                 Writer and Reader, byte for byte, at every piece size and
//                 short read; the snapshot header at the old boundaries (2^31-1, 2^31, 2^32-1, 2^32); a store on
//                 MemFs compacted to SNA3 and SNA2 on either side of the SNA2 limit and opened again; a damaged SNA3
//                 refused. No time, no files.
//   --past-4gib   more than 4 GiB of generated records through StreamWriter into StreamReader, generated and dropped
//                 as they go: the peak of every buffer is asserted, and the CRCs of both ends agree.
//   --functional  the same store round trip on the real filesystem (PosixFs's streamed write and read), in the
//                 test's own working directory.
#include "journal.h"
#include "snapshot_stream.h"
#include "store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "SNAPSHOT STREAM CHECK FAILED at line %d: %s\n", line, expr);
    std::exit(1);
}

#define CHECK(expr)                       \
    do {                                  \
        if (!(expr)) fail_at(#expr, __LINE__); \
    } while (false)

Bytes bytes_of(const std::string& s) { return Bytes(s.begin(), s.end()); }

// ---- the codec ----

struct Field {
    int type = 0;  // 0 u8, 1 u16, 2 u32, 3 u64, 4 bytes, 5 str
    std::uint64_t n = 0;
    Bytes data;
};

std::vector<Field> random_fields(Rng& rng, int count) {
    std::vector<Field> out;
    for (int i = 0; i < count; ++i) {
        Field f;
        f.type = static_cast<int>(rng.below(6));
        f.n = rng.next();
        if (f.type >= 4) {
            const std::size_t len = static_cast<std::size_t>(rng.below(4) == 0 ? rng.below(40) : rng.below(6));
            for (std::size_t j = 0; j < len; ++j) f.data.push_back(static_cast<std::uint8_t>(rng.next()));
        }
        out.push_back(std::move(f));
    }
    return out;
}

template <class W>
void write_fields(W& w, const std::vector<Field>& fields) {
    for (const auto& f : fields) {
        switch (f.type) {
        case 0: w.u8(static_cast<std::uint8_t>(f.n)); break;
        case 1: w.u16(static_cast<std::uint16_t>(f.n)); break;
        case 2: w.u32(static_cast<std::uint32_t>(f.n)); break;
        case 3: w.u64(f.n); break;
        case 4: w.bytes(f.data); break;
        default: w.str(std::string(f.data.begin(), f.data.end())); break;
        }
    }
}

template <class R>
bool read_fields(R& r, const std::vector<Field>& fields) {
    for (const auto& f : fields) {
        bool same = false;
        switch (f.type) {
        case 0: same = r.u8() == static_cast<std::uint8_t>(f.n); break;
        case 1: same = r.u16() == static_cast<std::uint16_t>(f.n); break;
        case 2: same = r.u32() == static_cast<std::uint32_t>(f.n); break;
        case 3: same = r.u64() == f.n; break;
        case 4: same = r.bytes() == f.data; break;
        default: same = r.str() == std::string(f.data.begin(), f.data.end()); break;
        }
        if (!same || !r.ok()) return false;
    }
    return true;
}

void test_writer_and_reader_match_the_whole_buffer_codec() {
    Rng rng(7);
    for (int round = 0; round < 40; ++round) {
        const auto fields = random_fields(rng, 1 + static_cast<int>(rng.below(60)));
        Writer whole;
        write_fields(whole, fields);
        const Bytes& want = whole.out();
        for (std::size_t piece : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{4}, std::size_t{7},
                                  std::size_t{64}, StreamWriter::kDefaultPieceBytes}) {
            Bytes got;
            std::size_t largest_piece = 0;
            StreamWriter w([&](ByteSpan p) {
                got.insert(got.end(), p.begin(), p.end());
                largest_piece = std::max(largest_piece, p.size());
                return Status::ok();
            }, piece);
            write_fields(w, fields);
            CHECK(w.finish().is_ok());
            CHECK(got == want);
            CHECK(w.written() == want.size());
            CHECK(w.crc() == crc32c(want));
            // A piece is at most the piece size, or one field larger than it, handed through uncopied.
            CHECK(largest_piece <= std::max<std::size_t>(piece, 44));

            // Read back with the source giving short reads (1 byte, then up to what was asked).
            for (std::size_t rpiece : {std::size_t{1}, std::size_t{2}, std::size_t{5}, StreamReader::kDefaultPieceBytes}) {
                std::size_t at = 0;
                Rng short_reads(round + 1);
                StreamReader r([&](std::uint8_t* buf, std::size_t cap, std::size_t& n) {
                    n = std::min<std::size_t>({cap, want.size() - at, 1 + static_cast<std::size_t>(short_reads.below(cap))});
                    if (n) std::memcpy(buf, want.data() + at, n);
                    at += n;
                    return Status::ok();
                }, want.size(), rpiece);
                Reader whole_reader(want);
                CHECK(read_fields(whole_reader, fields));
                CHECK(read_fields(r, fields));
                CHECK(r.done() && r.ok());
                CHECK(r.crc() == crc32c(want));
                // Past the end: latched, as Reader.
                (void)r.u8();
                CHECK(!r.ok());
            }
        }
    }
}

void test_reader_refuses_a_short_or_failing_source() {
    Writer w;
    w.u64(1);
    w.bytes(bytes_of("payload"));
    const Bytes data = w.out();
    {
        // The source ends 3 bytes early.
        std::size_t at = 0;
        StreamReader r([&](std::uint8_t* buf, std::size_t cap, std::size_t& n) {
            n = std::min(cap, data.size() - 3 - at);
            std::memcpy(buf, data.data() + at, n);
            at += n;
            return Status::ok();
        }, data.size());
        CHECK(r.u64() == 1);
        (void)r.bytes();
        CHECK(!r.ok());
        CHECK(r.status().message().find("ends 3 bytes before its length") != std::string::npos);
    }
    {
        StreamReader r([](std::uint8_t*, std::size_t, std::size_t& n) {
            n = 0;
            return Status::failed("disk said no");
        }, data.size());
        (void)r.u64();
        CHECK(!r.ok());
        CHECK(r.status().message() == "disk said no");
    }
}

// ---- CRC-32C, eight bytes at a time ----

std::uint32_t crc32c_bitwise(const std::uint8_t* p, std::size_t n, std::uint32_t init) {
    std::uint32_t c = ~init;
    for (std::size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? ((c >> 1) ^ 0x82F63B78u) : (c >> 1);
    }
    return ~c;
}

void test_crc32c_matches_the_bitwise_definition() {
    const std::string check = "123456789";
    CHECK(crc32c(ByteSpan(reinterpret_cast<const std::uint8_t*>(check.data()), check.size())) == 0xE3069283u);
    CHECK(crc32c(ByteSpan()) == 0);
    Rng rng(11);
    Bytes buf(308);
    for (auto& b : buf) b = static_cast<std::uint8_t>(rng.next());
    // Every length 0..300 at every offset 0..8 (each alignment of the eight-byte fold and every tail length).
    for (std::size_t off = 0; off < 9; ++off) {
        for (std::size_t len = 0; len <= 300 && off + len <= buf.size(); ++len) {
            const std::uint32_t init = static_cast<std::uint32_t>(rng.next());
            const ByteSpan part(buf.data() + off, len);
            CHECK(crc32c(part, init) == crc32c_bitwise(buf.data() + off, len, init));
            // Pieces of any length chain to the whole.
            const std::size_t cut = len == 0 ? 0 : static_cast<std::size_t>(rng.below(len + 1));
            CHECK(crc32c(ByteSpan(buf.data() + off + cut, len - cut), crc32c(ByteSpan(buf.data() + off, cut))) ==
                  crc32c(part));
        }
    }
}

// ---- the header at the old boundaries ----

void test_header_round_trip_at_the_old_boundaries() {
    const std::uint64_t values[] = {(std::uint64_t{1} << 31) - 1, std::uint64_t{1} << 31, (std::uint64_t{1} << 32) - 1,
                                    std::uint64_t{1} << 32, (std::uint64_t{1} << 40) + 5};
    for (const std::uint64_t v : values) {
        const bool sna3 = v > Journal::kMaxPayloadBytes;  // the choice compact_streamed makes
        CHECK(sna3 == (v != (std::uint64_t{1} << 31) - 1));
        const Bytes h = Journal::encode_snapshot_header(3, 77, v, 0xC0FFEEu, sna3);
        CHECK(h.size() == (sna3 ? Journal::kSnapshot3HeaderBytes : Journal::kSnapshotHeaderBytes));
        Journal::SnapshotHeader got;
        bool truncated = true;
        CHECK(Journal::decode_snapshot_header(h, got, truncated));
        CHECK(!truncated);
        CHECK(got.payload_bytes == v && got.seq == 77 && got.min_reader_major == 3 && got.payload_crc == 0xC0FFEEu);
        CHECK(got.sna3 == sna3 && got.header_bytes == h.size());
        // Any damaged byte of the header is refused.
        for (std::size_t i = 0; i < h.size(); ++i) {
            Bytes bad = h;
            bad[i] ^= 0x40u;
            Journal::SnapshotHeader b;
            CHECK(!Journal::decode_snapshot_header(bad, b, truncated));
        }
        // Cut short: refused as truncated.
        CHECK(!Journal::decode_snapshot_header(ByteSpan(h.data(), h.size() - 1), got, truncated));
        CHECK(truncated);
    }
}

// ---- the store ----

struct Content {
    std::vector<Record> records;
    std::vector<HistoryEntry> history;
    std::uint64_t seq = 0;
};

Content content_of(Store& s) {
    Content c;
    c.records = s.list("big");
    for (auto& r : s.list("small")) c.records.push_back(std::move(r));
    c.history = s.history({}, {}, 0, 100000);
    c.seq = s.seq();
    return c;
}

bool same(const Content& a, const Content& b) {
    if (a.seq != b.seq || a.records.size() != b.records.size() || a.history.size() != b.history.size()) return false;
    for (std::size_t i = 0; i < a.records.size(); ++i) {
        const Record& x = a.records[i];
        const Record& y = b.records[i];
        if (x.kind != y.kind || x.key != y.key || x.version != y.version || x.value != y.value) return false;
    }
    for (std::size_t i = 0; i < a.history.size(); ++i) {
        const HistoryEntry& x = a.history[i];
        const HistoryEntry& y = b.history[i];
        if (x.history_seq != y.history_seq || x.tx_seq != y.tx_seq || x.op != y.op || x.key != y.key ||
            x.value != y.value) {
            return false;
        }
    }
    return true;
}

void fill(Store& s, int puts) {
    for (int i = 0; i < puts; ++i) {
        const std::string key = "k" + std::to_string(i % 23);
        CHECK(s.transact([&](Transaction& tx) {
            Status a = tx.put("big", key, Bytes(300 + static_cast<std::size_t>(i % 7), static_cast<std::uint8_t>(i)));
            if (!a.is_ok()) return a;
            if (i % 5 == 0) return tx.erase("small", "s" + std::to_string(i % 3));
            return tx.put("small", "s" + std::to_string(i % 3), bytes_of(std::to_string(i)));
        }).is_ok());
    }
}

std::uint32_t snapshot_magic(Fs& fs, const std::string& dir) {
    Bytes b;
    CHECK(fs.read_whole(dir + "/snapshot", b).is_ok());
    CHECK(b.size() >= 4);
    return get_u32(b.data());
}

constexpr std::uint32_t kSna2 = 0x32414E53u;
constexpr std::uint32_t kSna3 = 0x33414E53u;

// Compacts at a limit, reopens, and says which format was written.
std::uint32_t compact_and_reopen(Fs& fs, const std::string& dir, std::unique_ptr<Store>& s, std::uint64_t limit) {
    s->set_max_payload_for_test(limit);
    const Content before = content_of(*s);
    CHECK(s->compact().is_ok());
    const std::uint32_t magic = snapshot_magic(fs, dir);
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(fs, dir, OpenOptions{}, s).is_ok());
    CHECK(same(before, content_of(*s)));
    return magic;
}

void store_round_trip(Fs& fs, const std::string& dir) {
    std::unique_ptr<Store> s;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    CHECK(Store::open(fs, dir, opts, s).is_ok());
    fill(*s, 60);

    // SNA2 at the default limit: the payload is the file less its 32-byte header.
    CHECK(compact_and_reopen(fs, dir, s, Journal::kMaxPayloadBytes) == kSna2);
    Bytes file;
    CHECK(fs.read_whole(dir + "/snapshot", file).is_ok());
    const std::uint64_t p = file.size() - Journal::kSnapshotHeaderBytes;
    CHECK(p > 4096);

    // The limit at the payload: still SNA2. One byte under it: SNA3, with its 40-byte header and 64-bit counts.
    CHECK(compact_and_reopen(fs, dir, s, p) == kSna2);
    CHECK(compact_and_reopen(fs, dir, s, p - 1) == kSna3);
    CHECK(fs.read_whole(dir + "/snapshot", file).is_ok());
    CHECK(file.size() == Journal::kSnapshot3HeaderBytes + p + 4 * 4);

    // Commits after an SNA3 snapshot replay on top of it, and an SNA2 one replaces it.
    fill(*s, 9);
    const Content more = content_of(*s);
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(fs, dir, OpenOptions{}, s).is_ok());
    CHECK(same(more, content_of(*s)));
    CHECK(compact_and_reopen(fs, dir, s, Journal::kMaxPayloadBytes) == kSna2);
    CHECK(compact_and_reopen(fs, dir, s, 1) == kSna3);
    CHECK(s->close().is_ok());
}

void test_store_round_trip_either_side_of_the_sna2_limit() {
    MemFs mem;
    store_round_trip(mem, "sna");
}

void test_damaged_sna3_is_refused() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "bad", OpenOptions{}, s).is_ok());
    fill(*s, 20);
    s->set_max_payload_for_test(1);
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(snapshot_magic(mem, "bad") == kSna3);
    const std::uint64_t size = mem.durable_size("bad/snapshot");

    {
        MemFs copy = mem;
        copy.corrupt_durable("bad/snapshot", Journal::kSnapshot3HeaderBytes + 17);
        const Status st = Store::open(copy, "bad", OpenOptions{}, s);
        CHECK(!st.is_ok() && st.message().find("payload CRC mismatch") != std::string::npos);
    }
    {
        MemFs copy = mem;
        copy.corrupt_durable("bad/snapshot", 30);  // payload_bytes, under the header CRC
        const Status st = Store::open(copy, "bad", OpenOptions{}, s);
        CHECK(!st.is_ok() && st.message().find("snapshot header or CRC mismatch") != std::string::npos);
    }
    {
        MemFs copy = mem;
        CHECK(copy.truncate_and_sync("bad/snapshot", size - 1).is_ok());
        const Status st = Store::open(copy, "bad", OpenOptions{}, s);
        CHECK(!st.is_ok() && st.message().find("corrupt snapshot size") != std::string::npos);
    }
    {
        MemFs copy = mem;
        CHECK(copy.truncate_and_sync("bad/snapshot", Journal::kSnapshot3HeaderBytes - 1).is_ok());
        const Status st = Store::open(copy, "bad", OpenOptions{}, s);
        CHECK(!st.is_ok() && st.message().find("header truncated at 39 bytes") != std::string::npos);
    }
}

// ---- crafted snapshots with a valid CRC ----

// A snapshot file written by hand: a valid header (and so a valid CRC) over whatever payload is given.
Status open_crafted(const Bytes& payload, bool sna3, std::uint64_t claimed_bytes, Bytes* header_out = nullptr) {
    MemFs mem;
    CHECK(mem.make_dir("crafted").is_ok());
    Bytes file = Journal::encode_snapshot_header(1, 5, claimed_bytes, crc32c(payload), sna3);
    if (header_out != nullptr) *header_out = file;
    file.insert(file.end(), payload.begin(), payload.end());
    CHECK(mem.write_new("crafted/snapshot", file).is_ok());
    std::unique_ptr<Store> s;
    return Store::open(mem, "crafted", OpenOptions{}, s);
}

// The payload's opening fields, SNA3 (64-bit counts): store majors, history counters, then the kind count.
Writer payload_head() {
    Writer w;
    w.u16(1);
    w.u16(1);
    w.u64(1);
    w.u64(0);
    return w;
}

void test_crafted_snapshots_with_a_valid_crc_are_refused() {
    {
        // A header claiming 2^63 payload bytes over a small file: refused by its size, nothing allocated.
        const Status st = open_crafted(Bytes(64, 0), true, std::uint64_t{1} << 63);
        CHECK(!st.is_ok() && st.message().find("corrupt snapshot size") != std::string::npos);
    }
    {
        // A count of 2^62 kinds: refused against what the payload holds.
        Writer w = payload_head();
        w.u64(std::uint64_t{1} << 62);
        const Status st = open_crafted(w.out(), true, w.out().size());
        CHECK(!st.is_ok() && st.message().find("corrupt snapshot body") != std::string::npos);
    }
    {
        // A field asking for 4 GiB - 1: refused before anything is read or held.
        Writer w = payload_head();
        w.u64(1);
        w.u32(0xFFFFFFFFu);
        const Status st = open_crafted(w.out(), true, w.out().size());
        CHECK(!st.is_ok() && st.message().find("corrupt snapshot body") != std::string::npos);
    }
    {
        // Fields past the store's own limits, with their bytes all there: a kind of kMaxKindBytes + 1, a key of
        // kMaxKeyBytes + 1. A put could never have made them; the snapshot is refused.
        for (int which = 0; which < 2; ++which) {
            Writer w = payload_head();
            w.u64(0);  // no kinds
            w.u64(1);  // one record
            w.str(which == 0 ? std::string(kMaxKindBytes + 1, 'k') : std::string("k"));
            w.str(which == 1 ? std::string(kMaxKeyBytes + 1, 'y') : std::string("y"));
            w.u64(1);
            w.u16(1);
            w.u16(0);
            w.u16(1);
            w.bytes(bytes_of("v"));
            w.u64(0);  // history
            w.u64(0);  // floor records
            const Status st = open_crafted(w.out(), true, w.out().size());
            CHECK(!st.is_ok() && st.message().find("corrupt snapshot body") != std::string::npos);
        }
        // The same record within the limits opens.
        Writer w = payload_head();
        w.u64(0);
        w.u64(1);
        w.str(std::string(kMaxKindBytes, 'k'));
        w.str(std::string(kMaxKeyBytes, 'y'));
        w.u64(1);
        w.u16(1);
        w.u16(0);
        w.u16(1);
        w.bytes(bytes_of("v"));
        w.u64(0);
        w.u64(0);
        const Status st = open_crafted(w.out(), true, w.out().size());
        if (!st.is_ok()) std::fprintf(stderr, "within limits: %s\n", st.message().c_str());
        CHECK(st.is_ok());
    }
    {
        // A format letter later than this build knows: written by a newer build, so roll forward.
        Bytes header;
        (void)open_crafted(Bytes(8, 0), true, 8, &header);
        MemFs mem;
        CHECK(mem.make_dir("newer").is_ok());
        header[3] = '4';
        header.insert(header.end(), 8, 0);
        CHECK(mem.write_new("newer/snapshot", header).is_ok());
        std::unique_ptr<Store> s;
        const Status st = Store::open(mem, "newer", OpenOptions{}, s);
        CHECK(!st.is_ok() && st.message().find("written by a newer build (format SNA4); roll forward") !=
                                 std::string::npos);
    }
}

// ---- past 4 GiB ----

// Records of kind "k", key "r%08u", version i and a value of kValueBytes, made when the reader asks for bytes and
// dropped once read: neither end, nor the pipe between them, ever holds more than a few pieces.
void test_stream_past_4_gib() {
    constexpr std::size_t kValueBytes = 256u * 1024u;
    constexpr std::uint64_t kRecordBytes = (4 + 1) + (4 + 9) + 8 + (4 + kValueBytes);
    const std::uint64_t n = ((std::uint64_t{1} << 32) / kRecordBytes) + 512;
    const std::uint64_t total = 8 + n * kRecordBytes;
    CHECK(total > (std::uint64_t{1} << 32) + (std::uint64_t{64} << 20));

    std::deque<Bytes> pipe;
    std::size_t pipe_bytes = 0, pipe_peak = 0, front_at = 0;
    StreamWriter w([&](ByteSpan piece) {
        pipe.emplace_back(piece.begin(), piece.end());
        pipe_bytes += piece.size();
        pipe_peak = std::max(pipe_peak, pipe_bytes);
        return Status::ok();
    });
    Bytes value(kValueBytes);
    std::uint64_t made = 0;
    bool header = false, finished = false;
    auto make_more = [&] {
        if (!header) {
            w.u64(n);
            header = true;
        } else if (made < n) {
            char key[32];
            std::snprintf(key, sizeof key, "r%08llu", static_cast<unsigned long long>(made));
            std::memset(value.data(), static_cast<int>(made & 0xFFu), value.size());
            put_u64(value.data(), made);
            w.str("k");
            w.str(key);
            w.u64(made);
            w.bytes(value);
            ++made;
        } else {
            CHECK(w.finish().is_ok());
            finished = true;
        }
    };
    StreamReader r([&](std::uint8_t* buf, std::size_t cap, std::size_t& got) {
        got = 0;
        while (got < cap) {
            if (pipe.empty()) {
                if (finished) break;
                make_more();
                continue;
            }
            Bytes& front = pipe.front();
            const std::size_t k = std::min(cap - got, front.size() - front_at);
            std::memcpy(buf + got, front.data() + front_at, k);
            got += k;
            front_at += k;
            if (front_at == front.size()) {
                pipe_bytes -= front.size();
                pipe.pop_front();
                front_at = 0;
            }
        }
        return Status::ok();
    }, total);

    CHECK(r.u64() == n);
    for (std::uint64_t i = 0; i < n; ++i) {
        char key[32];
        std::snprintf(key, sizeof key, "r%08llu", static_cast<unsigned long long>(i));
        CHECK(r.str() == "k");
        CHECK(r.str() == key);
        CHECK(r.u64() == i);
        const Bytes v = r.bytes();
        CHECK(r.ok() && v.size() == kValueBytes);
        CHECK(get_u64(v.data()) == i && v[8] == static_cast<std::uint8_t>(i & 0xFFu) && v.back() == v[8]);
    }
    CHECK(r.ok() && r.done());
    if (!finished) make_more();
    CHECK(finished && pipe.empty());
    CHECK(w.written() == total);
    CHECK(r.crc() == w.crc());
    // Bounded whatever the size: one piece in the writer, a piece and one value in the reader, a few in the pipe.
    const std::size_t piece = StreamWriter::kDefaultPieceBytes;
    std::printf("  past 4 GiB: %llu bytes, %llu records; peak writer %zu, reader %zu, pipe %zu bytes\n",
                static_cast<unsigned long long>(total), static_cast<unsigned long long>(n), w.peak_buffer(),
                r.peak_buffer(), pipe_peak);
    CHECK(w.peak_buffer() <= 2 * piece);
    CHECK(r.peak_buffer() <= 2 * (piece + kValueBytes));
    CHECK(pipe_peak <= 2 * piece + kValueBytes);
}

// ---- the real filesystem ----

void test_store_round_trip_on_the_real_filesystem() {
    const std::filesystem::path dir = std::filesystem::current_path() / "snapshot_stream_fs";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    auto fs = make_os_fs();
    store_round_trip(*fs, dir.string());
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "--unit";
    if (mode == "--unit") {
        test_crc32c_matches_the_bitwise_definition();
        test_writer_and_reader_match_the_whole_buffer_codec();
        test_reader_refuses_a_short_or_failing_source();
        test_header_round_trip_at_the_old_boundaries();
        test_store_round_trip_either_side_of_the_sna2_limit();
        test_damaged_sna3_is_refused();
        test_crafted_snapshots_with_a_valid_crc_are_refused();
    } else if (mode == "--past-4gib") {
        test_stream_past_4_gib();
    } else if (mode == "--functional") {
        test_store_round_trip_on_the_real_filesystem();
    } else {
        std::fprintf(stderr, "usage: %s [--unit|--past-4gib|--functional]\n", argv[0]);
        return 2;
    }
    std::printf("app_store_snapshot_stream %s: ok\n", mode.c_str());
    return 0;
}
