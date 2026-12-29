#include "store.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::store;

std::atomic<int> g_checks{0};

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                      \
    do {                                                 \
        g_checks.fetch_add(1, std::memory_order_relaxed);\
        if (!(expr)) {                                   \
            fail_at(#expr, __LINE__);                    \
        }                                                \
    } while (false)

Bytes bytes_of(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

std::string str_of(const Bytes& b) {
    return std::string(b.begin(), b.end());
}

// Sentence for a last committed frame that is present and whose payload CRC failed.
std::string committed_tail_sentence(const std::string& dir, const std::string& aside, std::uint64_t cut_bytes,
                                    std::uint64_t seq) {
    return "nexus-server: store " + dir +
           ": DAMAGED: saved changes seq " + std::to_string(seq) +
           " could not be read and are not in use, and the store goes on from seq " + std::to_string(seq - 1) +
           ", numbered from " + std::to_string(seq + 1) + "; " +
           std::to_string(cut_bytes) + " bytes are kept in " + dir + "/" + aside;
}


void test_retention_budget_after_reopen() {
    MemFs mem;
    OpenOptions opts;
    opts.max_history_bytes = 10;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "retained", opts, s).is_ok());
    CHECK(s->transact([](Transaction& tx) {
        auto st = tx.put("k", "a", bytes_of("1"));
        return st.is_ok() ? tx.put("k", "b", bytes_of("2")) : st;
    }).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("k", "c", bytes_of("34")); }).is_ok());
    CHECK(s->history().size() == 3); // 3 + 3 + 4 bytes, exactly at budget
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "retained", opts, s).is_ok());
    // An erase costs two bytes. Restore the byte tally and evict both entries of tx 1.
    CHECK(s->transact([](Transaction& tx) { return tx.erase("k", "b"); }).is_ok());
    CHECK(s->history_floor_seq() == 2 && s->history().size() == 2);
    std::optional<Record> rec;
    CHECK(s->get_at("k", "b", 2, rec).is_ok() && rec && rec->value == bytes_of("2"));
    CHECK(s->get_at("k", "b", 3, rec).is_ok() && !rec);
    CHECK(s->transact([](Transaction& tx) { return tx.put("k", "d", bytes_of("56")); }).is_ok());
    CHECK(s->history().size() == 3); // 4 + 2 + 4 fits after removing the full split tx
    CHECK(s->close().is_ok());
}

void test_list_ordered_overlay() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
    auto seed = s->begin();
    for (const char* key : {"p0", "p2", "p4", "p6", "q0"}) {
        CHECK(seed->put("outbox", key, bytes_of("old")).is_ok());
    }
    CHECK(seed->commit().is_ok());

    auto tx = s->begin();
    CHECK(tx->list("outbox", "p").size() == 4);
    CHECK(tx->put("before", "p1", {}).is_ok());
    CHECK(tx->erase("outbox", "q0").is_ok());
    CHECK(tx->put("zz", "p9", {}).is_ok());
    CHECK(tx->list("outbox", "p").size() == 4);
    CHECK(tx->put("outbox", "p1", bytes_of("added")).is_ok());
    CHECK(tx->erase("outbox", "p2").is_ok());
    CHECK(tx->erase("outbox", "p3").is_ok());
    CHECK(tx->put("outbox", "p4", bytes_of("updated")).is_ok());
    const auto rows = tx->list("outbox", "p");
    CHECK(rows.size() == 4);
    CHECK(rows[0].key == "p0" && rows[0].version == 1);
    CHECK(rows[1].key == "p1" && rows[1].version == 2 && str_of(rows[1].value) == "added");
    CHECK(rows[2].key == "p4" && rows[2].version == 2 && str_of(rows[2].value) == "updated");
    CHECK(rows[3].key == "p6" && rows[3].version == 1);
    CHECK(tx->list("outbox").size() == 4);
    CHECK(tx->list("outbox", "q").empty());
    CHECK(tx->list("outbox", "r").empty());
    CHECK(tx->list("zz").size() == 1);
    tx->rollback();
    CHECK(tx->list("outbox").size() == 5);
}

void test_watch_cursor_transaction_boundaries() {
    MemFs mem;
    OpenOptions opts;
    opts.max_history_entries = 9;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "delta", opts, s).is_ok());
    for (int i = 1; i <= 6; ++i) {
        CHECK(s->transact([&](Transaction& tx) {
            CHECK(tx.put("tab", "a", bytes_of(std::to_string(i))).is_ok());
            CHECK(tx.put("tab", "b", bytes_of("b")).is_ok());
            return tx.put("tab", "c", bytes_of("c"));
        }).is_ok());
    }
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    CHECK(Store::open(mem, "delta", opts, s).is_ok());
    CHECK(s->history_floor_seq() == 4);
    std::vector<WatchEvent> events;
    CHECK(s->poll_watches(2, events).code() == Status::Code::NotFound);
    CHECK(s->poll_watches(3, events).is_ok() && events.size() == 9);
    CHECK(s->poll_watches(4, events).is_ok() && events.size() == 6);
    CHECK(events[0].tx_seq == 5 && events[2].tx_seq == 5 && events[3].tx_seq == 6);
    CHECK(s->poll_watches(5, events, WatchFilter{"tab", "a"}).is_ok());
    CHECK(events.size() == 1 && events.front().tx_seq == 6 && str_of(events.front().value) == "6");
    CHECK(s->poll_watches(6, events).is_ok() && events.empty());
    CHECK(s->transact([](Transaction& tx) { return tx.erase("tab", "a"); }).is_ok());
    CHECK(s->poll_watches(6, events).is_ok());
    CHECK(events.size() == 1 && events.front().op == HistoryOp::Erase && events.front().tx_seq == 7);
}

void test_codec_and_crc32c() {
    // Standard Castagnoli CRC-32C check vector ("123456789" -> 0xE3069283).
    const std::string vec = "123456789";
    const auto span_vec = ByteSpan(reinterpret_cast<const std::uint8_t*>(vec.data()), vec.size());
    CHECK(crc32c(span_vec) == 0xE3069283u);

    Writer w;
    w.u8(0xABu);
    w.u16(0x1234u);
    w.u32(0xDEADBEEFu);
    w.u64(0x0123456789ABCDEFULL);
    w.str("hello-a2");
    const Bytes encoded = w.take();

    Reader r(encoded);
    CHECK(r.u8() == 0xABu);
    CHECK(r.u16() == 0x1234u);
    CHECK(r.u32() == 0xDEADBEEFu);
    CHECK(r.u64() == 0x0123456789ABCDEFULL);
    CHECK(r.str() == "hello-a2");
    CHECK(r.ok());
    CHECK(r.done());

    // Empty values still consume length prefixes. Preserve embedded zeros and the final field.
    Writer fields;
    fields.bytes({});
    fields.str({});
    fields.bytes(Bytes{0, 0xff, 0});
    fields.str(std::string("a\0b", 3));
    fields.bytes({});
    fields.u16(0x1234);
    const Bytes data = fields.take();
    const Bytes expected{
        0, 0, 0, 0, 0, 0, 0, 0,
        3, 0, 0, 0, 0, 0xff, 0,
        3, 0, 0, 0, 'a', 0, 'b',
        0, 0, 0, 0, 0x34, 0x12};
    CHECK(data == expected);
    Reader values(data);
    CHECK(values.bytes().empty());
    CHECK(values.str().empty());
    CHECK(values.bytes() == Bytes({0, 0xff, 0}));
    CHECK(values.str() == std::string("a\0b", 3));
    CHECK(values.span_bytes().empty());
    CHECK(values.ok() && !values.done() && values.remaining() == 2);
    CHECK(values.u16() == 0x1234);
    CHECK(values.ok() && values.done());

    // An incomplete payload differs from an encoded empty value. Failure stays latched.
    Reader short_field(ByteSpan(data).subspan(8, 6));
    CHECK(short_field.bytes().empty());
    CHECK(!short_field.ok() && short_field.remaining() == 2);
    CHECK(short_field.u16() == 0);
    CHECK(!short_field.ok() && short_field.remaining() == 2);

    // Past-end read latches ok() = false cleanly.
    CHECK(r.u8() == 0);
    CHECK(!r.ok());
    std::printf("  PASS test_codec_and_crc32c\n");
}

void test_multi_record_atomic_transaction() {
    MemFs mem;
    std::unique_ptr<Store> s;
    OpenOptions opts;
    CHECK(Store::open(mem, "store", opts, s).is_ok());

    auto tx = s->begin();
    CHECK(tx->put("cards", "card-1", bytes_of("ready")).is_ok());
    CHECK(tx->put("cards", "card-2", bytes_of("draft")).is_ok());
    CHECK(tx->put("audit", "ev-1", bytes_of("created")).is_ok());

    // Read-your-own-writes inside the uncommitted transaction.
    auto staged_card = tx->get("cards", "card-1");
    CHECK(staged_card.has_value() && str_of(staged_card->value) == "ready");
    CHECK(tx->list("cards", "card-").size() == 2);

    // Uncommitted writes are invisible outside the transaction.
    CHECK(!s->get("cards", "card-1").has_value());
    CHECK(s->seq() == 0);

    std::uint64_t commit_seq = 0;
    CHECK(tx->commit(&commit_seq).is_ok());
    CHECK(commit_seq == 1);
    CHECK(s->seq() == 1);

    // Double commit must be refused cleanly.
    CHECK(tx->commit().code() == Status::Code::Refused);

    // All three records became visible with matching monotonic version = 1.
    auto r1 = s->get("cards", "card-1");
    auto r2 = s->get("cards", "card-2");
    auto r3 = s->get("audit", "ev-1");
    CHECK(r1.has_value() && r1->version == 1 && str_of(r1->value) == "ready");
    CHECK(r2.has_value() && r2->version == 1 && str_of(r2->value) == "draft");
    CHECK(r3.has_value() && r3->version == 1 && str_of(r3->value) == "created");

    // Empty transaction succeeds without advancing seq.
    auto empty_tx = s->begin();
    std::uint64_t empty_seq = 0;
    CHECK(empty_tx->commit(&empty_seq).is_ok());
    CHECK(empty_seq == 1);
    CHECK(s->seq() == 1);

    // Mixed put + erase across multiple tables commits atomically in seq 2.
    CHECK(s->transact([&](Transaction& t) {
        CHECK(t.put("cards", "card-1", bytes_of("landed")).is_ok());
        CHECK(t.erase("cards", "card-2").is_ok());
        CHECK(!t.get("cards", "card-2").has_value());
        return Status::ok();
    }, &commit_seq).is_ok());
    CHECK(commit_seq == 2);
    CHECK(str_of(s->get("cards", "card-1")->value) == "landed");
    CHECK(!s->get("cards", "card-2").has_value());
    std::printf("  PASS test_multi_record_atomic_transaction\n");
}

void test_prefix_list_overlay() {
    MemFs mem;
    std::unique_ptr<Store> s;
    OpenOptions opts;
    CHECK(Store::open(mem, "store", opts, s).is_ok());
    auto seed = s->begin();
    CHECK(seed->put("cards", "p3", bytes_of("remove")).is_ok());
    CHECK(seed->put("cards", "p2", bytes_of("old")).is_ok());
    CHECK(seed->put("cards", "p", bytes_of("keep")).is_ok());
    CHECK(seed->put("cards", "q", bytes_of("outside")).is_ok());
    CHECK(seed->commit().is_ok());

    auto tx = s->begin();
    CHECK(tx->put("cards", "p3", bytes_of("temporary")).is_ok());
    CHECK(tx->erase("cards", "p3").is_ok());
    CHECK(tx->erase("cards", "p2").is_ok());
    CHECK(tx->put("cards", "p2", bytes_of("new")).is_ok());
    CHECK(tx->put("cards", "p10", bytes_of("insert")).is_ok());
    CHECK(tx->put("audit", "p1", bytes_of("other kind")).is_ok());
    CHECK(tx->put("cards", "ap", bytes_of("other prefix")).is_ok());

    const auto check_overlay = [](const std::vector<Record>& rows) {
        CHECK(rows.size() == 3);
        CHECK(rows[0].key == "p" && rows[0].version == 1 && str_of(rows[0].value) == "keep");
        CHECK(rows[1].key == "p10" && rows[1].version == 2 && str_of(rows[1].value) == "insert");
        CHECK(rows[2].key == "p2" && rows[2].version == 2 && str_of(rows[2].value) == "new");
    };
    check_overlay(tx->list("cards", "p"));
    const auto before = s->list("cards", "p");
    CHECK(before.size() == 3 && before[1].key == "p2" && str_of(before[1].value) == "old");
    CHECK(before[2].key == "p3");
    CHECK(tx->commit().is_ok());
    check_overlay(s->list("cards", "p"));
    std::printf("  PASS test_prefix_list_overlay\n");
}

void test_transact_callback_refusal() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) {
        return tx.put("cards", "original", bytes_of("ready"));
    }).is_ok());
    const auto before = s->seq();
    const auto bytes = s->log_bytes();
    int notifications = 0;
    const auto watcher = s->watch({}, [&](const WatchBatch&) { ++notifications; });
    const auto status = s->transact([](Transaction& tx) {
        CHECK(tx.erase("cards", "original").is_ok());
        CHECK(tx.put("cards", "replacement", bytes_of("draft")).is_ok());
        CHECK(!tx.get("cards", "original"));
        CHECK(tx.get("cards", "replacement"));
        return Status::refused("draft rejected");
    });
    CHECK(status.code() == Status::Code::Refused && status.message() == "draft rejected");
    CHECK(notifications == 0);
    s->unwatch(watcher);
    const auto check_original = [&] {
        CHECK(s->seq() == before && s->log_bytes() == bytes);
        CHECK(s->history().size() == 1);
        const auto original = s->get("cards", "original");
        CHECK(original && original->value == bytes_of("ready"));
        CHECK(!s->get("cards", "replacement"));
    };
    check_original();
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
    check_original();
    std::printf("  PASS test_transact_callback_refusal\n");
}

void test_optimistic_cas_and_rollback() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());

    // put_if_version(expected=0) creates missing key; expected=1 conflicts.
    {
        auto tx = s->begin();
        CHECK(tx->put_if_version("kv", "a", bytes_of("v1"), 1).is_ok());
        Status st = tx->commit();
        CHECK(st.code() == Status::Code::Conflict);
        CHECK(!s->get("kv", "a").has_value());
        CHECK(s->seq() == 0);
    }

    {
        auto tx = s->begin();
        CHECK(tx->put_if_version("kv", "a", bytes_of("v1"), 0).is_ok());
        CHECK(tx->put_if_version("kv", "b", bytes_of("v1"), 0).is_ok());
        CHECK(tx->commit().is_ok());
        CHECK(s->seq() == 1);
    }

    // Multi-record CAS fails whole transaction if ONE precondition mismatches.
    {
        auto tx = s->begin();
        CHECK(tx->put_if_version("kv", "a", bytes_of("v2"), 1).is_ok());
        CHECK(tx->erase_if_version("kv", "b", 99).is_ok()); // stale version!
        Status st = tx->commit();
        CHECK(st.code() == Status::Code::Conflict);
        CHECK(s->seq() == 1);
        CHECK(str_of(s->get("kv", "a")->value) == "v1");
        CHECK(str_of(s->get("kv", "b")->value) == "v1");
    }

    // Rollback discards staged work cleanly.
    {
        auto tx = s->begin();
        CHECK(tx->put("kv", "a", bytes_of("discarded")).is_ok());
        tx->rollback();
        CHECK(tx->commit().code() == Status::Code::Refused);
        CHECK(str_of(s->get("kv", "a")->value) == "v1");
    }
    std::printf("  PASS test_optimistic_cas_and_rollback\n");
}

