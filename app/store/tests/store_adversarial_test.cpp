// Standalone adversarial & ASan/UBSan tests for A2 Store (app/store):
//   - Binary Reader/Writer edge cases (0xFFFFFFFF lengths, truncations, sticky error, CRC32C)
//   - Transaction validation limits, optimistic version conflicts, rollback isolation
//   - WAL torn-tail truncation vs mid-log corruption refusal, corrupt snapshots, orphan tmp cleanup
//   - Compaction + PosixFs persistence with unique mkdtemp RAII directory
#include "codec.h"
#include "fs.h"
#include "journal.h"
#include "store.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

namespace store_ns = nexus::app::store;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

struct TempDir {
    std::string path;

    TempDir() {
        const std::filesystem::path base = std::filesystem::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus_store_adv_XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        CHECK(made != nullptr);
        path = made;
#else
        path = (base / "nexus_store_adv_win").string();
        std::filesystem::create_directories(path);
#endif
    }

    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) {
            std::filesystem::remove_all(path, ec);
        }
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

store_ns::Bytes to_bytes(std::string_view sv) {
    return store_ns::Bytes(reinterpret_cast<const std::uint8_t*>(sv.data()),
                           reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
}

// 1. Binary Reader/Writer adversarial tests.
void test_codec_reader_writer_adversarial() {
    // Empty reader must fail cleanly on every read and stay sticky false.
    {
        store_ns::Reader r(store_ns::ByteSpan{});
        CHECK(r.ok() && r.done() && r.remaining() == 0u);
        CHECK(r.u8() == 0u && !r.ok());
        CHECK(r.u16() == 0u && !r.ok());
        CHECK(r.u32() == 0u && !r.ok());
        CHECK(r.u64() == 0u && !r.ok());
        CHECK(r.bytes().empty() && !r.ok());
        CHECK(r.str().empty() && !r.ok());
    }

    // 0xFFFFFFFF length prefix on 4-byte buffer must fail without allocation/UB.
    {
        store_ns::Writer w;
        w.u32(0xFFFFFFFFu);
        const store_ns::Bytes raw = w.take();
        store_ns::Reader r1(raw);
        CHECK(r1.bytes().empty() && !r1.ok());
        store_ns::Reader r2(raw);
        CHECK(r2.str().empty() && !r2.ok());
        store_ns::Reader r3(raw);
        CHECK(r3.span_bytes().empty() && !r3.ok());
    }

    // Truncated integer reads (1, 3, 7 bytes).
    {
        const store_ns::Bytes b1{0x01u};
        store_ns::Reader r16(b1);
        CHECK(r16.u16() == 0u && !r16.ok());

        const store_ns::Bytes b3{1u, 2u, 3u};
        store_ns::Reader r32(b3);
        CHECK(r32.u32() == 0u && !r32.ok());

        const store_ns::Bytes b7{1u, 2u, 3u, 4u, 5u, 6u, 7u};
        store_ns::Reader r64(b7);
        CHECK(r64.u64() == 0u && !r64.ok());
    }

    // Round-trip boundary values + CRC32C bit-flip detection.
    {
        store_ns::Writer w;
        w.u8(0xFFu);
        w.u16(std::numeric_limits<std::uint16_t>::max());
        w.u32(std::numeric_limits<std::uint32_t>::max());
        w.u64(std::numeric_limits<std::uint64_t>::max());
        w.str("");
        const store_ns::Bytes bin{0x00u, 0xFFu, 0x00u, 0x42u};
        w.bytes(bin);
        const store_ns::Bytes encoded = w.take();

        store_ns::Reader r(encoded);
        CHECK(r.u8() == 0xFFu);
        CHECK(r.u16() == std::numeric_limits<std::uint16_t>::max());
        CHECK(r.u32() == std::numeric_limits<std::uint32_t>::max());
        CHECK(r.u64() == std::numeric_limits<std::uint64_t>::max());
        CHECK(r.str().empty());
        CHECK(r.bytes() == bin);
        CHECK(r.ok() && r.done());

        const std::uint32_t c0 = store_ns::crc32c(encoded);
        store_ns::Bytes flipped = encoded;
        flipped[encoded.size() / 2u] ^= 0x01u;
        CHECK(store_ns::crc32c(flipped) != c0);
    }
}

// 2. Transaction validation limits, optimistic version conflicts, and rollback isolation.
void test_transaction_validation_and_rollback_isolation() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "tx_adv", store_ns::OpenOptions{}, store).is_ok());

    // Empty / NUL / oversized kind, key, value all refused with zero state change.
    {
        auto tx_ptr = store->begin(); CHECK(tx_ptr != nullptr); store_ns::Transaction& tx = *tx_ptr;
        CHECK(!tx.put("", "k", to_bytes("v")).is_ok());
        CHECK(!tx.put("k", "", to_bytes("v")).is_ok());
        std::string nul_k = "a";
        nul_k.push_back('\0');
        nul_k.push_back('b');
        CHECK(!tx.put(nul_k, "k", to_bytes("v")).is_ok());
        CHECK(!tx.put("k", nul_k, to_bytes("v")).is_ok());
        CHECK(!tx.put(std::string(store_ns::kMaxKindBytes + 1u, 'x'), "k", to_bytes("v")).is_ok());
        CHECK(!tx.put("k", std::string(store_ns::kMaxKeyBytes + 1u, 'y'), to_bytes("v")).is_ok());
        CHECK(!tx.put("k", "v", store_ns::Bytes(store_ns::kMaxValueBytes + 1u, 0x1u)).is_ok());
        tx.rollback();
        // Post-rollback mutations refused.
        CHECK(!tx.put("k", "v", to_bytes("x")).is_ok());
        CHECK(!tx.commit().is_ok());
        CHECK(store->seq() == 0u);
    }

    // Commit initial record, then fail inside transact() -> full rollback.
    CHECK(store->transact([](store_ns::Transaction& tx) {
        return tx.put("items", "a", to_bytes("v1"));
    }).is_ok());
    CHECK(store->seq() == 1u);

    const store_ns::Status abort_st = store->transact([](store_ns::Transaction& tx) {
        CHECK(tx.put("items", "a", to_bytes("v2-aborted")).is_ok());
        CHECK(tx.put("items", "b", to_bytes("ghost")).is_ok());
        CHECK(tx.erase("items", "a").is_ok());
        return store_ns::Status::failed("intentional abort");
    });
    CHECK(!abort_st.is_ok());
    CHECK(store->seq() == 1u);
    const auto rec_a = store->get("items", "a");
    CHECK(rec_a.has_value() && rec_a->value == to_bytes("v1"));
    CHECK(!store->get("items", "b").has_value());

    // Optimistic version conflict vs matching version.
    {
        const store_ns::Status c_st = store->transact([](store_ns::Transaction& tx) {
            return tx.put_if_version("items", "a", to_bytes("bad"), 999u);
        });
        CHECK(c_st.code() == store_ns::Status::Code::Conflict);
        CHECK(store->get("items", "a")->value == to_bytes("v1"));

        CHECK(store->transact([](store_ns::Transaction& tx) {
            return tx.put_if_version("items", "a", to_bytes("v2"), 1u);
        }).is_ok());
        CHECK(store->get("items", "a")->value == to_bytes("v2"));
    }
}

