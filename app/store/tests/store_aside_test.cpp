#include "store.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using namespace nexus::app::store;

int g_checks = 0;

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                      \
    do {                                                 \
        ++g_checks;                                      \
        if (!(expr)) {                                   \
            fail_at(#expr, __LINE__);                    \
        }                                                \
    } while (false)

Bytes bytes_of(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

// A TXB2 frame at `at` is a whole intact batch (header CRC and payload CRC).
bool whole_batch_at(const Bytes& log, std::size_t at) {
    if (log.size() < at + Journal::kBatchHeaderBytes) {
        return false;
    }
    const std::uint8_t* p = log.data() + at;
    if (get_u32(p) != 0x32425854u) {
        return false;
    }
    if (crc32c(ByteSpan(p, 28)) != get_u32(p + 28)) {
        return false;
    }
    const std::uint32_t n = get_u32(p + 20);
    if (static_cast<std::uint64_t>(at) + Journal::kBatchHeaderBytes + n > log.size()) {
        return false;
    }
    const ByteSpan body(p + Journal::kBatchHeaderBytes, n);
    return crc32c(body) == get_u32(p + 24);
}

// Two good batches, then the first payload CRC is flipped. The second frame stays whole.
// Open must keep the prefix (here empty) and the unapplied bytes, and must not apply the hole.
void test_damaged_batch_is_set_aside_and_open_succeeds() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "aside", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "alpha", bytes_of("one")); }).is_ok());
    const std::uint64_t first_end = mem.durable_size("aside/log");
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "beta", bytes_of("two")); }).is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    Bytes original;
    CHECK(mem.read_whole("aside/log", original).is_ok());
    CHECK(first_end >= Journal::kBatchHeaderBytes);
    CHECK(original.size() > first_end);
    CHECK(whole_batch_at(original, 0));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(first_end)));

    constexpr std::uint64_t kPayloadByte = 33;
    CHECK(kPayloadByte > Journal::kBatchHeaderBytes - 1);
    CHECK(kPayloadByte < first_end);
    mem.corrupt_durable("aside/log", kPayloadByte, 0xFFu);

    Bytes damaged;
    CHECK(mem.read_whole("aside/log", damaged).is_ok());
    CHECK(!whole_batch_at(damaged, 0));
    CHECK(whole_batch_at(damaged, static_cast<std::size_t>(first_end)));

    Status st = Store::open(mem, "aside", OpenOptions{}, s);
    if (!st.is_ok()) {
        std::fprintf(stderr, "open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(s != nullptr);
    CHECK(!s->get("made", "alpha").has_value());
    CHECK(!s->get("made", "beta").has_value());

    Bytes kept;
    CHECK(mem.read_whole("aside/aside-log-0", kept).is_ok());
    CHECK(kept == damaged);
    CHECK(s->close().is_ok());
    std::printf("  PASS test_damaged_batch_is_set_aside_and_open_succeeds\n");
}

// Snapshot payload CRC flipped, log empty: open succeeds, snapshot bytes are kept aside, not unlinked.
void test_damaged_snapshot_payload_is_set_aside() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "snap", opts, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "gamma", bytes_of("snap")); }).is_ok());
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    Bytes log;
    CHECK(mem.read_whole("snap/log", log).is_ok());
    CHECK(log.empty());
    Bytes snapshot;
    CHECK(mem.read_whole("snap/snapshot", snapshot).is_ok());
    CHECK(snapshot.size() > Journal::kSnapshotHeaderBytes + 1);

    const std::uint64_t flip = Journal::kSnapshotHeaderBytes + 1;
    mem.corrupt_durable("snap/snapshot", flip, 0x5Au);
    Bytes damaged;
    CHECK(mem.read_whole("snap/snapshot", damaged).is_ok());
    CHECK(damaged.size() == snapshot.size());
    CHECK(damaged[static_cast<std::size_t>(flip)] != snapshot[static_cast<std::size_t>(flip)]);

    Status st = Store::open(mem, "snap", opts, s);
    if (!st.is_ok()) {
        std::fprintf(stderr, "snapshot open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(s != nullptr);
    CHECK(!s->get("made", "gamma").has_value());

    Bytes still;
    CHECK(mem.read_whole("snap/snapshot", still).is_ok());
    CHECK(still == damaged);
    Bytes kept;
    CHECK(mem.read_whole("snap/aside-snapshot", kept).is_ok());
    CHECK(kept == damaged);
    CHECK(s->close().is_ok());
    std::printf("  PASS test_damaged_snapshot_payload_is_set_aside\n");
}

} // namespace

int main() {
    test_damaged_batch_is_set_aside_and_open_succeeds();
    test_damaged_snapshot_payload_is_set_aside();
    std::printf("store_aside: ALL PASSED (%d assertions)\n", g_checks);
    return 0;
}