void test_stale_cas_after_recreate() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
    const auto create = [](Transaction& tx) {
        return tx.put_if_version("kv", "a", bytes_of("same"), 0);
    };
    CHECK(s->transact(create).is_ok());
    const auto original = s->get("kv", "a");
    CHECK(original.has_value());
    {
        auto pending = s->begin();
        CHECK(pending->put_if_version("kv", "a", bytes_of("stale"), original->version).is_ok());
        CHECK(pending->put("kv", "other", bytes_of("partial")).is_ok());
        CHECK(s->transact([&](Transaction& tx) {
            return tx.erase_if_version("kv", "a", original->version);
        }).is_ok());
        CHECK(s->transact(create).is_ok());
        CHECK(pending->commit().code() == Status::Code::Conflict);
        CHECK(!s->get("kv", "other").has_value());
        CHECK(s->seq() == 3);
    }

    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
    CHECK(s->transact([&](Transaction& tx) {
        return tx.erase_if_version("kv", "a", original->version);
    }).code() == Status::Code::Conflict);
    const auto current = s->get("kv", "a");
    CHECK(current.has_value() && current->version == 3 && current->value == original->value);
    CHECK(s->seq() == 3);
    CHECK(s->transact([&](Transaction& tx) {
        return tx.erase_if_version("kv", "a", current->version);
    }).is_ok());
    CHECK(!s->get("kv", "a").has_value());
    std::printf("  PASS test_stale_cas_after_recreate\n");
}

void test_torn_tail_crash_recovery() {
    // Wrap MemFs to crash during uncommitted batch #2 append before sync, leaving torn bytes at tail.
    class TearFs : public Fs {
    public:
        explicit TearFs(MemFs& inner, std::uint64_t keep_bytes, MemFs::TailFate fate)
            : inner_(inner), keep_(keep_bytes), fate_(fate) {}
        Status make_dir(const std::string& d) override { return inner_.make_dir(d); }
        Status list(const std::string& d, std::vector<std::string>& n) override { return inner_.list(d, n); }
        Status read_whole(const std::string& p, Bytes& o) override { return inner_.read_whole(p, o); }
        Status write_new(const std::string& p, ByteSpan d) override { return inner_.write_new(p, d); }
        Status rename(const std::string& f, const std::string& t) override { return inner_.rename(f, t); }
        Status remove(const std::string& p) override { return inner_.remove(p); }
        Status sync_dir(const std::string& d) override { return inner_.sync_dir(d); }
        Status truncate_and_sync(const std::string& p, std::uint64_t b) override {
            if (!arm_) return Status::failed("dead after crash");
            return inner_.truncate_and_sync(p, b);
        }
        Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override { return inner_.lock(d, m, o); }
        Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override { return inner_.adopt_lock(d, fd, o); }
        Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* sz) override {
            std::unique_ptr<AppendFile> base;
            Status st = inner_.open_append(p, base, sz);
            if (!st.is_ok()) return st;
            o = std::make_unique<TearAppend>(*this, std::move(base));
            return Status::ok();
        }
    private:
        struct TearAppend : AppendFile {
            TearAppend(TearFs& tf, std::unique_ptr<AppendFile> b) : tf_(tf), b_(std::move(b)) {}
            Status size(std::uint64_t& bytes) const override { return b_->size(bytes); }
            Status append(ByteSpan d) override {
                Status s = b_->append(d);
                if (s.is_ok() && tf_.arm_) {
                    tf_.arm_ = false;
                    MemFs::CrashPlan cp;
                    cp.tail_fate = tf_.fate_;
                    cp.keep_unsynced_bytes = tf_.keep_;
                    cp.corrupt_offset_from_durable = tf_.keep_ > 2 ? tf_.keep_ - 2 : 0;
                    tf_.inner_.crash(cp);
                    return Status::failed("crash mid-write");
                }
                return s;
            }
            Status sync() override { return b_->sync(); }
            TearFs& tf_;
            std::unique_ptr<AppendFile> b_;
        };
        MemFs& inner_;
        std::uint64_t keep_;
        MemFs::TailFate fate_;
        bool arm_ = true;
    };

    for (auto [keep, fate] : std::vector<std::pair<std::uint64_t, MemFs::TailFate>>{
             {12u, MemFs::TailFate::KeepTornPrefix},   // torn partial header (< 32 bytes)
             {40u, MemFs::TailFate::KeepTornPrefix},   // complete header, truncated payload
             {200u, MemFs::TailFate::CorruptTornTail}, // full size reached, damaged tail byte
         }) {
        MemFs mem;
        {
            std::unique_ptr<Store> s;
            CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
            CHECK(s->transact([](Transaction& tx) {
                CHECK(tx.put("t", "k1", bytes_of("one-a")).is_ok());
                CHECK(tx.put("t", "k2", bytes_of("one-b")).is_ok());
                return Status::ok();
            }).is_ok());
            CHECK(s->close().is_ok());
        }
        const auto prefix_bytes = mem.durable_size("store/log");
        TearFs tfs(mem, keep, fate);
        std::unique_ptr<Store> s;
        CHECK(Store::open(tfs, "store", OpenOptions{}, s).is_ok());
        const auto st = s->transact([](Transaction& tx) {
            CHECK(tx.put("t", "k1", bytes_of("two-a")).is_ok());
            CHECK(tx.put("t", "k2", bytes_of("two-b")).is_ok());
            return Status::ok();
        });
        CHECK(!st.is_ok());
        s->abandon_lock_for_test();
        s.reset();

        const auto torn_bytes = mem.durable_size("store/log");
        CHECK(torn_bytes > prefix_bytes);
        RecoveryReport rep;
        CHECK(Store::open(mem, "store", OpenOptions{}, s, &rep).is_ok());
        CHECK(rep.recovered_seq == 1);
        CHECK(rep.truncated_tail_bytes == torn_bytes - prefix_bytes);
        CHECK(mem.durable_size("store/log") == prefix_bytes);
        CHECK(str_of(s->get("t", "k1")->value) == "one-a");
        CHECK(str_of(s->get("t", "k2")->value) == "one-b");

        // Append on the handle that repaired the log. A fresh handle could mask a stale offset.
        CHECK(s->transact([](Transaction& tx) {
            CHECK(tx.put("t", "k2", bytes_of("replacement")).is_ok());
            return tx.put("t", "k3", bytes_of("after-recovery"));
        }).is_ok());
        CHECK(s->seq() == 2);
        s->abandon_lock_for_test();
        s.reset();
        mem.clean_reboot();

        RecoveryReport replay;
        CHECK(Store::open(mem, "store", OpenOptions{}, s, &replay).is_ok());
        CHECK(replay.truncated_tail_bytes == 0);
        CHECK(replay.recovered_seq == 2);
        CHECK(replay.replayed_batches == 2);
        CHECK(str_of(s->get("t", "k1")->value) == "one-a");
        CHECK(str_of(s->get("t", "k2")->value) == "replacement");
        CHECK(str_of(s->get("t", "k3")->value) == "after-recovery");
        CHECK(s->close().is_ok());
    }
    std::printf("  PASS test_torn_tail_crash_recovery\n");
}


void test_torn_tail_with_embedded_valid_frame_h4() {
    // Obtain a real, valid TXB2 batch frame with seq = 2 (as an untrusted value/bus message could embed).
    Bytes embedded_frame;
    {
        MemFs donor;
        std::unique_ptr<Store> ds;
        CHECK(Store::open(donor, "donor", OpenOptions{}, ds).is_ok());
        CHECK(ds->transact([](Transaction& tx) { return tx.put("m", "a", bytes_of("first")); }).is_ok());
        const std::uint64_t b1_end = donor.durable_size("donor/log");
        CHECK(ds->transact([](Transaction& tx) { return tx.put("m", "b", bytes_of("second")); }).is_ok());
        CHECK(ds->close().is_ok());
        Bytes full_donor;
        CHECK(donor.read_whole("donor/log", full_donor).is_ok());
        CHECK(full_donor.size() > b1_end);
        embedded_frame.assign(full_donor.begin() + static_cast<std::ptrdiff_t>(b1_end), full_donor.end());
    }

    Bytes planted_val = bytes_of("prefix-");
    planted_val.insert(planted_val.end(), embedded_frame.begin(), embedded_frame.end());
    const Bytes suffix = bytes_of("-trailing-payload-bytes-0123456789abcdefghijklmnopqrstuvwxyz");
    planted_val.insert(planted_val.end(), suffix.begin(), suffix.end());

    // Prepare a clean 2-batch log so we know exact offsets of batch #1 and batch #2.
    Bytes clean_b1_log;
    Bytes clean_b1_b2_log;
    {
        MemFs base;
        std::unique_ptr<Store> s;
        CHECK(Store::open(base, "s", OpenOptions{}, s).is_ok());
        CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k1", bytes_of("safe")); }).is_ok());
        CHECK(base.read_whole("s/log", clean_b1_log).is_ok());
        CHECK(s->transact([&](Transaction& tx) { return tx.put("t", "k2", planted_val); }).is_ok());
        CHECK(base.read_whole("s/log", clean_b1_b2_log).is_ok());
        CHECK(s->close().is_ok());
    }
    const std::size_t b1_len = clean_b1_log.size();
    const std::size_t b2_len = clean_b1_b2_log.size() - b1_len;
    CHECK(b2_len > embedded_frame.size() + 40);

    auto run_case = [&](const char* label, Bytes torn_log) {
        MemFs mem;
        CHECK(mem.make_dir("s").is_ok());
        CHECK(mem.write_new("s/log", torn_log).is_ok());
        CHECK(mem.sync_dir("s").is_ok());
        std::unique_ptr<Store> s;
        RecoveryReport rep;
        Status st = Store::open(mem, "s", OpenOptions{}, s, &rep);
        if (!st.is_ok()) {
            std::fprintf(stderr, "H4 case %s failed: %s\n", label, st.message().c_str());
        }
        CHECK(st.is_ok());
        CHECK(s != nullptr);
        CHECK(rep.recovered_seq == 1);
        CHECK(rep.truncated_tail_bytes == torn_log.size() - b1_len);
        CHECK(str_of(s->get("t", "k1")->value) == "safe");
        CHECK(!s->get("t", "k2").has_value());
        CHECK(s->close().is_ok());
    };

    // Case A: valid batch #2 header, payload truncated right after the embedded TXB2 frame.
    {
        Bytes torn(clean_b1_b2_log.begin(), clean_b1_b2_log.end() - 20);
        run_case("truncated-payload-with-embedded-TXB2", std::move(torn));
    }

    // Case B: valid batch #2 header, full payload to EOF with corrupt trailing byte (CRC mismatch).
    {
        Bytes torn = clean_b1_b2_log;
        torn.back() ^= 0x55u;
        run_case("corrupt-crc-at-eof-with-embedded-TXB2", std::move(torn));
    }

    // Case C: corrupt batch #1 header, two later whole frames, and trailing garbage. Nothing comes before the damage and there
    // is no snapshot: refused, and every byte stays.
    {
        MemFs mem;
        {
            std::unique_ptr<Store> s;
            CHECK(Store::open(mem, "s_mid_tail", OpenOptions{}, s).is_ok());
            CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k1", bytes_of("v1")); }).is_ok());
            CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k2", bytes_of("v2")); }).is_ok());
            CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k3", bytes_of("v3")); }).is_ok());
            CHECK(s->close().is_ok());
        }
        Bytes log;
        CHECK(mem.read_whole("s_mid_tail/log", log).is_ok());
        log[2] ^= 0x11u; // corrupt batch #1 header
        const Bytes garbage = bytes_of("0123456789");
        log.insert(log.end(), garbage.begin(), garbage.end()); // 10 trailing garbage bytes (not a valid header)
        MemFs test_mem;
        CHECK(test_mem.make_dir("s_mid_tail").is_ok());
        CHECK(test_mem.write_new("s_mid_tail/log", log).is_ok());
        CHECK(test_mem.sync_dir("s_mid_tail").is_ok());
        std::unique_ptr<Store> reopened;
        RecoveryReport rep;
        Status st = Store::open(test_mem, "s_mid_tail", OpenOptions{}, reopened, &rep);
        CHECK(st.code() == Status::Code::Failed);
        CHECK(reopened == nullptr);
        CHECK(st.message().find("nothing was changed") != std::string::npos);
        Bytes live;
        CHECK(test_mem.read_whole("s_mid_tail/log", live).is_ok() && live == log);
    }

    std::printf("  PASS test_torn_tail_with_embedded_valid_frame_h4\n");
}

void test_mid_log_corruption_fails_loudly() {
    MemFs mem;
    {
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
        CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k1", bytes_of("first")); }).is_ok());
        CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k2", bytes_of("second")); }).is_ok());
        CHECK(s->close().is_ok());
    }
    Bytes original;
    CHECK(mem.read_whole("store/log", original).is_ok());

    // Batch #1 hit in its payload or its header, batch #2 left whole, and no snapshot: an open would be of an empty store.
    for (const std::size_t at : {std::size_t{33}, std::size_t{2}}) {
        MemFs damaged = mem;
        damaged.corrupt_durable("store/log", at, 0x11u);
        Bytes was, is;
        CHECK(damaged.read_whole("store/log", was).is_ok() && was != original);
        std::unique_ptr<Store> reopened;
        const Status st = Store::open(damaged, "store", OpenOptions{}, reopened);
        CHECK(st.code() == Status::Code::Failed && reopened == nullptr);
        CHECK(st.message().find("nothing was changed") != std::string::npos);
        CHECK(damaged.read_whole("store/log", is).is_ok() && is == was);
    }

    // A damaged snapshot is the data, not the build: open fails and the file stays.
    MemFs snap_mem;
    {
        std::unique_ptr<Store> s;
        CHECK(Store::open(snap_mem, "snapdir", OpenOptions{}, s).is_ok());
        CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k1", bytes_of("v")); }).is_ok());
        CHECK(s->compact().is_ok());
        CHECK(s->close().is_ok());
    }
    Bytes snap_before;
    CHECK(snap_mem.read_whole("snapdir/snapshot", snap_before).is_ok());
    Bytes log_before;
    CHECK(snap_mem.read_whole("snapdir/log", log_before).is_ok());
    snap_mem.corrupt_durable("snapdir/snapshot", 35, 0x5Au);
    std::unique_ptr<Store> snap_reopen;
    Status sst = Store::open(snap_mem, "snapdir", OpenOptions{}, snap_reopen);
    CHECK(sst.code() == Status::Code::Failed);
    CHECK(snap_reopen == nullptr);
    CHECK(sst.message().find("the snapshot is damaged") != std::string::npos);
    CHECK(sst.message().find("not the build") != std::string::npos);
    CHECK(sst.message().find("journal snapdir:") != std::string::npos);
    CHECK(sst.message().find("backup") != std::string::npos);
    Bytes snap_after;
    CHECK(snap_mem.read_whole("snapdir/snapshot", snap_after).is_ok());
    CHECK(snap_after != snap_before);
    CHECK(snap_after.size() == snap_before.size());
    Bytes log_after;
    CHECK(snap_mem.read_whole("snapdir/log", log_after).is_ok());
    CHECK(log_after == log_before);
    std::printf("  PASS test_mid_log_corruption_fails_loudly\n");
}

void test_legacy_floor_enrollment() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "legacy", opts, s).is_ok());
    CHECK(s->transact([](Transaction& tx) {
        return tx.put("cfg", "old", bytes_of("value"));
    }).is_ok());
    CHECK(s->close().is_ok());
    CHECK(mem.remove("legacy/log.floor").is_ok());
    CHECK(mem.sync_dir("legacy").is_ok());
    mem.clean_reboot();
    Bytes log, floor;
    CHECK(mem.read_whole("legacy/log", log).is_ok());
    opts.read_only = true;
    CHECK(Store::open(mem, "legacy", opts, s).is_ok());
    CHECK(s->close().is_ok());
    CHECK(mem.read_whole("legacy/log.floor", floor).code() == Status::Code::NotFound);
    opts.read_only = false;
    CHECK(Store::open(mem, "legacy", opts, s).is_ok());
    CHECK(s->close().is_ok());
    mem.clean_reboot();
    CHECK(mem.read_whole("legacy/log.floor", floor).is_ok());
    CHECK(mem.truncate_and_sync("legacy/log", 0).is_ok());
    CHECK(Store::open(mem, "legacy", opts, s).code() == Status::Code::Failed);
    CHECK(mem.write_new("legacy/log", log).is_ok());
    CHECK(mem.sync_dir("legacy").is_ok());
    CHECK(Store::open(mem, "legacy", opts, s).is_ok());
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    mem.clean_reboot();
    CHECK(mem.read_whole("legacy/log.floor", floor).is_ok());    // it marks a store that has saved something
    CHECK(Store::open(mem, "legacy", opts, s).is_ok());
    CHECK(s->seq() == 1 && s->get("cfg", "old"));
    CHECK(s->close().is_ok());
}