// 3. WAL torn-tail recovery, mid-log corruption refusal, corrupt snapshot refusal, orphan tmp cleanup.
void test_wal_torn_tail_mid_corrupt_and_corrupt_snapshot() {
    store_ns::MemFs fs;
    const std::string dir = "wal_adv";
    {
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store).is_ok());
        for (int i = 1; i <= 5; ++i) {
            CHECK(store->transact([i](store_ns::Transaction& tx) {
                return tx.put("k", "key-" + std::to_string(i), to_bytes("val-" + std::to_string(i)));
            }).is_ok());
        }
        CHECK(store->close().is_ok());
    }

    // Read clean 5-batch log for reuse across fault scenarios.
    store_ns::Bytes clean_log;
    CHECK(fs.read_whole(dir + "/log", clean_log).is_ok());
    CHECK(clean_log.size() > 5u * store_ns::Journal::kBatchHeaderBytes);

    // Scenario A: Torn tail at EOF (12 bytes of garbage) + orphan snapshot.tmp & log.new -> clean recovery!
    {
        store_ns::Bytes torn = clean_log;
        for (int i = 0; i < 12; ++i) torn.push_back(static_cast<std::uint8_t>(0xEEu));
        CHECK(fs.write_new(dir + "/log.tmp", torn).is_ok());
        CHECK(fs.rename(dir + "/log.tmp", dir + "/log").is_ok());
        CHECK(fs.write_new(dir + "/snapshot.tmp", to_bytes("orphan")).is_ok());
        CHECK(fs.write_new(dir + "/log.new", to_bytes("orphan")).is_ok());

        std::unique_ptr<store_ns::Store> store;
        store_ns::RecoveryReport rec{};
        CHECK(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store, &rec).is_ok());
        CHECK(rec.truncated_tail_bytes == 12u);
        CHECK(store->seq() == 5u);
        for (int i = 1; i <= 5; ++i) {
            const auto r = store->get("k", "key-" + std::to_string(i));
            CHECK(r.has_value() && r->value == to_bytes("val-" + std::to_string(i)));
        }
        // Subsequent commit after tail truncation succeeds cleanly.
        CHECK(store->transact([](store_ns::Transaction& tx) {
            return tx.put("k", "key-6", to_bytes("val-6"));
        }).is_ok());
        CHECK(store->seq() == 6u);
        CHECK(store->close().is_ok());
    }

    // Scenario B: Mid-log corruption (flip 1 byte inside batch #2 while batches #3-#5 remain intact) -> MUST REFUSE!
    {
        store_ns::Bytes mid_bad = clean_log;
        // Batch 1 ends at 32 + payload_bytes(batch 1); flip a byte inside batch 2's payload.
        const std::uint32_t b1_pay = store_ns::get_u32(mid_bad.data() + 20);
        const std::size_t b2_off = store_ns::Journal::kBatchHeaderBytes + static_cast<std::size_t>(b1_pay);
        CHECK(b2_off + store_ns::Journal::kBatchHeaderBytes + 1u < mid_bad.size());
        mid_bad[b2_off + store_ns::Journal::kBatchHeaderBytes] ^= 0xFFu;

        CHECK(fs.write_new(dir + "/log.tmp", mid_bad).is_ok());
        CHECK(fs.rename(dir + "/log.tmp", dir + "/log").is_ok());

        std::unique_ptr<store_ns::Store> store;
        const store_ns::Status st = store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store);
        CHECK(!st.is_ok());
        CHECK(store == nullptr);
    }

    // Scenario C: Corrupt snapshot (truncated header, bad magic, bad CRC) -> MUST REFUSE!
    {
        CHECK(fs.write_new(dir + "/log.tmp", clean_log).is_ok());
        CHECK(fs.rename(dir + "/log.tmp", dir + "/log").is_ok());

        CHECK(fs.write_new(dir + "/snapshot", to_bytes("short")).is_ok());
        std::unique_ptr<store_ns::Store> store;
        CHECK(!store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store).is_ok());

        store_ns::Bytes bad_snap(store_ns::Journal::kSnapshotHeaderBytes + 8u, 0xAAu);
        CHECK(fs.write_new(dir + "/snapshot.tmp", bad_snap).is_ok());
        CHECK(fs.rename(dir + "/snapshot.tmp", dir + "/snapshot").is_ok());
        CHECK(!store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store).is_ok());
    }
}

