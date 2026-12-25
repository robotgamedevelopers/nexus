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

void expect_log_notice(const RecoveryReport& rep, const std::string& path, std::uint64_t cut_bytes,
                       const char* seq_range) {
    CHECK(rep.notice.find("DAMAGED:") != std::string::npos);
    CHECK(rep.notice.find(path) != std::string::npos);
    CHECK(rep.notice.find("1 whole batch") != std::string::npos);
    CHECK(rep.notice.find(std::to_string(cut_bytes) + " bytes") != std::string::npos);
    CHECK(rep.notice.find(seq_range) != std::string::npos);
}

// Two good batches, then the first payload CRC is flipped. The second frame stays whole.
// Open keeps the prefix (here empty) and the unapplied bytes, and does not apply the hole.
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

    RecoveryReport rep;
    Status st = Store::open(mem, "aside", OpenOptions{}, s, &rep);
    if (!st.is_ok()) {
        std::fprintf(stderr, "open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(s != nullptr);
    CHECK(!s->get("made", "alpha").has_value());
    CHECK(!s->get("made", "beta").has_value());
    CHECK(rep.replayed_batches == 0);
    expect_log_notice(rep, "aside/aside-log-0", damaged.size(), "seq 1 to seq 2");

    Bytes kept;
    CHECK(mem.read_whole("aside/aside-log-0", kept).is_ok());
    CHECK(kept == damaged);
    Bytes live;
    CHECK(mem.read_whole("aside/log", live).is_ok());
    CHECK(live.empty());
    CHECK(s->close().is_ok());
    s.reset();
    RecoveryReport again;
    CHECK(Store::open(mem, "aside", OpenOptions{}, s, &again).is_ok());
    CHECK(again.notice.empty());
    CHECK(!s->get("made", "alpha").has_value());
    Bytes still_aside;
    CHECK(mem.read_whole("aside/aside-log-0", still_aside).is_ok());
    CHECK(still_aside == damaged);
    CHECK(s->close().is_ok());
    std::printf("  PASS test_damaged_batch_is_set_aside_and_open_succeeds\n");
}

// A good prefix, one damaged batch, then a later whole batch: apply the prefix only.
void test_good_prefix_is_applied_and_the_hole_is_not() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "pref", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "a", bytes_of("one")); }).is_ok());
    const std::uint64_t b1 = mem.durable_size("pref/log");
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "b", bytes_of("two")); }).is_ok());
    const std::uint64_t b2 = mem.durable_size("pref/log");
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "c", bytes_of("three")); }).is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    Bytes original;
    CHECK(mem.read_whole("pref/log", original).is_ok());
    CHECK(whole_batch_at(original, 0));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(b1)));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(b2)));
    const std::uint64_t flip = b1 + Journal::kBatchHeaderBytes + 1;
    CHECK(flip < b2);
    mem.corrupt_durable("pref/log", flip, 0xFFu);
    Bytes damaged;
    CHECK(mem.read_whole("pref/log", damaged).is_ok());
    CHECK(whole_batch_at(damaged, 0));
    CHECK(!whole_batch_at(damaged, static_cast<std::size_t>(b1)));
    CHECK(whole_batch_at(damaged, static_cast<std::size_t>(b2)));

    RecoveryReport rep;
    Status st = Store::open(mem, "pref", OpenOptions{}, s, &rep);
    if (!st.is_ok()) {
        std::fprintf(stderr, "prefix open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(s->get("made", "a").has_value());
    CHECK(!s->get("made", "b").has_value());
    CHECK(!s->get("made", "c").has_value());
    CHECK(rep.replayed_batches == 1);
    const std::string aside = "pref/aside-log-" + std::to_string(b1);
    expect_log_notice(rep, aside, damaged.size() - b1, "seq 2 to seq 3");

    Bytes live;
    CHECK(mem.read_whole("pref/log", live).is_ok());
    CHECK(live == Bytes(damaged.begin(), damaged.begin() + static_cast<std::ptrdiff_t>(b1)));
    Bytes kept;
    CHECK(mem.read_whole(aside, kept).is_ok());
    CHECK(kept == Bytes(damaged.begin() + static_cast<std::ptrdiff_t>(b1), damaged.end()));
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "pref", OpenOptions{}, s).is_ok());
    CHECK(s->get("made", "a").has_value());
    CHECK(!s->get("made", "b").has_value());
    CHECK(!s->get("made", "c").has_value());
    CHECK(s->close().is_ok());
    std::printf("  PASS test_good_prefix_is_applied_and_the_hole_is_not\n");
}

// Snapshot payload CRC flipped, log empty: open fails. The snapshot and the log stay where they were.
void test_damaged_snapshot_is_refused() {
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
    const std::uint64_t log_bytes = mem.durable_size("snap/log");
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
    CHECK(!st.is_ok());
    CHECK(s == nullptr);
    CHECK(st.message().find("journal snap:") != std::string::npos);
    CHECK(st.message().find("backup") != std::string::npos);
    CHECK(st.message().find("the snapshot is damaged") != std::string::npos);
    CHECK(st.message().find("not the build") != std::string::npos);

    Bytes still;
    CHECK(mem.read_whole("snap/snapshot", still).is_ok());
    CHECK(still == damaged);
    Bytes log_after;
    CHECK(mem.read_whole("snap/log", log_after).is_ok());
    CHECK(log_after == log);
    CHECK(mem.durable_size("snap/log") == log_bytes);
    Bytes aside;
    CHECK(!mem.read_whole("snap/aside-snapshot", aside).is_ok());
    std::printf("  PASS test_damaged_snapshot_is_refused\n");
}

} // namespace

int main() {
    test_damaged_batch_is_set_aside_and_open_succeeds();
    test_good_prefix_is_applied_and_the_hole_is_not();
    test_damaged_snapshot_is_refused();
    std::printf("store_aside: ALL PASSED (%d assertions)\n", g_checks);
    return 0;
}