void test_committed_log_floor_and_restore() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    const auto write = [&](const char* key) {
        return s->transact([&](Transaction& tx) {
            Status put = tx.put("fleet_machine", key, bytes_of("value"));
            if (!put.is_ok()) return put;
            return tx.put("fleet_history", key, bytes_of("changed"));
        });
    };
    CHECK(Store::open(mem, "floor", opts, s).is_ok());
    CHECK(write("one").is_ok());
    CHECK(s->compact().is_ok());
    CHECK(write("two").is_ok());
    const auto boundary = mem.durable_size("floor/log");
    CHECK(write("three").is_ok());

    Bytes full, floor, snapshot, actual;
    CHECK(mem.read_whole("floor/log", full).is_ok());
    const Status read_floor = mem.read_whole("floor/log.floor", floor);
    CHECK(mem.read_whole("floor/snapshot", snapshot).is_ok());
    CHECK(mem.truncate_and_sync("floor/log", boundary).is_ok());
    // A complete frame vanished, so inspecting its predecessor's CRC cannot detect this.
    Status live = write("four");
    CHECK(live.code() == Status::Code::Refused);
    CHECK(live.message().find("missing committed log bytes") != std::string::npos);
    CHECK(read_floor.is_ok());
    CHECK(!s->compact().is_ok());
    CHECK(s->seq() == 3 && !s->get("fleet_machine", "four") && !s->get("fleet_history", "four"));
    CHECK(mem.read_whole("floor/log", actual).is_ok());
    CHECK(actual == Bytes(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(boundary)));
    CHECK(mem.read_whole("floor/log.floor", actual).is_ok() && actual == floor);
    CHECK(mem.read_whole("floor/snapshot", actual).is_ok() && actual == snapshot);

    // A repair to the same file can be retried on the open Store.
    std::unique_ptr<AppendFile> repair;
    CHECK(mem.open_append("floor/log", repair).is_ok());
    CHECK(repair->append(ByteSpan(full).subspan(boundary, full.size() - boundary)).is_ok());
    CHECK(repair->sync().is_ok());
    repair.reset();
    Bytes prefix;
    CHECK(mem.read_whole("floor/log", prefix).is_ok());
    CHECK(write("four").is_ok());
    CHECK(mem.read_whole("floor/log", full).is_ok());
    CHECK(mem.read_whole("floor/log.floor", floor).is_ok());
    CHECK(s->close().is_ok());

    const auto check_refusal = [&] {
        Bytes damaged;
        CHECK(mem.read_whole("floor/log", damaged).is_ok());
        {
            opts.read_only = true;
            const Status st = Store::open(mem, "floor", opts, s);
            CHECK(st.code() == Status::Code::Failed);
            CHECK(st.message().find("committed") != std::string::npos);
            CHECK(!s);
            CHECK(mem.read_whole("floor/log", actual).is_ok() && actual == damaged);
            CHECK(mem.read_whole("floor/log.floor", actual).is_ok() && actual == floor);
            CHECK(mem.read_whole("floor/snapshot", actual).is_ok() && actual == snapshot);
        }
    };

    for (const auto bytes : {std::size_t{0}, std::size_t{boundary}, full.size() - 1}) {
        CHECK(mem.write_new("floor/log", ByteSpan(full).subspan(0, bytes)).is_ok());
        CHECK(mem.sync_dir("floor").is_ok());
        check_refusal();
        opts.read_only = false;
        // A server opens what there is, and names what is not.
        MemFs shorter = mem;
        RecoveryReport told;
        CHECK(Store::open(shorter, "floor", opts, s, &told).is_ok());
        const std::uint64_t kept = bytes == 0 ? 1 : bytes == boundary ? 2 : 3;
        CHECK(s->seq() == 5);
        CHECK(told.notice.find("saved changes seq " + std::to_string(kept + 1)) != std::string::npos);
        CHECK(s->close().is_ok());
        s.reset();
    }
    CHECK(mem.remove("floor/log").is_ok());
    CHECK(mem.sync_dir("floor").is_ok());
    opts.read_only = true;
    CHECK(Store::open(mem, "floor", opts, s).code() == Status::Code::Failed);
    opts.read_only = false;
    CHECK(mem.read_whole("floor/log", actual).code() == Status::Code::NotFound);

    CHECK(mem.write_new("floor/log", full).is_ok());
    CHECK(mem.sync_dir("floor").is_ok());
    mem.corrupt_durable("floor/log", full.size() - 1);
    // The bytes of the last committed frame are present; only the payload CRC is wrong.
    // Read-only still refuses and writes nothing. A writable open keeps that frame aside.
    CHECK(get_u64(floor.data() + 4) == 4);
    CHECK(get_u64(floor.data() + 12) == full.size());
    CHECK(prefix.size() < full.size());
    opts.read_only = true;
    {
        const Status st = Store::open(mem, "floor", opts, s);
        CHECK(st.code() == Status::Code::Failed);
        CHECK(st.message().find("committed") != std::string::npos);
        CHECK(!s);
        Bytes damaged = full;
        damaged.back() ^= 0x5Au;
        CHECK(mem.read_whole("floor/log", actual).is_ok() && actual == damaged);
        CHECK(mem.read_whole("floor/log.floor", actual).is_ok() && actual == floor);
        CHECK(mem.read_whole("floor/snapshot", actual).is_ok() && actual == snapshot);
        std::vector<std::string> names;
        CHECK(mem.list("floor", names).is_ok());
        for (const std::string& name : names) {
            CHECK(name.find("aside-log") == std::string::npos);
        }
    }
    opts.read_only = false;
    RecoveryReport report;
    const Status opened = Store::open(mem, "floor", opts, s, &report);
    CHECK(opened.is_ok());
    CHECK(s->seq() == 5);
    CHECK(s->get("fleet_machine", "one") && s->get("fleet_history", "one"));
    CHECK(s->get("fleet_machine", "two") && s->get("fleet_history", "two"));
    CHECK(s->get("fleet_machine", "three") && s->get("fleet_history", "three"));
    CHECK(!s->get("fleet_machine", "four") && !s->get("fleet_history", "four"));
    const std::string aside_name = "aside-log-" + std::to_string(prefix.size());
    const std::uint64_t cut_bytes = static_cast<std::uint64_t>(full.size() - prefix.size());
    CHECK(report.notice == committed_tail_sentence("floor", aside_name, cut_bytes, 4));
    Bytes kept;
    CHECK(mem.read_whole("floor/" + aside_name, kept).is_ok());
    Bytes tail(full.begin() + static_cast<std::ptrdiff_t>(prefix.size()), full.end());
    tail.back() ^= 0x5Au;
    CHECK(kept == tail);
    CHECK(mem.read_whole("floor/log", actual).is_ok() && actual.empty());
    CHECK(mem.read_whole("floor/snapshot", actual).is_ok() && get_u64(actual.data() + 8) == 5);
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(mem.write_new("floor/log", full).is_ok());
    CHECK(mem.write_new("floor/log.floor", floor).is_ok());
    CHECK(mem.write_new("floor/snapshot", snapshot).is_ok());
    CHECK(mem.sync_dir("floor").is_ok());
    CHECK(Store::open(mem, "floor", opts, s).is_ok());
    CHECK(s->seq() == 4 && s->get("fleet_machine", "four") && s->get("fleet_history", "four"));
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    mem.clean_reboot();
    CHECK(Store::open(mem, "floor", opts, s).is_ok());
    CHECK(mem.durable_size("floor/log") == 0);
    CHECK(s->seq() == 4 && s->get("fleet_machine", "four") && s->get("fleet_history", "four"));

    std::printf("  PASS test_committed_log_floor_and_restore\n");
}


void test_committed_damaged_tail_aside_stops() {
    // A torn tail with no floor is still cut in place. No aside file.
    {
        MemFs mem;
        OpenOptions opts;
        opts.auto_compact_bytes = 0;
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "torn", opts, s).is_ok());
        CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k", bytes_of("v")); }).is_ok());
        CHECK(s->close().is_ok());
        CHECK(mem.remove("torn/log.floor").is_ok());
        CHECK(mem.sync_dir("torn").is_ok());
        std::unique_ptr<AppendFile> extra;
        CHECK(mem.open_append("torn/log", extra).is_ok());
        const std::uint8_t junk[4] = {0x01, 0x02, 0x03, 0x04};
        CHECK(extra->append(ByteSpan(junk)).is_ok());
        CHECK(extra->sync().is_ok());
        extra.reset();
        RecoveryReport rep;
        CHECK(Store::open(mem, "torn", opts, s, &rep).is_ok());
        CHECK(rep.notice.empty());
        CHECK(rep.truncated_tail_bytes == 4);
        CHECK(s->seq() == 1 && s->get("t", "k"));
        std::vector<std::string> names;
        CHECK(mem.list("torn", names).is_ok());
        for (const std::string& name : names) {
            CHECK(name.find("aside-log") == std::string::npos);
        }
        CHECK(s->close().is_ok());
    }

    struct CommittedTail {
        Bytes log;
        Bytes floor;
        Bytes snapshot;
        Bytes prefix;
    };
    CommittedTail src;
    {
        MemFs mem;
        OpenOptions opts;
        opts.auto_compact_bytes = 0;
        std::unique_ptr<Store> s;
        const auto write = [&](const char* key) {
            return s->transact([&](Transaction& tx) {
                Status put = tx.put("fleet_machine", key, bytes_of("value"));
                if (!put.is_ok()) return put;
                return tx.put("fleet_history", key, bytes_of("changed"));
            });
        };
        CHECK(Store::open(mem, "kept", opts, s).is_ok());
        CHECK(write("one").is_ok());
        CHECK(s->compact().is_ok());
        CHECK(write("two").is_ok());
        const auto boundary = mem.durable_size("kept/log");
        CHECK(write("three").is_ok());
        Bytes through_three;
        CHECK(mem.read_whole("kept/log", through_three).is_ok());
        CHECK(mem.truncate_and_sync("kept/log", boundary).is_ok());
        CHECK(write("four").code() == Status::Code::Refused);
        std::unique_ptr<AppendFile> repair;
        CHECK(mem.open_append("kept/log", repair).is_ok());
        CHECK(repair->append(ByteSpan(through_three).subspan(boundary, through_three.size() - boundary)).is_ok());
        CHECK(repair->sync().is_ok());
        repair.reset();
        CHECK(mem.read_whole("kept/log", src.prefix).is_ok());
        CHECK(write("four").is_ok());
        CHECK(mem.read_whole("kept/log", src.log).is_ok());
        CHECK(mem.read_whole("kept/log.floor", src.floor).is_ok());
        CHECK(mem.read_whole("kept/snapshot", src.snapshot).is_ok());
        CHECK(s->close().is_ok());
    }
    CHECK(src.prefix.size() < src.log.size());
    CHECK(get_u64(src.floor.data() + 4) == 4);
    CHECK(get_u64(src.floor.data() + 12) == src.log.size());
    const std::uint64_t cut_bytes = static_cast<std::uint64_t>(src.log.size() - src.prefix.size());
    const std::string aside_base = "aside-log-" + std::to_string(src.prefix.size());
    Bytes damaged = src.log;
    damaged.back() ^= 0x5Au;
    Bytes tail(src.log.begin() + static_cast<std::ptrdiff_t>(src.prefix.size()), src.log.end());
    tail.back() ^= 0x5Au;

    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    const auto load = [&](MemFs& mem) {
        CHECK(mem.make_dir("kept").is_ok());
        CHECK(mem.write_new("kept/log", damaged).is_ok());
        CHECK(mem.write_new("kept/log.floor", src.floor).is_ok());
        CHECK(mem.write_new("kept/snapshot", src.snapshot).is_ok());
        CHECK(mem.sync_dir("kept").is_ok());
    };
    const auto refuse_unchanged = [&](MemFs& mem, const Status& st) {
        CHECK(st.code() == Status::Code::Failed);
        CHECK(st.message().find("left as it is") != std::string::npos);
        Bytes got;
        CHECK(mem.read_whole("kept/log", got).is_ok() && got == damaged);
        CHECK(mem.read_whole("kept/log.floor", got).is_ok() && got == src.floor);
        CHECK(mem.read_whole("kept/snapshot", got).is_ok() && got == src.snapshot);
        std::vector<std::string> names;
        CHECK(mem.list("kept", names).is_ok());
        for (const std::string& name : names) {
            if (name.find("aside-log") == std::string::npos) continue;
            CHECK(mem.durable_size("kept/" + name) == 0);
        }
        mem.crash(MemFs::CrashPlan{});
        names.clear();
        CHECK(mem.list("kept", names).is_ok());
        for (const std::string& name : names) {
            CHECK(name.find("aside-log") == std::string::npos);
        }
        CHECK(mem.read_whole("kept/log", got).is_ok() && got == damaged);
        CHECK(mem.read_whole("kept/log.floor", got).is_ok() && got == src.floor);
        CHECK(mem.durable_size("kept/log") == damaged.size());
    };

    {
        MemFs mem;
        load(mem);
        mem.fail_next_write();
        std::unique_ptr<Store> s;
        refuse_unchanged(mem, Store::open(mem, "kept", opts, s));
        CHECK(!s);
    }
    {
        MemFs mem;
        load(mem);
        mem.fail_next_sync();
        std::unique_ptr<Store> s;
        refuse_unchanged(mem, Store::open(mem, "kept", opts, s));
        CHECK(!s);
    }
    {
        class AsideDirFail : public MemFs {
        public:
            bool fail_syncdir = false;
            Status sync_dir(const std::string& dir) override {
                if (fail_syncdir) {
                    fail_syncdir = false;
                    return Status::failed("injected aside directory sync failure");
                }
                return MemFs::sync_dir(dir);
            }
        };
        AsideDirFail mem;
        load(mem);
        mem.fail_syncdir = true;
        std::unique_ptr<Store> s;
        refuse_unchanged(mem, Store::open(mem, "kept", opts, s));
        CHECK(!s);
    }

    // Aside directory sync finished. The next step (floor, then the log) has not run.
    {
        MemFs mem;
        load(mem);
        bool once = true;
        mem.set_step_observer([&](const char* what, const std::string& path) {
            if (once && std::string(what) == "syncdir" && path == "kept") {
                once = false;
                mem.kill();
            }
        });
        std::unique_ptr<Store> s;
        const Status st = Store::open(mem, "kept", opts, s);
        CHECK(st.code() == Status::Code::Failed);
        CHECK(!s);
        mem.set_step_observer(nullptr);
        mem.crash(MemFs::CrashPlan{});
        Bytes got;
        CHECK(mem.read_whole("kept/log", got).is_ok() && got == damaged);
        CHECK(mem.read_whole("kept/log.floor", got).is_ok() && got == src.floor);
        Bytes kept_aside;
        CHECK(mem.read_whole("kept/" + aside_base, kept_aside).is_ok() && kept_aside == tail);
        RecoveryReport rep;
        CHECK(Store::open(mem, "kept", opts, s, &rep).is_ok());
        CHECK(rep.notice == committed_tail_sentence("kept", aside_base, cut_bytes, 4));
        CHECK(s->seq() == 5);
        CHECK(s->get("fleet_machine", "one") && s->get("fleet_machine", "three"));
        CHECK(!s->get("fleet_machine", "four") && !s->get("fleet_history", "four"));
        CHECK(mem.read_whole("kept/log", got).is_ok() && got.empty());
        CHECK(mem.read_whole("kept/snapshot", got).is_ok() && get_u64(got.data() + 8) == 5);
        CHECK(s->close().is_ok());
    }

    // The snapshot past the lost number is durable, and the log is still the old one. The next open needs none of it.
    {
        MemFs mem;
        load(mem);
        int syncdirs = 0;
        mem.set_step_observer([&](const char* what, const std::string& path) {
            if (std::string(what) == "syncdir" && path == "kept" && ++syncdirs == 3) {
                mem.kill();
            }
        });
        std::unique_ptr<Store> s;
        const Status st = Store::open(mem, "kept", opts, s);
        CHECK(st.code() == Status::Code::Failed);
        CHECK(!s);
        mem.set_step_observer(nullptr);
        mem.crash(MemFs::CrashPlan{});
        Bytes got;
        CHECK(mem.read_whole("kept/log", got).is_ok() && got == damaged);
        CHECK(mem.durable_size("kept/log") == damaged.size());
        CHECK(mem.read_whole("kept/log.floor", got).is_ok() && got == src.floor);
        CHECK(mem.read_whole("kept/snapshot", got).is_ok() && get_u64(got.data() + 8) == 5);
        Bytes kept_aside;
        CHECK(mem.read_whole("kept/" + aside_base, kept_aside).is_ok() && kept_aside == tail);
        RecoveryReport rep;
        CHECK(Store::open(mem, "kept", opts, s, &rep).is_ok());
        CHECK(rep.notice == committed_tail_sentence("kept", aside_base, cut_bytes, 4));
        CHECK(s->seq() == 5);
        CHECK(s->get("fleet_machine", "three") && !s->get("fleet_machine", "four"));
        CHECK(mem.read_whole("kept/log", got).is_ok() && got.empty());
        CHECK(mem.read_whole("kept/snapshot", got).is_ok() && get_u64(got.data() + 8) == 5);
        CHECK(s->close().is_ok());
    }

    std::printf("  PASS test_committed_damaged_tail_aside_stops\n");
}