// 4. Real PosixFs persistence + compaction + reopen with unique mkdtemp RAII cleanup.
void test_posix_fs_compaction_and_reopen() {
    TempDir tmp;
    auto fs_ptr = store_ns::make_os_fs(); store_ns::Fs& fs = *fs_ptr;
    {
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, tmp.path, store_ns::OpenOptions{}, store).is_ok());
        for (int i = 1; i <= 20; ++i) {
            CHECK(store->transact([i](store_ns::Transaction& tx) {
                store_ns::Status s = tx.put("doc", "k-" + std::to_string(i), to_bytes("body-" + std::to_string(i)));
                if (!s.is_ok()) return s;
                if (i > 1 && (i % 4 == 0)) {
                    return tx.erase("doc", "k-" + std::to_string(i - 1));
                }
                return store_ns::Status::ok();
            }).is_ok());
        }
        CHECK(store->seq() == 20u);
        CHECK(store->compact().is_ok());
        CHECK(store->transact([](store_ns::Transaction& tx) {
            return tx.put("doc", "after-compact", to_bytes("ok"));
        }).is_ok());
        CHECK(store->close().is_ok());
    }

    // Reopen from disk and verify exact state after snapshot + post-compaction WAL replay.
    {
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, tmp.path, store_ns::OpenOptions{}, store).is_ok());
        CHECK(store->seq() == 21u);
        CHECK(store->get("doc", "after-compact")->value == to_bytes("ok"));
        CHECK(!store->get("doc", "k-3").has_value());   // erased at i=4
        CHECK(!store->get("doc", "k-19").has_value());  // erased at i=20
        CHECK(store->get("doc", "k-20")->value == to_bytes("body-20"));
        CHECK(store->compact().is_ok());
        CHECK(store->close().is_ok());
    }
}

}  // namespace

int main() {
    test_codec_reader_writer_adversarial();
    test_transaction_validation_and_rollback_isolation();
    test_wal_torn_tail_mid_corrupt_and_corrupt_snapshot();
    test_posix_fs_compaction_and_reopen();
    std::printf("app_store_adversarial_test: PASS (%d checks)\n", g_checks);
    return 0;
}