void test_floor_publish_failures() {
    class FloorFaultFs : public MemFs {
    public:
        enum class Stage { None, TempSync, Rename, DirectorySync };
        Stage fault = Stage::None;

        Status write_new(const std::string& path, ByteSpan data) override {
            if (fault == Stage::TempSync && name_of(path) == "log.floor.tmp") {
                fail_next_sync();
            }
            return MemFs::write_new(path, data);
        }

        Status rename(const std::string& from, const std::string& to) override {
            if (fault == Stage::Rename && name_of(to) == "log.floor") {
                return Status::failed("injected floor rename failure");
            }
            return MemFs::rename(from, to);
        }

        Status sync_dir(const std::string& dir) override {
            if (fault == Stage::DirectorySync) {
                return Status::failed("injected floor directory sync failure");
            }
            return MemFs::sync_dir(dir);
        }
    };

    using Stage = FloorFaultFs::Stage;
    for (const auto stage : {Stage::TempSync, Stage::Rename, Stage::DirectorySync}) {
        for (bool keep_rename : {false, true}) {
            FloorFaultFs fs;
            std::unique_ptr<Store> s;
            CHECK(Store::open(fs, "publish", OpenOptions{}, s).is_ok());
            CHECK(s->transact([](Transaction& tx) { return tx.put("t", "a", bytes_of("first")); }).is_ok());
            const auto first_size = fs.durable_size("publish/log");
            int watches = 0;
            s->watch(WatchFilter{}, [&](const WatchBatch&) { ++watches; });
            fs.fault = stage;
            std::uint64_t ack = 99;
            const auto write = [](Transaction& tx) { return tx.put("t", "b", bytes_of("second")); };
            const Status result = s->transact(write, &ack);
            const bool uncertain = stage == Stage::DirectorySync;
            // Row 3.8 (ENG-4): the directory-sync stage leaves the batch in the synced log, so it answers Uncertain
            // (it was Failed, which callers took as "nothing written"); the other stages trim the log and stay Failed.
            CHECK(result.code() == (uncertain ? Status::Code::Uncertain : Status::Code::Failed));
            CHECK(s->outcome_uncertain() == uncertain);
            CHECK(s->failed() && s->seq() == 1 && ack == 99 && watches == 0);
            CHECK((fs.durable_size("publish/log") > first_size) == uncertain);
            CHECK(s->close().is_ok());

            MemFs::CrashPlan crash;
            if (keep_rename) crash.keep_dir_ops.assign(fs.pending_dir_op_count(), true);
            fs.crash(crash);
            fs.fault = Stage::None;
            CHECK(Store::open(fs, "publish", OpenOptions{}, s).is_ok());
            CHECK(s->seq() == (uncertain ? 2u : 1u));
            CHECK(s->get("t", "b").has_value() == uncertain);
            CHECK(s->transact(write, &ack).is_ok());
            CHECK(ack == (uncertain ? 3u : 2u));
            CHECK(s->close().is_ok());
        }
    }
    std::printf("  PASS test_floor_publish_failures\n");
}

void test_sync_failure_ack_and_recovery() {
    // If rollback itself fails, a full unacknowledged frame may survive.
    for (bool fail_trim : {false, true}) {
        for (bool keep_tail : {false, true}) {
            MemFs mem;
            std::unique_ptr<Store> s;
            CHECK(Store::open(mem, "wal", OpenOptions{}, s).is_ok());
            int watches = 0;
            s->watch(WatchFilter{}, [&](const WatchBatch&) { ++watches; });
            std::uint64_t ack = 0;
            CHECK(s->transact([](Transaction& tx) {
                return tx.put("t", "a", bytes_of("old"));
            }, &ack).is_ok());
            CHECK(ack == 1 && watches == 1);

            mem.fail_next_sync();
            mem.fail_next_truncate(fail_trim);
            auto write = [](Transaction& tx) {
                CHECK(tx.put("t", "a", bytes_of("new")).is_ok());
                return tx.put("t", "b", bytes_of("second"));
            };
            ack = 99;
            const Status result = s->transact(write, &ack);
            // Row 3.8 (ENG-4): when the trim fails the whole batch may survive (below), so it answers Uncertain (it
            // was Failed); a trimmed log is a definite failure.
            CHECK(result.code() == (fail_trim ? Status::Code::Uncertain : Status::Code::Failed));
            CHECK(s->outcome_uncertain() == fail_trim);
            CHECK((result.message().find("failed to trim") != std::string::npos) == fail_trim);
            CHECK(s->failed() && ack == 99 && watches == 1 && s->seq() == 1);
            CHECK(s->transact(write, &ack).code() == Status::Code::Failed);
            CHECK(ack == 99 && watches == 1 && !s->get("t", "b"));
            CHECK(s->close().is_ok());
            s.reset();

            MemFs::CrashPlan plan;
            if (keep_tail) {
                plan.tail_fate = MemFs::TailFate::KeepTornPrefix;
                plan.keep_unsynced_bytes = 4096;  // entire small batch
            }
            mem.crash(plan);
            CHECK(Store::open(mem, "wal", OpenOptions{}, s).is_ok());
            const bool survived = fail_trim && keep_tail;
            CHECK(s->seq() == (survived ? 2u : 1u));
            const auto a = s->get("t", "a");
            const auto b = s->get("t", "b");
            CHECK(a && str_of(a->value) == (survived ? "new" : "old"));
            CHECK(b.has_value() == survived);
            if (b) CHECK(str_of(b->value) == "second");
            CHECK(s->transact(write, &ack).is_ok());
            CHECK(ack == (survived ? 3u : 2u));
            CHECK(s->close().is_ok());
        }
    }
}

void test_crash_after_parallel_floor_staging() {
    class StagingFs : public MemFs {
    public:
        std::optional<MemFs> crash_image;

        Status sync_with_new_file(AppendFile& append, const std::string& path, ByteSpan data) override {
            Status staged = write_new(path, data);
            if (!staged.is_ok()) return staged;
            crash_image = static_cast<const MemFs&>(*this);
            return append.sync();
        }
    };

    StagingFs fs;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> writer;
    CHECK(Store::open(fs, "stage", opts, writer).is_ok());
    CHECK(writer->transact([](Transaction& tx) {
        return tx.put("t", "old", bytes_of("committed"));
    }).is_ok());
    CHECK(writer->transact([](Transaction& tx) {
        return tx.put("t", "new", bytes_of("commit in flight in the crash image"));
    }).is_ok());
    CHECK(fs.crash_image.has_value() && fs.crash_image->pending_dir_op_count() == 1);
    CHECK(writer->close().is_ok());

    for (bool keep_stage : {false, true}) {
        for (const auto tail : {MemFs::TailFate::Revert, MemFs::TailFate::KeepTornPrefix}) {
            MemFs image = *fs.crash_image;
            MemFs::CrashPlan plan;
            plan.keep_dir_ops = {keep_stage};
            plan.tail_fate = tail;
            plan.keep_unsynced_bytes = Journal::kBatchHeaderBytes + 1;
            image.crash(plan);

            std::unique_ptr<Store> recovered;
            CHECK(Store::open(image, "stage", opts, recovered).is_ok());
            CHECK(recovered->seq() == 1 && recovered->get("t", "old") && !recovered->get("t", "new"));
            Bytes staged;
            CHECK(image.read_whole("stage/log.floor.tmp", staged).code() == Status::Code::NotFound);
            CHECK(recovered->transact([](Transaction& tx) {
                return tx.put("t", "retry", bytes_of("next"));
            }).is_ok());
            CHECK(recovered->seq() == 2 && recovered->close().is_ok());
        }
    }
    std::printf("  PASS test_crash_after_parallel_floor_staging\n");
}

void test_sync_and_write_io_failures() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());
    int watch_calls = 0;
    s->watch(WatchFilter{}, [&](const WatchBatch&) { ++watch_calls; });

    CHECK(s->transact([](Transaction& tx) { return tx.put("t", "k1", bytes_of("durable")); }).is_ok());
    CHECK(watch_calls == 1);
    const std::uint64_t dur_before = mem.durable_size("store/log");

    // Injected sync failure trims un-synced tail, keeps memory/watches clean, and latches failed().
    mem.fail_next_sync(1);
    Status fs = s->transact([](Transaction& tx) { return tx.put("t", "k1", bytes_of("unflushed")); });
    CHECK(fs.code() == Status::Code::Failed);
    CHECK(s->failed());
    CHECK(watch_calls == 1);
    CHECK(s->seq() == 1);
    CHECK(str_of(s->get("t", "k1")->value) == "durable");
    CHECK(mem.durable_size("store/log") == dur_before);

    // Subsequent commits refuse/fail until reopen.
    Status fs2 = s->transact([](Transaction& tx) { return tx.put("t", "k2", bytes_of("blocked")); });
    CHECK(fs2.code() == Status::Code::Failed);
    CHECK(s->close().is_ok());

    // Reopen cleanly recovers only committed durable batch 1.
    std::unique_ptr<Store> reopened;
    CHECK(Store::open(mem, "store", OpenOptions{}, reopened).is_ok());
    CHECK(reopened->seq() == 1);
    CHECK(str_of(reopened->get("t", "k1")->value) == "durable");
    std::printf("  PASS test_sync_and_write_io_failures\n");
}

void test_history_pages_keep_matching_transactions_whole() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "pages", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("a", "first", bytes_of("1")); }).is_ok());
    CHECK(s->transact([](Transaction& tx) {
        CHECK(tx.put("a", "x", bytes_of("2")).is_ok());
        CHECK(tx.put("a", "y", bytes_of("3")).is_ok());
        return tx.put("b", "x", bytes_of("4"));
    }).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.erase("a", "x"); }).is_ok());

    const auto all = s->history({}, {}, 0, 2);
    CHECK(all.size() == 4 && all.back().tx_seq == 2);
    const auto tail = s->history({}, {}, all.back().tx_seq, 2);
    CHECK(tail.size() == 1 && tail.front().op == HistoryOp::Erase);
    CHECK(s->history({}, {}, tail.back().tx_seq, 2).empty());
    CHECK(s->history({}, {}, 0, 0).empty());

    const auto kind = s->history("a", {}, 1, 1);
    CHECK(kind.size() == 2 && kind[0].key == "x" && kind[1].key == "y");
    const auto key = s->history({}, "x", 0, 1);
    CHECK(key.size() == 2 && key[0].kind == "a" && key[1].kind == "b");
    const auto next = s->history({}, "x", key.back().tx_seq, 1);
    CHECK(next.size() == 1 && next.front().tx_seq == 3);
    CHECK(s->history("a", "x", 0, 1).size() == 1);
    std::printf("  PASS test_history_pages_keep_matching_transactions_whole\n");
}

void test_bounded_history_and_point_in_time() {
    MemFs mem;
    OpenOptions opts;
    opts.max_history_entries = 4; // retain newest 4 history entries aligned at tx boundaries
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", opts, s).is_ok());

    for (int i = 1; i <= 5; ++i) {
        CHECK(s->transact([i](Transaction& tx) {
            return tx.put("cfg", "item", bytes_of("val-" + std::to_string(i)));
        }).is_ok());
    }
    CHECK(s->transact([](Transaction& tx) { return tx.erase("cfg", "item"); }).is_ok());

    // Retained window holds latest 4 mutations (seq 3, 4, 5, 6), floor = 3.
    CHECK(s->history_floor_seq() == 3);
    const auto h = s->history("cfg", "item");
    CHECK(h.size() == 4);
    CHECK(h.front().tx_seq == 3 && h.back().tx_seq == 6 && h.back().op == HistoryOp::Erase);

    // Point-in-time reads inside window succeed; below floor returns NotFound; ahead returns Refused.
    std::optional<Record> rec;
    CHECK(s->get_at("cfg", "item", 2, rec).code() == Status::Code::NotFound);
    CHECK(s->get_at("cfg", "item", 4, rec).is_ok());
    CHECK(rec.has_value() && str_of(rec->value) == "val-4");
    CHECK(s->get_at("cfg", "item", 6, rec).is_ok());
    CHECK(!rec.has_value());
    CHECK(s->get_at("cfg", "item", 7, rec).code() == Status::Code::Refused);

    // Compact + reopen preserves exact bounded history and floor across snapshot!
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());

    std::unique_ptr<Store> s2;
    CHECK(Store::open(mem, "store", opts, s2).is_ok());
    CHECK(s2->history_floor_seq() == 3);
    CHECK(s2->history("cfg", "item").size() == 4);
    CHECK(s2->get_at("cfg", "item", 5, rec).is_ok() && rec.has_value() && str_of(rec->value) == "val-5");

    // Reviving the same key must leave the interval between erase and revival empty.
    auto advance = [](Transaction& tx) { return tx.put("cfg", "other", bytes_of("tick")); };
    CHECK(s2->transact(advance).is_ok()); // seq 7
    CHECK(s2->transact([](Transaction& tx) {
        return tx.put("cfg", "item", bytes_of("revived"));
    }).is_ok()); // seq 8
    CHECK(s2->get_at("cfg", "item", 5, rec).is_ok() && rec && str_of(rec->value) == "val-5");
    CHECK(s2->get_at("cfg", "item", 6, rec).is_ok() && !rec);
    CHECK(s2->get_at("cfg", "item", 7, rec).is_ok() && !rec);
    CHECK(s2->get_at("cfg", "item", 8, rec).is_ok() && rec && rec->version == 8);
    CHECK(str_of(rec->value) == "revived");

    // Fold the old value and erase into the snapshot base, retaining seq 7 through 10.
    CHECK(s2->transact(advance).is_ok());
    CHECK(s2->transact(advance).is_ok());
    CHECK(s2->compact().is_ok());
    CHECK(s2->close().is_ok());
    std::unique_ptr<Store> s3;
    CHECK(Store::open(mem, "store", opts, s3).is_ok());
    CHECK(s3->history_floor_seq() == 7);
    CHECK(s3->get_at("cfg", "item", 6, rec).code() == Status::Code::NotFound && !rec);
    CHECK(s3->get_at("cfg", "item", 7, rec).is_ok() && !rec);
    CHECK(s3->get_at("cfg", "item", 8, rec).is_ok() && rec && rec->version == 8);
    CHECK(str_of(rec->value) == "revived");
    std::printf("  PASS test_bounded_history_and_point_in_time\n");
}

void test_auto_compaction_waits_for_the_snapshot_size() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 128;
    opts.max_history_entries = 0;
    std::unique_ptr<Store> store;
    CHECK(Store::open(mem, "adaptive", opts, store).is_ok());
    const Bytes original(1024, 'a');
    CHECK(store->transact([&](Transaction& tx) { return tx.put("k", "a", original); }).is_ok());
    const auto snapshot_bytes = mem.durable_size("adaptive/snapshot");
    CHECK(snapshot_bytes > opts.auto_compact_bytes && store->log_bytes() == 0);

    const auto append = [&] {
        const Bytes value(11, static_cast<std::uint8_t>(store->seq()));
        CHECK(store->transact([&](Transaction& tx) { return tx.put("k", "b", value); }).is_ok());
    };
    append();
    const auto batch_bytes = store->log_bytes();
    CHECK(batch_bytes > 0 && batch_bytes < opts.auto_compact_bytes &&
          batch_bytes * 2 >= opts.auto_compact_bytes && batch_bytes * 2 < snapshot_bytes);
    append();
    CHECK(store->log_bytes() == batch_bytes * 2);
    CHECK(mem.durable_size("adaptive/snapshot") == snapshot_bytes);

    CHECK(store->close().is_ok());
    store.reset();
    CHECK(Store::open(mem, "adaptive", opts, store).is_ok());
    const auto latest = store->get("k", "b");
    CHECK(store->seq() == 3 && latest && latest->value == Bytes(11, 2));
    CHECK(store->log_bytes() == batch_bytes * 2);

    for (auto bytes = store->log_bytes(); bytes + batch_bytes < snapshot_bytes; bytes += batch_bytes) {
        append();
        CHECK(store->log_bytes() == bytes + batch_bytes);
    }
    const auto last_seq = store->seq();
    append();
    CHECK(store->log_bytes() == 0);
    CHECK(store->close().is_ok());
    store.reset();
    CHECK(Store::open(mem, "adaptive", opts, store).is_ok());
    const auto kept = store->get("k", "a");
    const auto last = store->get("k", "b");
    CHECK(store->seq() == last_seq + 1 && kept && kept->value == original);
    CHECK(last && last->value == Bytes(11, static_cast<std::uint8_t>(last_seq)));
}

void test_auto_compaction_default_and_disabled() {
    MemFs mem;
    OpenOptions opts;
    opts.max_history_entries = 0;
    const Bytes value(4u * 1024u * 1024u, 'a');
    const auto put = [&](Store& store) {
        CHECK(store.transact([&](Transaction& tx) { return tx.put("k", "a", value); }).is_ok());
    };
    std::unique_ptr<Store> store;
    CHECK(Store::open(mem, "default", opts, store).is_ok());
    put(*store);
    const auto snapshot_bytes = mem.durable_size("default/snapshot");
    CHECK(snapshot_bytes > opts.auto_compact_bytes && store->log_bytes() == 0);
    put(*store);
    CHECK(store->log_bytes() >= opts.auto_compact_bytes && store->log_bytes() < snapshot_bytes);
    CHECK(store->close().is_ok());
    store.reset();

    opts.auto_compact_bytes = 0;
    CHECK(Store::open(mem, "manual", opts, store).is_ok());
    put(*store);
    CHECK(store->log_bytes() > value.size());
    CHECK(mem.durable_size("manual/snapshot") == 0);
    CHECK(store->compact().is_ok() && store->log_bytes() == 0);
    CHECK(mem.durable_size("manual/snapshot") > 0);
}

void test_auto_compaction_rechecks_after_watch() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 1;
    std::unique_ptr<Store> store;
    CHECK(Store::open(mem, "watched", opts, store).is_ok());
    int snapshots = 0;
    mem.set_step_observer([&](const char* step, const std::string& path) {
        if (std::strcmp(step, "rename") == 0 && path == "watched/snapshot.tmp -> watched/snapshot") ++snapshots;
    });
    store->watch({}, [&](const WatchBatch&) { CHECK(store->compact().is_ok()); });
    CHECK(store->transact([](Transaction& tx) { return tx.put("k", "a", bytes_of("value")); }).is_ok());
    CHECK(snapshots == 1 && store->log_bytes() == 0);
    mem.set_step_observer({});
}

void test_auto_compaction_snapshot_floor_is_capped() {
    constexpr std::uint64_t mib = 1024u * 1024u;
    constexpr auto cap = 256 * mib;
    OpenOptions options;
    CHECK(options.auto_compact_threshold(0) == 4 * mib);
    CHECK(options.auto_compact_threshold(16 * mib) == 16 * mib);
    CHECK(options.auto_compact_threshold(cap - 1) == cap - 1);
    CHECK(options.auto_compact_threshold(cap) == cap);
    CHECK(options.auto_compact_threshold(cap + 1) == cap);
    CHECK(options.auto_compact_threshold(UINT64_MAX) == cap);

    options.auto_compact_bytes = 512 * mib;
    CHECK(options.auto_compact_threshold(16 * mib) == 512 * mib);
    CHECK(options.auto_compact_threshold(UINT64_MAX) == 512 * mib);
    options.auto_compact_bytes = 0;
    CHECK(options.auto_compact_threshold(UINT64_MAX) == 0);
}

void test_disk_headroom_can_skip_a_snapshot_but_not_a_commit() {
    class LimitedFs final : public MemFs {
        class LimitedLog final : public AppendFile {
        public:
            LimitedLog(std::unique_ptr<AppendFile> log, const std::uint64_t& available)
                : log_(std::move(log)), available_(available) {}
            static void check_boundaries() {
                CHECK(check_disk_blocks("log", 2, 4096, 4096, 1).code() == Status::Code::Refused);
                CHECK(check_disk_blocks("log", 3, 4096, 4096, 1).is_ok());
                CHECK(check_disk_blocks("log", 3, 4096, 4097, 1).code() == Status::Code::Refused);
                CHECK(check_disk_blocks("log", UINT64_MAX, 1, UINT64_MAX, 1).code() == Status::Code::Refused);
            }
            Status size(std::uint64_t& bytes) const override { return log_->size(bytes); }
            Status append(ByteSpan data) override { return log_->append(data); }
            Status sync() override { return log_->sync(); }
            Status check_disk_headroom(std::uint64_t data, std::uint64_t scratch) const override {
                // Only the amount available is synthetic. Use the real allocation and refusal rules.
                return check_disk_blocks("headroom/log", available_ / 64, 64, data, scratch);
            }
        private:
            std::unique_ptr<AppendFile> log_;
            const std::uint64_t& available_;
        };
    public:
        static void check_boundaries() { LimitedLog::check_boundaries(); }
        Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                           std::uint64_t* size_out) override {
            std::unique_ptr<AppendFile> log;
            Status opened = MemFs::open_append(path, log, size_out);
            if (opened.is_ok()) out = std::make_unique<LimitedLog>(std::move(log), available);
            return opened;
        }
        std::uint64_t available = 1024 * 1024;
    } fs;
    OpenOptions opts;
    LimitedFs::check_boundaries();
    opts.auto_compact_bytes = 512;
    std::unique_ptr<Store> store;
    CHECK(Store::open(fs, "headroom", opts, store).is_ok());
    const Bytes prior(512, 'a');
    CHECK(store->transact([&](Transaction& tx) { return tx.put("k", "a", prior); }).is_ok());
    Bytes snapshot, floor, log, got;
    CHECK(fs.read_whole("headroom/snapshot", snapshot).is_ok());
    CHECK(fs.read_whole("headroom/log.floor", floor).is_ok());
    CHECK(fs.read_whole("headroom/log", log).is_ok());
    CHECK(log.empty() && store->seq() == 1);

    int watches = 0;
    store->watch({}, [&](const WatchBatch&) { ++watches; });
    const Bytes value(snapshot.size(), 'b');
    const auto put = [&](Transaction& tx) { return tx.put("k", "b", value); };
    // The log fits but the disk fills halfway through the new floor. The
    // failed commit must be rolled back and the store reopened before retry.
    fs.fail_next_write_half();
    std::uint64_t ack = 19;
    const auto denied = store->transact(put, &ack);
    CHECK(denied.code() == Status::Code::Failed && denied.message().find("no space left") != std::string::npos);
    CHECK(store->failed() && !store->outcome_uncertain() && store->seq() == 1 && ack == 19 && watches == 0);
    CHECK(!store->get("k", "b"));
    CHECK(fs.read_whole("headroom/log", got).is_ok() && got == log);
    CHECK(fs.read_whole("headroom/log.floor", got).is_ok() && got == floor);

    CHECK(store->transact(put, &ack).code() == Status::Code::Failed);
    CHECK(store->seq() == 1 && ack == 19 && watches == 0 && !store->get("k", "b"));
    CHECK(fs.read_whole("headroom/log", got).is_ok() && got == log);
    CHECK(fs.read_whole("headroom/log.floor", got).is_ok() && got == floor);
    fs.crash(MemFs::CrashPlan{});
    store.reset();

    CHECK(Store::open(fs, "headroom", opts, store).is_ok());
    const auto recovered = store->get("k", "a");
    CHECK(!store->failed() && store->seq() == 1 && recovered && recovered->value == prior);
    CHECK(!store->get("k", "b"));
    store->watch({}, [&](const WatchBatch&) { ++watches; });

    // The batch fits, but the post-commit snapshot must contain both large records.
    fs.available = value.size() + 320;
    CHECK(store->transact(put, &ack).is_ok());
    CHECK(!store->failed() && ack == 2 && watches == 1 && store->log_bytes() > snapshot.size());
    CHECK(fs.read_whole("headroom/snapshot", got).is_ok() && got == snapshot);
    // Manual compaction bypasses the estimate but still reports an actual write failure.
    fs.fail_next_write_half();
    CHECK(store->compact().code() == Status::Code::Failed);
    CHECK(!store->failed() && store->seq() == 2 && store->log_bytes() > snapshot.size());
    CHECK(fs.read_whole("headroom/snapshot", got).is_ok() && got == snapshot);
    CHECK(fs.read_whole("headroom/snapshot.tmp", got).code() == Status::Code::NotFound);
    // A refused optional snapshot must not trigger another whole measurement on every small write.
    fs.available = 1024 * 1024;
    CHECK(store->transact([](Transaction& tx) { return tx.put("k", "c", bytes_of("after pressure")); }, &ack).is_ok());
    CHECK(ack == 3 && store->log_bytes() > snapshot.size());
    fs.crash(MemFs::CrashPlan{});
    store.reset();

    CHECK(Store::open(fs, "headroom", opts, store).is_ok());
    const auto old = store->get("k", "a");
    const auto replayed = store->get("k", "b");
    CHECK(store->seq() == 3 && old && old->value == prior && replayed && replayed->value == value);
    CHECK(store->get("k", "c") && store->get("k", "c")->value == bytes_of("after pressure"));
    fs.available = 0;  // the estimate still refuses, but the simulated disk accepts writes
    CHECK(store->compact().is_ok() && store->log_bytes() == 0);
    // The same underestimate must not stop an ordinary durable write.
    watches = 0;
    store->watch({}, [&](const WatchBatch&) { ++watches; });
    const auto last = bytes_of("fits despite the estimate");
    CHECK(store->transact([&](Transaction& tx) { return tx.put("k", "d", last); }, &ack).is_ok());
    CHECK(!store->failed() && store->seq() == 4 && ack == 4 && watches == 1);
    CHECK(fs.durable_size("headroom/log") > 0 && fs.durable_size("headroom/log.floor") > 0);
    fs.crash(MemFs::CrashPlan{});
    store.reset();
    CHECK(Store::open(fs, "headroom", opts, store).is_ok());
    const auto durable = store->get("k", "d");
    CHECK(store->seq() == 4 && durable && durable->value == last);
}

void test_snapshot_compaction_and_crashes() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 128; // exercise auto-compaction threshold
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", opts, s).is_ok());

    for (int i = 1; i <= 10; ++i) {
        CHECK(s->transact([i](Transaction& tx) {
            CHECK(tx.put("k", "a", bytes_of("A-" + std::to_string(i))).is_ok());
            CHECK(tx.put("k", "b", bytes_of("B-" + std::to_string(i))).is_ok());
            return Status::ok();
        }).is_ok());
    }
    CHECK(s->seq() == 10);
    // Auto-compaction shrunk the log well below 10 raw batches.
    CHECK(mem.durable_size("store/snapshot") > 0);
    CHECK(s->close().is_ok());

    // Replace an existing snapshot. Capture the filesystem just before each
    // directory sync, while the temp creation and rename can still be lost.
    MemFs original;
    OpenOptions manual;
    manual.auto_compact_bytes = 0;
    std::unique_ptr<Store> writer;
    CHECK(Store::open(original, "replace", manual, writer).is_ok());
    CHECK(writer->transact([](Transaction& tx) { return tx.put("k", "x", bytes_of("1")); }).is_ok());
    CHECK(writer->compact().is_ok());
    CHECK(writer->transact([](Transaction& tx) { return tx.put("k", "x", bytes_of("2")); }).is_ok());
    unsigned barriers = 0;
    original.set_step_observer([&](const char* step, const std::string&) {
        if (std::strcmp(step, "syncdir") != 0) {
            return;
        }
        ++barriers;
        const unsigned operations = 2;
        CHECK(original.pending_dir_op_count() == operations);
        for (unsigned mask = 0; mask < (1u << operations); ++mask) {
            MemFs image = original;
            image.set_step_observer({});
            MemFs::CrashPlan plan;
            for (unsigned bit = 0; bit < operations; ++bit)
                plan.keep_dir_ops.push_back((mask & (1u << bit)) != 0);
            image.crash(plan);
            std::unique_ptr<Store> recovered;
            CHECK(Store::open(image, "replace", manual, recovered).is_ok());
            CHECK(recovered->seq() == 2);
            CHECK(recovered->history("k", "x").size() == 2);
            auto latest = recovered->get("k", "x");
            CHECK(latest && latest->value == bytes_of("2"));
            std::optional<Record> prior;
            CHECK(recovered->get_at("k", "x", 1, prior).is_ok());
            CHECK(prior && prior->value == bytes_of("1"));
            CHECK(recovered->transact([](Transaction& tx) { return tx.put("k", "x", bytes_of("3")); }).is_ok());
            CHECK(recovered->close().is_ok());
            recovered.reset();
            image.clean_reboot();
            CHECK(Store::open(image, "replace", manual, recovered).is_ok());
            CHECK(recovered->seq() == 3);
            latest = recovered->get("k", "x");
            CHECK(latest && latest->value == bytes_of("3"));
            CHECK(recovered->compact().is_ok());
            CHECK(recovered->close().is_ok());
        }
    });
    CHECK(writer->compact().is_ok());
    original.set_step_observer({});
    CHECK(barriers == 2);
    CHECK(writer->close().is_ok());

    // Damage batch 1 while the old log is still beside the new snapshot.
    class HalfCompactFs : public Fs {
    public:
        explicit HalfCompactFs(MemFs& inner) : inner_(inner) {}
        Status make_dir(const std::string& d) override { return inner_.make_dir(d); }
        Status list(const std::string& d, std::vector<std::string>& n) override { return inner_.list(d, n); }
        Status read_whole(const std::string& p, Bytes& o) override { return inner_.read_whole(p, o); }
        Status write_new(const std::string& p, ByteSpan d) override { return inner_.write_new(p, d); }
        Status rename(const std::string& f, const std::string& t) override {
            if (name_of(t) == "log") return Status::failed("crash before log swap");
            return inner_.rename(f, t);
        }
        Status remove(const std::string& p) override { return inner_.remove(p); }
        Status sync_dir(const std::string& d) override { return inner_.sync_dir(d); }
        Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* sz) override {
            return inner_.open_append(p, o, sz);
        }
        Status truncate_and_sync(const std::string&, std::uint64_t) override { return Status::failed("crash before the log is cut"); }
        Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override { return inner_.lock(d, m, o); }
        Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override { return inner_.adopt_lock(d, fd, o); }
    private:
        MemFs& inner_;
    };

    MemFs half_mem;
    {
        HalfCompactFs hfs(half_mem);
        OpenOptions ho;
        ho.auto_compact_bytes = 0;
        std::unique_ptr<Store> hs;
        CHECK(Store::open(hfs, "hc", ho, hs).is_ok());
        CHECK(hs->transact([](Transaction& tx) { return tx.put("k", "p", bytes_of("v1")); }).is_ok());
        CHECK(hs->transact([](Transaction& tx) { return tx.put("k", "p", bytes_of("v2")); }).is_ok());
        CHECK(!hs->compact().is_ok()); // the snapshot has its name; the log stopped as it was
        hs->abandon_lock_for_test();
    }
    half_mem.clean_reboot();
    half_mem.corrupt_durable("hc/log", 33, 0x33u); // damage batch 1 inside snapshot coverage; batch 2 intact at EOF
    std::unique_ptr<Store> recovered;
    RecoveryReport rep;
    CHECK(Store::open(half_mem, "hc", OpenOptions{}, recovered, &rep).is_ok());
    CHECK(rep.recovered_from_covered_snapshot);
    CHECK(recovered->seq() == 2);
    CHECK(str_of(recovered->get("k", "p")->value) == "v2");
    std::printf("  PASS test_snapshot_compaction_and_crashes\n");
}

void test_filtered_watch_after_history_refills() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    opts.max_history_entries = 2;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", opts, s).is_ok());
    const WatchFilter filter{"cards", "stream-"};
    std::vector<WatchEvent> events;

    // Tx 1 exceeds the whole-transaction window. A later refill cannot restore it.
    CHECK(s->transact([](Transaction& tx) {
        CHECK(tx.put("cards", "stream-a", bytes_of("a")).is_ok());
        CHECK(tx.put("cards", "other", bytes_of("b")).is_ok());
        return tx.put("fleet", "stream-a", bytes_of("c"));
    }).is_ok());
    CHECK(s->poll_watches(0, events, filter).code() == Status::Code::NotFound);
    CHECK(s->transact([](Transaction& tx) {
        CHECK(tx.erase("cards", "stream-a").is_ok());
        return tx.put("fleet", "stream-a", bytes_of("d"));
    }).is_ok());

    auto check_replay = [&] {
        CHECK(s->poll_watches(1, events, filter).is_ok());
        CHECK(events.size() == 1 && events[0].tx_seq == 2);
        CHECK(events[0].kind == "cards" && events[0].key == "stream-a");
        CHECK(events[0].op == HistoryOp::Erase && events[0].version == 0 && events[0].value.empty());
        CHECK(s->poll_watches(0, events, filter).code() == Status::Code::NotFound);
        CHECK(events.empty());
        CHECK(s->poll_watches(2, events, filter).is_ok() && events.empty());
    };
    check_replay();
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "store", opts, s).is_ok());
    check_replay();
}

void test_live_unwatch_and_failed_append() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "watch", OpenOptions{}, s).is_ok());
    const auto initial = mem.durable_size("watch/log");
    int once = 0;
    WatcherId self = 0;
    self = s->watch({}, [&](const WatchBatch& b) {
        CHECK(mem.durable_size("watch/log") > initial);
        CHECK(b.tx_seq == 1 && s->seq() == b.tx_seq);
        std::vector<WatchEvent> visible;
        CHECK(s->poll_watches(0, visible).is_ok());
        CHECK(visible.size() == 1 && visible.front().value == bytes_of("first"));
        ++once;
        s->unwatch(self);
    });
    int ongoing = 0;
    const auto other = s->watch({}, [&](const WatchBatch&) { ++ongoing; });
    auto write_value = [&](const char* value) {
        return s->transact([&](Transaction& tx) {
            return tx.put("cards", "stream", bytes_of(value));
        });
    };
    CHECK(write_value("first").is_ok());
    CHECK(once == 1 && ongoing == 1);
    s->unwatch(self);
    CHECK(write_value("second").is_ok());
    CHECK(once == 1 && ongoing == 2);
    s->unwatch(other);
    CHECK(write_value("third").is_ok());
    CHECK(once == 1 && ongoing == 2);

    int unexpected = 0;
    s->watch({}, [&](const WatchBatch&) { ++unexpected; });
    {
        auto tx = s->begin();
        CHECK(tx->put("cards", "stream", bytes_of("discard")).is_ok());
        tx->rollback();
    }
    CHECK(unexpected == 0 && s->seq() == 3);
    mem.fail_next_write();
    CHECK(write_value("lost").code() == Status::Code::Failed);
    CHECK(unexpected == 0 && s->failed() && s->seq() == 3);
    CHECK(s->close().is_ok());
    CHECK(Store::open(mem, "watch", OpenOptions{}, s).is_ok());
    std::vector<WatchEvent> replay;
    CHECK(s->poll_watches(2, replay).is_ok());
    CHECK(replay.size() == 1 && replay.front().value == bytes_of("third"));
}

void test_watches_only_after_durability() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "store", OpenOptions{}, s).is_ok());

    std::vector<WatchBatch> card_batches;
    std::vector<WatchBatch> all_batches;
    const auto w_cards = s->watch(WatchFilter{"cards", "stream-"}, [&](const WatchBatch& b) {
        card_batches.push_back(b);
    });
    const auto w_all = s->watch(WatchFilter{}, [&](const WatchBatch& b) {
        all_batches.push_back(b);
    });

    // Multi-record commit triggers filtered and unfiltered post-commit watches once durable.
    CHECK(s->transact([](Transaction& tx) {
        CHECK(tx.put("cards", "stream-1", bytes_of("a")).is_ok());
        CHECK(tx.put("cards", "other-1", bytes_of("b")).is_ok());
        CHECK(tx.put("fleet", "vision", bytes_of("up")).is_ok());
        return Status::ok();
    }).is_ok());

    CHECK(all_batches.size() == 1 && all_batches[0].events.size() == 3);
    CHECK(card_batches.size() == 1 && card_batches[0].events.size() == 1);
    CHECK(card_batches[0].events[0].key == "stream-1");

    // Failed CAS and rollback emit ZERO watches.
    {
        auto tx = s->begin();
        CHECK(tx->put_if_version("cards", "stream-1", bytes_of("bad"), 999).is_ok());
        CHECK(tx->commit().code() == Status::Code::Conflict);
    }
    CHECK(card_batches.size() == 1);

    // Sync I/O failure emits ZERO watches!
    mem.fail_next_sync(1);
    CHECK(s->transact([](Transaction& tx) {
        return tx.put("cards", "stream-1", bytes_of("never-synced"));
    }).code() == Status::Code::Failed);
    CHECK(card_batches.size() == 1);
    CHECK(all_batches.size() == 1);
    CHECK(s->close().is_ok());

    // Reopen and use Redis-Streams-like cursor polling (`poll_watches`).
    std::unique_ptr<Store> s2;
    CHECK(Store::open(mem, "store", OpenOptions{}, s2).is_ok());
    s2->unwatch(w_cards);
    s2->unwatch(w_all);
    std::vector<WatchEvent> caught_up;
    CHECK(s2->poll_watches(0, caught_up, WatchFilter{"cards", "stream-"}).is_ok());
    CHECK(caught_up.size() == 1 && caught_up[0].tx_seq == 1);
    std::vector<WatchEvent> after_one;
    CHECK(s2->poll_watches(1, after_one, WatchFilter{}).is_ok() && after_one.empty());
    std::printf("  PASS test_watches_only_after_durability\n");
}

// State M5 (audit 06 L5): disk_kinds() is a copy taken under the store's lock, not a reference into the map a
// commit on another thread changes. A caller holding the answer sees the kinds as they were when it asked.
void test_disk_kinds_is_a_copy_taken_under_the_lock() {
    MemFs mem;
    OpenOptions opts;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "kinds", opts, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("alpha", "a", bytes_of("1")); }).is_ok());
    const auto& asked = s->disk_kinds();
    CHECK(asked.count("alpha") == 1 && asked.count("beta") == 0);
    CHECK(s->transact([](Transaction& tx) { return tx.put("beta", "b", bytes_of("2")); }).is_ok());
    CHECK(asked.count("beta") == 0);
    CHECK(s->disk_kinds().count("beta") == 1);
    CHECK(s->close().is_ok());
}

void test_schema_additive_rollback_and_breaking_refusal() {
    MemFs mem;

    // 1. Newer Engine (v1.2, min_reader_major=1) writes additive fields to an AdditiveRecord.
    {
        OpenOptions new_opts;
        new_opts.manifest.store_major = 1;
        new_opts.manifest.rollback_major = 1;
        new_opts.manifest.kinds["cards"] = SchemaVersion{1, 2, 1};

        std::unique_ptr<Store> newer;
        CHECK(Store::open(mem, "store", new_opts, newer).is_ok());

        AdditiveRecordBuilder b(SchemaVersion{1, 2, 1});
        b.add_str("card-title").add_u64(42).add_str("additive-stream-tag");
        CHECK(newer->transact([&](Transaction& tx) {
            return tx.put("cards", "c1", b.finish(), SchemaVersion{1, 2, 1});
        }).is_ok());
        CHECK(newer->close().is_ok());
    }

    // 2. Rollback to older Engine (`last_good`, v1.0, min_reader_major=1) MUST read cleanly!
    {
        OpenOptions old_opts;
        old_opts.manifest.store_major = 1;
        old_opts.manifest.rollback_major = 1;
        old_opts.manifest.kinds["cards"] = SchemaVersion{1, 0, 1};

        std::unique_ptr<Store> older;
        CHECK(Store::open(mem, "store", old_opts, older).is_ok());
        auto rec = older->get("cards", "c1");
        CHECK(rec.has_value());
        SchemaVersion parsed_v;
        AdditiveRecordView view;
        CHECK(AdditiveRecordView::parse(rec->value, parsed_v, view).is_ok());
        CHECK(parsed_v.minor == 2);
        CHECK(view.str(0).value_or("") == "card-title");
        CHECK(view.u64(1).value_or(0) == 42);
        // Untouched record retains full newer additive bytes across older build's snapshot compaction!
        CHECK(older->compact().is_ok());
        CHECK(older->close().is_ok());

        std::unique_ptr<Store> after_compact;
        CHECK(Store::open(mem, "store", old_opts, after_compact).is_ok());
        auto rec2 = after_compact->get("cards", "c1");
        CHECK(rec2.has_value());
        CHECK(AdditiveRecordView::parse(rec2->value, parsed_v, view).is_ok());
        CHECK(view.str(2).value_or("") == "additive-stream-tag");
        CHECK(after_compact->close().is_ok());
    }

    // 3. Additive-only write guard refuses breaking min_reader_major > rollback_major.
    {
        OpenOptions guarded_opts;
        guarded_opts.manifest.store_major = 2;
        guarded_opts.manifest.rollback_major = 1;
        guarded_opts.manifest.enforce_additive_writes = true;
        guarded_opts.manifest.kinds["cards"] = SchemaVersion{2, 0, 1};

        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "store", guarded_opts, s).is_ok());
        CHECK(s->transact([](Transaction& tx) {
            return tx.put("cards", "c2", bytes_of("breaking"), SchemaVersion{2, 0, 2});
        }).code() == Status::Code::Refused);
        CHECK(s->close().is_ok());
    }

    // 4. Explicit breaking migration (enforce_additive_writes = false) makes v1 reader refuse loudly!
    {
        OpenOptions breaking_opts;
        breaking_opts.manifest.store_major = 2;
        breaking_opts.manifest.enforce_additive_writes = false;
        breaking_opts.manifest.kinds["cards"] = SchemaVersion{2, 0, 2};
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "store", breaking_opts, s).is_ok());
        CHECK(s->transact([](Transaction& tx) {
            return tx.put("cards", "c3", bytes_of("v2-only"), SchemaVersion{2, 0, 2});
        }).is_ok());
        CHECK(s->close().is_ok());

        OpenOptions v1_reader;
        v1_reader.manifest.store_major = 1;
        v1_reader.manifest.kinds["cards"] = SchemaVersion{1, 0, 1};
        std::unique_ptr<Store> rejected;
        Status st = Store::open(mem, "store", v1_reader, rejected);
        CHECK(st.code() == Status::Code::Refused);
        CHECK(rejected == nullptr);
    }

    // 5. Core Layer 7 rollback compatibility manifest gate check.
    SchemaManifest older_m;
    older_m.store_major = 1;
    older_m.kinds["cards"] = SchemaVersion{1, 0, 1};

    SchemaManifest additive_m;
    additive_m.store_major = 1;
    additive_m.min_reader_major = 1;
    additive_m.kinds["cards"] = SchemaVersion{1, 3, 1};
    CHECK(SchemaManifest::rollback_compatible(additive_m, older_m).is_ok());

    SchemaManifest breaking_m;
    breaking_m.store_major = 2;
    breaking_m.min_reader_major = 1;
    breaking_m.kinds["cards"] = SchemaVersion{2, 0, 2};
    CHECK(SchemaManifest::rollback_compatible(breaking_m, older_m).code() == Status::Code::Refused);
    std::printf("  PASS test_schema_additive_rollback_and_breaking_refusal\n");
}

void test_mixed_schema_reader_floor() {
    for (bool compact : {false, true}) {
        MemFs mem;
        OpenOptions writer;
        writer.manifest.store_major = 2;
        writer.manifest.rollback_major = 2;
        writer.manifest.kinds["cards"] = SchemaVersion{2, 0, 2};
        std::unique_ptr<Store> store;
        CHECK(Store::open(mem, "mixed", writer, store).is_ok());
        CHECK(store->transact([](Transaction& tx) {
            // Both records survive. Key order puts the less restrictive schema last.
            Status first = tx.put("cards", "a", bytes_of("requires-v2"), SchemaVersion{2, 0, 2});
            if (!first.is_ok()) return first;
            return tx.put("cards", "z", bytes_of("additive"), SchemaVersion{2, 1, 1});
        }).is_ok());
        if (compact) CHECK(store->compact().is_ok());
        CHECK(store->close().is_ok());

        // Same store format, older kind reader. A batch header alone cannot decide this.
        OpenOptions reader = writer;
        reader.read_only = true;
        reader.manifest.kinds["cards"] = SchemaVersion{1, 0, 1};
        CHECK(Store::open(mem, "mixed", reader, store).code() == Status::Code::Refused);
        CHECK(!store);
        reader.manifest.store_major = 1;
        reader.manifest.rollback_major = 1;
        CHECK(Store::open(mem, "mixed", reader, store).code() == Status::Code::Refused);
        CHECK(!store);

        CHECK(Store::open(mem, "mixed", writer, store).is_ok());
        auto a = store->get("cards", "a");
        auto z = store->get("cards", "z");
        CHECK(a && str_of(a->value) == "requires-v2");
        CHECK(z && str_of(z->value) == "additive");
        CHECK(store->close().is_ok());
    }
}

void test_single_writer_memfs_and_dir_removed() {
    MemFs mem;
    std::unique_ptr<Store> s1;
    CHECK(Store::open(mem, "store", OpenOptions{}, s1).is_ok());

    std::unique_ptr<Store> s2;
    Status busy = Store::open(mem, "store", OpenOptions{}, s2);
    CHECK(busy.code() == Status::Code::Busy);
    CHECK(s2 == nullptr);

    mem.set_unlockable(true);
    std::unique_ptr<Store> s3;
    CHECK(Store::open(mem, "other", OpenOptions{}, s3).code() == Status::Code::Failed);
    mem.set_unlockable(false);

    // Removing held store directory fails the next commit cleanly without silent data loss.
    mem.mark_dir_removed("store");
    Status gone = s1->transact([](Transaction& tx) { return tx.put("k", "1", bytes_of("x")); });
    CHECK(gone.code() == Status::Code::Failed);
    std::printf("  PASS test_single_writer_memfs_and_dir_removed\n");
}

void test_os_real_flock_and_persistence() {
    namespace fs = std::filesystem;
    const fs::path base = fs::current_path() / "a2_os_test";
    fs::remove_all(base);
    fs::create_directories(base);

    const std::string store_dir = (base / "store").string();
    auto os = make_os_fs();

    // 1. Unlockable network FS check fails loudly.
    {
        PosixFsOptions nfs_opts;
        nfs_opts.test_fs_type = "nfs";
        auto nfs_fs = make_os_fs(nfs_opts);
        std::unique_ptr<Store> bad;
        CHECK(Store::open(*nfs_fs, store_dir, OpenOptions{}, bad).code() == Status::Code::Failed);
    }

    // 2. Exclusive OS lock holds across commits and blocks competing opener with Busy.
    std::unique_ptr<Store> s1;
    CHECK(Store::open(*os, store_dir, OpenOptions{}, s1).is_ok());
    CHECK(s1->transact([](Transaction& tx) {
        CHECK(tx.put("cards", "c1", bytes_of("persisted")).is_ok());
        CHECK(tx.put("fleet", "vision", bytes_of("ready")).is_ok());
        return Status::ok();
    }).is_ok());

    // Competing OS opener inside same process (separate open file description) receives Busy!
    {
        auto os2 = make_os_fs();
        std::unique_ptr<Store> s2;
        Status busy = Store::open(*os2, store_dir, OpenOptions{}, s2);
        CHECK(busy.code() == Status::Code::Busy);
        CHECK(s2 == nullptr);
    }

#if !defined(_WIN32)
    // 3. Verify flock exclusion across OS fork boundary as well, plus CLOEXEC non-inheritance.
    {
        const pid_t pid = ::fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            auto child_os = make_os_fs();
            std::unique_ptr<Store> child_s;
            Status cst = Store::open(*child_os, store_dir, OpenOptions{}, child_s);
            _exit(cst.code() == Status::Code::Busy ? 0 : 2);
        }
        int status = 0;
        CHECK(::waitpid(pid, &status, 0) == pid);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }

    // 4. Verify adopt_lock_fd swap handover on POSIX.
    {
        const int held_fd = s1->lock_descriptor();
        CHECK(held_fd >= 0);
        auto os_swap = make_os_fs();
        OpenOptions swap_opts;
        swap_opts.adopt_lock_fd = held_fd;
        std::unique_ptr<Store> adopted;
        CHECK(Store::open(*os_swap, store_dir, swap_opts, adopted).is_ok());
        CHECK(str_of(adopted->get("cards", "c1")->value) == "persisted");
        CHECK(adopted->close().is_ok());
    }
#endif

    CHECK(s1->close().is_ok());

    // 5. Reopen read-only with Shared lock: inspects data cleanly and refuses writes.
    {
        OpenOptions ro;
        ro.read_only = true;
        std::unique_ptr<Store> reader;
        CHECK(Store::open(*os, store_dir, ro, reader).is_ok());
        CHECK(str_of(reader->get("cards", "c1")->value) == "persisted");
        CHECK(reader->transact([](Transaction& tx) {
            return tx.put("cards", "c2", bytes_of("nope"));
        }).code() == Status::Code::Refused);
        CHECK(reader->compact().code() == Status::Code::Refused);

        PosixFsOptions immediate;
        immediate.reader_wait_ms = 0;
        auto peer_fs = make_os_fs(immediate);
        auto writer_fs = make_os_fs(immediate);
        std::unique_ptr<Store> peer, writer;
        CHECK(Store::open(*peer_fs, store_dir, ro, peer).is_ok());
        CHECK(Store::open(*writer_fs, store_dir, OpenOptions{}, writer).code() == Status::Code::Busy);
        CHECK(!writer);
        CHECK(reader->close().is_ok());
        CHECK(reader->close().is_ok());
        CHECK(Store::open(*writer_fs, store_dir, OpenOptions{}, writer).code() == Status::Code::Busy);
        CHECK(!writer);
        CHECK(str_of(peer->get("cards", "c1")->value) == "persisted");
        CHECK(!peer->get("cards", "c2"));
        peer.reset();
        CHECK(Store::open(*writer_fs, store_dir, OpenOptions{}, writer).is_ok());
        CHECK(Store::open(*peer_fs, store_dir, ro, peer).code() == Status::Code::Busy);
        CHECK(!peer);
        CHECK(writer->close().is_ok());
        CHECK(Store::open(*peer_fs, store_dir, ro, peer).is_ok());
    }

    // 6. Real compaction + reopen persistence check.
    {
        std::unique_ptr<Store> s2;
        CHECK(Store::open(*os, store_dir, OpenOptions{}, s2).is_ok());
        CHECK(s2->compact().is_ok());
        CHECK(s2->transact([](Transaction& tx) { return tx.put("cards", "c2", bytes_of("post-snap")); }).is_ok());
        CHECK(s2->close().is_ok());

        std::unique_ptr<Store> s3;
        CHECK(Store::open(*os, store_dir, OpenOptions{}, s3).is_ok());
        CHECK(s3->seq() == 2);
        CHECK(str_of(s3->get("cards", "c1")->value) == "persisted");
        CHECK(str_of(s3->get("cards", "c2")->value) == "post-snap");
        CHECK(s3->close().is_ok());
    }

    fs::remove_all(base);
    std::printf("  PASS test_os_real_flock_and_persistence\n");
}

#if !defined(_WIN32)
// lock_dir_at (row 5.3, the importer's pinned lock): the lock and its gate go to the directory the descriptor holds,
// even when the name it was opened by now is a link to a directory elsewhere (swapped between the check and the lock).
void test_os_lock_dir_at_follows_the_descriptor() {
    namespace fs = std::filesystem;
    const fs::path base = fs::current_path() / "a2_lock_at_test";
    fs::remove_all(base);
    fs::create_directories(base / "real");
    fs::create_directories(base / "elsewhere");
    const std::string real = (base / "real").string();
    const std::string moved = (base / "real-moved").string();
    const std::string elsewhere = (base / "elsewhere").string();
    const int fd = ::open(real.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    CHECK(fd >= 0);
    // The swap: the checked directory moves away and its name becomes a link to another directory.
    fs::rename(real, moved);
    fs::create_directory_symlink(elsewhere, real);

    std::unique_ptr<FileLock> held;
    CHECK(lock_dir_at(fd, real, LockMode::Exclusive, held).is_ok());
    CHECK(held != nullptr);
    CHECK(fs::exists(fs::path(moved) / kGateName));
    CHECK(!fs::exists(fs::path(elsewhere) / kGateName));
    {
        auto os = make_os_fs();
        std::unique_ptr<FileLock> other;
        CHECK(os->lock(moved, LockMode::Exclusive, other).code() == Status::Code::Busy);
        std::unique_ptr<FileLock> free_one;
        CHECK(os->lock(elsewhere, LockMode::Exclusive, free_one).is_ok());
    }
    held.reset();
    ::close(fd);

    // A descriptor that is not an open directory is refused.
    const std::string file = (base / "plain").string();
    std::FILE* f = std::fopen(file.c_str(), "w");
    CHECK(f != nullptr);
    if (f != nullptr) std::fclose(f);
    const int ffd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    std::unique_ptr<FileLock> none;
    CHECK(lock_dir_at(ffd, file, LockMode::Exclusive, none).code() == Status::Code::Failed);
    CHECK(lock_dir_at(-1, file, LockMode::Exclusive, none).code() == Status::Code::Failed);
    if (ffd >= 0) ::close(ffd);
    fs::remove_all(base);
}

void test_os_log_floor_truncation_and_torn_tail() {
    namespace fs = std::filesystem;
    const fs::path base = fs::current_path() / "a2_floor_test";
    fs::remove_all(base);
    fs::create_directories(base);
    const std::string store_dir = (base / "store").string();
    const std::string log_path = store_dir + "/log";
    auto os = make_os_fs();
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    const auto write = [&](const char* key) {
        return s->transact([&](Transaction& tx) { return tx.put("t", key, bytes_of("value")); });
    };
    CHECK(Store::open(*os, store_dir, opts, s).is_ok());
    CHECK(write("one").is_ok());
    const auto boundary = fs::file_size(log_path);
    CHECK(write("two").is_ok());
    Bytes full;
    CHECK(os->read_whole(log_path, full).is_ok());

    // Removing a complete frame is detectable on the real open file handle.
    CHECK(os->truncate_and_sync(log_path, boundary).is_ok());
    CHECK(write("three").code() == Status::Code::Refused);
    CHECK(fs::file_size(log_path) == boundary);
    CHECK(s->seq() == 2 && !s->get("t", "three"));

    std::unique_ptr<AppendFile> repair;
    CHECK(os->open_append(log_path, repair).is_ok());
    CHECK(repair->append(ByteSpan(full).subspan(boundary, full.size() - boundary)).is_ok());
    CHECK(repair->sync().is_ok());
    repair.reset();
    CHECK(write("three").is_ok());
    const auto committed_size = fs::file_size(log_path);
    CHECK(s->close().is_ok());

    // A write cut before publication can leave part of a frame past the floor.
    CHECK(os->open_append(log_path, repair).is_ok());
    CHECK(repair->append(ByteSpan(full).subspan(0, Journal::kBatchHeaderBytes - 1)).is_ok());
    CHECK(repair->sync().is_ok());
    repair.reset();
    const auto torn_size = fs::file_size(log_path);
    CHECK(torn_size > committed_size);
    opts.read_only = true;
    CHECK(Store::open(*os, store_dir, opts, s).is_ok());
    CHECK(s->seq() == 3 && s->list("t").size() == 3);
    CHECK(s->close().is_ok());
    CHECK(fs::file_size(log_path) == torn_size);
    opts.read_only = false;
    CHECK(Store::open(*os, store_dir, opts, s).is_ok());
    CHECK(fs::file_size(log_path) == committed_size && s->seq() == 3);
    CHECK(write("four").is_ok());
    CHECK(s->close().is_ok());
    CHECK(Store::open(*os, store_dir, opts, s).is_ok());
    CHECK(s->seq() == 4 && s->list("t").size() == 4);
    CHECK(s->close().is_ok());
    fs::remove_all(base);
    std::printf("  PASS test_os_log_floor_truncation_and_torn_tail\n");
}
#endif

void test_concurrent_threads_single_store() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "conc", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) {
        CHECK(tx.put("bal", "a", bytes_of("100")).is_ok());
        CHECK(tx.put("bal", "b", bytes_of("100")).is_ok());
        return Status::ok();
    }).is_ok());

    std::atomic<int> watch_events{0};
    s->watch(WatchFilter{"bal", ""}, [&](const WatchBatch& b) {
        watch_events.fetch_add(static_cast<int>(b.events.size()), std::memory_order_relaxed);
    });

    constexpr int kThreads = 4;
    constexpr int kTransfersPerThread = 25;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            for (int i = 0; i < kTransfersPerThread; ++i) {
                for (;;) {
                    auto tx = s->begin();
                    auto ra = tx->get("bal", "a");
                    auto rb = tx->get("bal", "b");
                    CHECK(ra.has_value() && rb.has_value());
                    int va = std::atoi(str_of(ra->value).c_str());
                    int vb = std::atoi(str_of(rb->value).c_str());
                    const int delta = ((t + i) % 2 == 0) ? 1 : -1;
                    va += delta;
                    vb -= delta;
                    CHECK(tx->put_if_version("bal", "a", bytes_of(std::to_string(va)), ra->version).is_ok());
                    CHECK(tx->put_if_version("bal", "b", bytes_of(std::to_string(vb)), rb->version).is_ok());
                    Status cs = tx->commit();
                    if (cs.is_ok()) break;
                    CHECK(cs.code() == Status::Code::Conflict);
                }
            }
        });
    }
    for (auto& w : workers) {
        w.join();
    }

    const int va = std::atoi(str_of(s->get("bal", "a")->value).c_str());
    const int vb = std::atoi(str_of(s->get("bal", "b")->value).c_str());
    CHECK(va + vb == 200);
    CHECK(s->seq() == 1 + kThreads * kTransfersPerThread);
    CHECK(watch_events.load() == kThreads * kTransfersPerThread * 2);
    CHECK(s->close().is_ok());
    std::printf("  PASS test_concurrent_threads_single_store\n");
}

} // namespace


void test_a2_hardening_atomic_decode_format_major_auto_compact_and_get_at_base() {
    // 1. Snapshot base / trimmed floor records remain readable via get_at across trims and compaction!
    {
        MemFs mem;
        OpenOptions opts;
        opts.max_history_entries = 3;
        opts.auto_compact_bytes = 0;
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "base", opts, s).is_ok());
        // tx 1: static record that will slide out of history_ into floor_records_
        CHECK(s->transact([](Transaction& tx) { return tx.put("cfg", "static", bytes_of("base-v1")); }).is_ok());
        // tx 2..5: 4 writes to another key push tx 1 out of the 3-entry history window (floor becomes 3)
        for (int i = 2; i <= 5; ++i) {
            CHECK(s->transact([i](Transaction& tx) {
                return tx.put("cfg", "hot", bytes_of("h-" + std::to_string(i)));
            }).is_ok());
        }
        CHECK(s->history_floor_seq() == 3);
        std::optional<Record> rec;
        CHECK(s->get_at("cfg", "static", 4, rec).is_ok() && rec.has_value() && str_of(rec->value) == "base-v1");

        // Now overwrite "static" at tx 6, compact, reopen, and check get_at(4) still sees "base-v1" and get_at(6) sees "base-v2"!
        CHECK(s->transact([](Transaction& tx) { return tx.put("cfg", "static", bytes_of("base-v2")); }).is_ok());
        CHECK(s->compact().is_ok());
        CHECK(s->close().is_ok());

        std::unique_ptr<Store> s2;
        CHECK(Store::open(mem, "base", opts, s2).is_ok());
        CHECK(s2->get_at("cfg", "static", 4, rec).is_ok() && rec.has_value() && str_of(rec->value) == "base-v1");
        CHECK(s2->get_at("cfg", "static", 6, rec).is_ok() && rec.has_value() && str_of(rec->value) == "base-v2");
    }

    // 2. Empty-payload snapshot with snapshot_seq > 0 still restores Store::seq() on open!
    {
        MemFs mem;
        CHECK(mem.make_dir("esnap").is_ok());
        Bytes snap(Journal::kSnapshotHeaderBytes, 0);
        put_u32(snap.data() + 0, 0x32414E53u); // "SNA2"
        put_u16(snap.data() + 4, 1);           // format_major = 1
        put_u16(snap.data() + 6, 1);           // min_reader_major = 1
        put_u64(snap.data() + 8, 42);          // snapshot_seq = 42
        put_u32(snap.data() + 16, 0);
        put_u32(snap.data() + 20, 0);          // empty payload
        put_u32(snap.data() + 24, crc32c({}));
        put_u32(snap.data() + 28, crc32c(ByteSpan(snap.data(), 28)));
        CHECK(mem.write_new("esnap/snapshot", snap).is_ok());

        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "esnap", OpenOptions{}, s).is_ok());
        CHECK(s->seq() == 42);

        // 3. format_major != 1 in snapshot header MUST be rejected!
        put_u16(snap.data() + 4, 2); // format_major = 2 (unknown wire envelope!)
        put_u32(snap.data() + 28, crc32c(ByteSpan(snap.data(), 28)));
        CHECK(s->close().is_ok());
        CHECK(mem.write_new("esnap/snapshot", snap).is_ok());
        std::unique_ptr<Store> bad_fmt;
        CHECK(!Store::open(mem, "esnap", OpenOptions{}, bad_fmt).is_ok());
    }

    // 4. Two-phase apply_batch_bytes: a batch with valid op 0 and invalid op 1 fails cleanly on recovery without partial state.
    {
        MemFs mem;
        CHECK(mem.make_dir("twophase").is_ok());
        Writer bw;
        bw.u32(2); // 2 ops
        bw.u8(static_cast<std::uint8_t>(HistoryOp::Put));
        bw.str("cfg");
        bw.str("must_not_apply");
        bw.u16(1); bw.u16(0); bw.u16(1);
        bw.bytes(bytes_of("partial"));
        bw.u8(99); // invalid raw_op on op #2!
        bw.str("cfg");
        bw.str("bad");
        Bytes payload = bw.take();

        Bytes frame(Journal::kBatchHeaderBytes + payload.size());
        put_u32(frame.data() + 0, 0x32425854u); // "TXB2"
        put_u16(frame.data() + 4, 1);
        put_u16(frame.data() + 6, 1);
        put_u64(frame.data() + 8, 1);
        put_u32(frame.data() + 16, 2);
        put_u32(frame.data() + 20, static_cast<std::uint32_t>(payload.size()));
        put_u32(frame.data() + 24, crc32c(payload));
        put_u32(frame.data() + 28, crc32c(ByteSpan(frame.data(), 28)));
        std::copy(payload.begin(), payload.end(), frame.begin() + Journal::kBatchHeaderBytes);
        CHECK(mem.write_new("twophase/log", frame).is_ok());

        std::unique_ptr<Store> s;
        CHECK(!Store::open(mem, "twophase", OpenOptions{}, s).is_ok());
    }

    // 5. Durable commit returns Ok even if optional post-commit auto-compaction fails!
    {
        class FailSnapshotFs final : public Fs {
        public:
            explicit FailSnapshotFs(MemFs& inner) : inner_(inner) {}
            Status make_dir(const std::string& d) override { return inner_.make_dir(d); }
            Status list(const std::string& d, std::vector<std::string>& n) override { return inner_.list(d, n); }
            Status read_whole(const std::string& p, Bytes& o) override { return inner_.read_whole(p, o); }
            Status write_new(const std::string& p, ByteSpan d) override {
                if (p.find("snapshot.tmp") != std::string::npos) return Status::failed("simulated ENOSPC on snapshot.tmp");
                return inner_.write_new(p, d);
            }
            Status rename(const std::string& a, const std::string& b) override { return inner_.rename(a, b); }
            Status remove(const std::string& p) override { return inner_.remove(p); }
            Status sync_dir(const std::string& d) override { return inner_.sync_dir(d); }
            Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* s) override {
                return inner_.open_append(p, o, s);
            }
            Status truncate_and_sync(const std::string& p, std::uint64_t b) override { return inner_.truncate_and_sync(p, b); }
            Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override { return inner_.lock(d, m, o); }
            Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override { return inner_.adopt_lock(d, fd, o); }
        private:
            MemFs& inner_;
        };
        MemFs mem;
        FailSnapshotFs ffs(mem);
        OpenOptions opts;
        opts.auto_compact_bytes = 1; // trigger auto-compact on every commit
        std::unique_ptr<Store> s;
        CHECK(Store::open(ffs, "ac", opts, s).is_ok());
        std::uint64_t cseq = 0;
        CHECK(s->transact([](Transaction& tx) { return tx.put("k", "a", bytes_of("durable")); }, &cseq).is_ok());
        CHECK(cseq == 1 && str_of(s->get("k", "a")->value) == "durable");
        CHECK(!s->compact().is_ok()); // explicit compact still surfaces the error
    }
    std::printf("  PASS test_a2_hardening_atomic_decode_format_major_auto_compact_and_get_at_base\n");
}


void test_failed_snapshot_waits_for_more_log_before_retry() {
    struct SnapshotFs final : MemFs {
        unsigned attempts = 0;
        Status write_new(const std::string& path, ByteSpan data) override {
            if (path == "retry/snapshot.tmp" && ++attempts == 1)
                return Status::failed("ENOSPC writing snapshot.tmp");
            return MemFs::write_new(path, data);
        }
    } fs;
    OpenOptions opts;
    opts.auto_compact_bytes = 512;
    std::unique_ptr<Store> store;
    CHECK(Store::open(fs, "retry", opts, store).is_ok());
    const auto put = [&](const Bytes& value) {
        CHECK(store->transact([&](Transaction& tx) { return tx.put("k", "a", value); }).is_ok());
    };
    put(Bytes(512, 'a'));
    const auto failed_at = store->log_bytes();
    CHECK(fs.attempts == 1 && !store->failed() && failed_at >= opts.auto_compact_bytes);
    put(bytes_of("small"));
    CHECK(fs.attempts == 1 && store->log_bytes() > failed_at && store->seq() == 2);
    put(Bytes(512, 'b'));
    CHECK(fs.attempts == 2 && store->log_bytes() == 0 && store->seq() == 3);
    std::printf("  PASS test_failed_snapshot_waits_for_more_log_before_retry\n");
}

void test_history_byte_cap_and_non_poisoning_compaction_h5() {
    // 1. Failed post-commit auto-compaction (e.g. ENOSPC on snapshot.tmp) must NOT poison the live Store:
    //    subsequent transactions must keep committing cleanly against the intact log.
    {
        class EnospcSnapshotFs : public Fs {
        public:
            explicit EnospcSnapshotFs(MemFs& inner) : inner_(inner) {}
            Status make_dir(const std::string& d) override { return inner_.make_dir(d); }
            Status list(const std::string& d, std::vector<std::string>& o) override { return inner_.list(d, o); }
            Status read_whole(const std::string& p, Bytes& o) override { return inner_.read_whole(p, o); }
            Status write_new(const std::string& p, ByteSpan d) override {
                if (p.find("snapshot.tmp") != std::string::npos) {
                    return Status::failed("ENOSPC writing snapshot.tmp");
                }
                return inner_.write_new(p, d);
            }
            Status rename(const std::string& a, const std::string& b) override { return inner_.rename(a, b); }
            Status remove(const std::string& p) override { return inner_.remove(p); }
            Status sync_dir(const std::string& d) override { return inner_.sync_dir(d); }
            Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* s) override {
                return inner_.open_append(p, o, s);
            }
            Status truncate_and_sync(const std::string& p, std::uint64_t b) override { return inner_.truncate_and_sync(p, b); }
            Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override { return inner_.lock(d, m, o); }
            Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override { return inner_.adopt_lock(d, fd, o); }
        private:
            MemFs& inner_;
        };
        MemFs mem;
        EnospcSnapshotFs ffs(mem);
        OpenOptions opts;
        opts.auto_compact_bytes = 1; // trigger auto-compact on every commit
        std::unique_ptr<Store> s;
        CHECK(Store::open(ffs, "h5_enospc", opts, s).is_ok());
        for (int i = 1; i <= 5; ++i) {
            std::uint64_t cseq = 0;
            Status st = s->transact([&](Transaction& tx) {
                return tx.put("bus", "primary", bytes_of("state-" + std::to_string(i)));
            }, &cseq);
            if (!st.is_ok()) {
                std::fprintf(stderr, "H5 commit #%d failed after auto-compact error: %s\n", i, st.message().c_str());
            }
            CHECK(st.is_ok());
            CHECK(cseq == static_cast<std::uint64_t>(i));
        }
        CHECK(!s->compact().is_ok()); // explicit compact still reports ENOSPC
        // Even after an explicit compact() ENOSPC, the live store remains writable!
        CHECK(s->transact([](Transaction& tx) {
            return tx.put("bus", "primary", bytes_of("state-6"));
        }).is_ok());
        CHECK(s->close().is_ok());

        // Reopen verifies all 6 commits survived durably in the log.
        std::unique_ptr<Store> reopened;
        CHECK(Store::open(mem, "h5_enospc", OpenOptions{}, reopened).is_ok());
        CHECK(reopened->seq() == 6);
        CHECK(str_of(reopened->get("bus", "primary")->value) == "state-6");
        CHECK(reopened->close().is_ok());
    }

    // 2. Repeated large-value overwrites (like bus_state) must stay bounded in snapshot size via max_history_bytes
    //    even while entry count stays far below max_history_entries (10,000).
    {
        MemFs mem;
        OpenOptions opts;
        CHECK(opts.max_history_bytes == 16u * 1024u * 1024u); // default byte cap enabled
        opts.max_history_entries = 10000;
        opts.max_history_bytes = 256u * 1024u;
        opts.auto_compact_bytes = 0; // manual compact below
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "h5_bytes", opts, s).is_ok());
        const Bytes blob(64u * 1024u, static_cast<std::uint8_t>('B'));
        // 20 overwrites of 64 KiB = 1.28 MiB of raw writes, exceeding 256 KiB max_history_bytes
        // while staying far below max_history_entries (10,000).
        for (int i = 0; i < 20; ++i) {
            CHECK(s->transact([&](Transaction& tx) {
                return tx.put("bus_state", "primary", blob);
            }).is_ok());
        }
        CHECK(s->compact().is_ok());
        const std::uint64_t snap_bytes = mem.durable_size("h5_bytes/snapshot");
        if (snap_bytes > 400u * 1024u) {
            std::fprintf(stderr, "H5 snapshot bloated to %llu bytes (> 400 KiB)\n",
                         static_cast<unsigned long long>(snap_bytes));
        }
        CHECK(snap_bytes <= 400u * 1024u);
        CHECK(s->history_floor_seq() > 1);
        CHECK(s->get("bus_state", "primary")->value.size() == blob.size());
        CHECK(s->close().is_ok());
    }

    // 3. History trim dropping ALL entries into floor_records_ (e.g. a single tx exceeding max_history_bytes
    //    or max_history_entries == 0): floor MUST stay <= seq() and get_at(seq()) MUST answer from floor_records_.
    {
        MemFs mem;
        OpenOptions opts;
        opts.max_history_bytes = 64; // smaller than the 128-byte value below -> entire tx trims into floor_records_
        opts.auto_compact_bytes = 0;
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "h5_all_trimmed", opts, s).is_ok());
        const Bytes val1(128, static_cast<std::uint8_t>('X'));
        const Bytes val2(128, static_cast<std::uint8_t>('Y'));
        CHECK(s->transact([&](Transaction& tx) { return tx.put("k", "a", val1); }).is_ok());
        CHECK(s->transact([&](Transaction& tx) { return tx.put("k", "a", val2); }).is_ok());
        CHECK(s->seq() == 2);
        if (s->history_floor_seq() > s->seq()) {
            std::fprintf(stderr, "H5 floor %llu exceeded seq %llu!\n",
                         static_cast<unsigned long long>(s->history_floor_seq()),
                         static_cast<unsigned long long>(s->seq()));
        }
        CHECK(s->history_floor_seq() <= s->seq());
        std::optional<Record> rec;
        Status st = s->get_at("k", "a", s->seq(), rec);
        if (!st.is_ok()) {
            std::fprintf(stderr, "H5 get_at(seq=%llu) failed: %s\n",
                         static_cast<unsigned long long>(s->seq()), st.message().c_str());
        }
        CHECK(st.is_ok());
        CHECK(rec.has_value() && rec->value == val2);
        CHECK(s->close().is_ok());
    }

    // 4. Slow poll_watches watcher behind history_floor_seq_ MUST receive an explicit truncation/resync signal
    //    (never silently skip trimmed transactions).
    {
        MemFs mem;
        OpenOptions opts;
        opts.max_history_entries = 10000;
        opts.max_history_bytes = 256; // trims older 128-byte transactions
        opts.auto_compact_bytes = 0;
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "h5_slow_watch", opts, s).is_ok());
        for (int i = 1; i <= 6; ++i) {
            const Bytes val(128, static_cast<std::uint8_t>('A' + i));
            CHECK(s->transact([&](Transaction& tx) { return tx.put("k", "w", val); }).is_ok());
        }
        CHECK(s->history_floor_seq() > 1);
        std::vector<WatchEvent> evs;
        Status pst = s->poll_watches(0, evs);
        CHECK(pst.code() == Status::Code::NotFound);
        CHECK(pst.message().find("resync") != std::string::npos);
        CHECK(evs.empty());

        // A caught-up watcher at seq() is NOT truncated.
        CHECK(s->poll_watches(s->seq(), evs).is_ok() && evs.empty());
        CHECK(s->close().is_ok());
    }
    std::printf("  PASS test_history_byte_cap_and_non_poisoning_compaction_h5\n");
}

// A new store's directory is in its parent for good before the store is said to be open; a store that is there already
// asks nothing of it.
class ParentFs final : public MemFs {
public:
    std::vector<std::string> synced;
    bool refuse = false;
    Status sync_dir(const std::string& dir) override {
        synced.push_back(dir);
        if (dir != "state") return MemFs::sync_dir(dir);
        return refuse ? Status::failed("the made-up disk did not sync " + dir) : Status::ok();
    }
};

void test_a_new_stores_directory_is_on_the_disk() {
    ParentFs fs;
    std::unique_ptr<Store> s;
    fs.refuse = true;
    CHECK(!Store::open(fs, "state/store", OpenOptions{}, s).is_ok());
    CHECK(s == nullptr);
    fs.refuse = false;
    fs.synced.clear();
    CHECK(Store::open(fs, "state/store", OpenOptions{}, s).is_ok());
    CHECK(std::count(fs.synced.begin(), fs.synced.end(), std::string("state")) == 1);
    CHECK(s->transact([](Transaction& tx) { return tx.put("k", "1", Bytes{'1'}); }).is_ok());
    s.reset();
    fs.synced.clear();
    fs.refuse = true;
    CHECK(Store::open(fs, "state/store", OpenOptions{}, s).is_ok());
    CHECK(std::count(fs.synced.begin(), fs.synced.end(), std::string("state")) == 0);
}

void test_watch_after_history_refills() {
    MemFs mem;
    OpenOptions opts;
    opts.max_history_bytes = 64;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "refill", opts, s).is_ok());
    const Bytes large(128, 1);
    CHECK(s->transact([&](Transaction& tx) { return tx.put("k", "a", large); }).is_ok());
    CHECK(s->history().empty());
    CHECK(s->transact([](Transaction& tx) { return tx.put("k", "a", Bytes{2}); }).is_ok());

    auto check_window = [&] {
        std::optional<Record> rec;
        CHECK(s->get_at("k", "a", 1, rec).is_ok() && rec && rec->value == large);
        std::vector<WatchEvent> events;
        CHECK(s->poll_watches(1, events).is_ok());
        CHECK(events.size() == 1 && events.front().tx_seq == 2);
        CHECK(s->poll_watches(0, events).code() == Status::Code::NotFound);
        CHECK(events.empty());
    };
    check_window();
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "refill", opts, s).is_ok());
    check_window();
    CHECK(s->close().is_ok());
}

int main(int argc, char** argv) {
    bool run_unit = true;
    bool run_func = true;
    if (argc > 1) {
        if (std::strcmp(argv[1], "--unit") == 0) {
            run_func = false;
        } else if (std::strcmp(argv[1], "--functional") == 0) {
            run_unit = false;
        }
    }

    if (run_unit) {
        test_watch_after_history_refills();
        test_a_new_stores_directory_is_on_the_disk();
        std::printf("Running app_store unit tests:\n");
        test_codec_and_crc32c();
        test_retention_budget_after_reopen();
        test_list_ordered_overlay();
        test_watch_cursor_transaction_boundaries();
        test_transact_callback_refusal();
        test_sync_failure_ack_and_recovery();
        test_live_unwatch_and_failed_append();
        test_multi_record_atomic_transaction();
        test_prefix_list_overlay();
        test_optimistic_cas_and_rollback();
        test_stale_cas_after_recreate();
        test_torn_tail_crash_recovery();
        test_torn_tail_with_embedded_valid_frame_h4();
        test_mid_log_corruption_fails_loudly();
        test_legacy_floor_enrollment();
        test_committed_log_floor_and_restore();
        test_committed_damaged_tail_aside_stops();
        test_floor_publish_failures();
        test_crash_after_parallel_floor_staging();
        test_sync_and_write_io_failures();
        test_history_pages_keep_matching_transactions_whole();
        test_bounded_history_and_point_in_time();
        test_auto_compaction_waits_for_the_snapshot_size();
        test_auto_compaction_default_and_disabled();
        test_auto_compaction_rechecks_after_watch();
        test_auto_compaction_snapshot_floor_is_capped();
        test_disk_headroom_can_skip_a_snapshot_but_not_a_commit();
        test_snapshot_compaction_and_crashes();
        test_watches_only_after_durability();
        test_filtered_watch_after_history_refills();
        test_schema_additive_rollback_and_breaking_refusal();
        test_disk_kinds_is_a_copy_taken_under_the_lock();
        test_mixed_schema_reader_floor();
        test_single_writer_memfs_and_dir_removed();
        test_a2_hardening_atomic_decode_format_major_auto_compact_and_get_at_base();
        test_failed_snapshot_waits_for_more_log_before_retry();
        test_history_byte_cap_and_non_poisoning_compaction_h5();
    }
    if (run_func) {
        std::printf("Running app_store functional tests:\n");
        test_os_real_flock_and_persistence();
#if !defined(_WIN32)
        test_os_log_floor_truncation_and_torn_tail();
        test_os_lock_dir_at_follows_the_descriptor();
#endif
        test_concurrent_threads_single_store();
    }

    CHECK(g_checks.load() > 0);
    std::printf("ALL PASSED (%d assertions)\n", g_checks.load());
    return 0;
}
