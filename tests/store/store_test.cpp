// Unit tests of the server's durable state (src/store/). Everything runs on MemFs, in memory: no time, no sockets, no
// network, no files. Crashes are injected at every mutating filesystem call of each scenario, and each crash is taken
// through several plans (MemFs::plan), so that every write and sync point is a crash point.
//
//   store_test --growth   opt-in store measurements for docs/store-growth.md
//   store_test            runs every group
//   store_test <group>    runs one: codec memfs journal journal_crash store ids store_crash driver migrate dequeue
//                         formats instance lock start_order

#include "server/start_order.h"
#include "store/codec.h"
#include "store/fs.h"
#include "store/journal.h"
#include "store/store.h"
#include "fixtures/entry_time_store.h"
#include "fixtures/main_store.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::store;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

#define CHECK_OK(expr)                                                                                   \
    do {                                                                                                 \
        Status s_ = (expr);                                                                              \
        if (!s_.is_ok()) {                                                                               \
            std::fprintf(stderr, "%s:%d: %s failed: %s\n", __FILE__, __LINE__, #expr, s_.message().c_str()); \
            ++failures;                                                                                  \
        }                                                                                                \
    } while (0)

Bytes bytes_of(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

std::span<const std::uint8_t> span_of(const std::string& s) {
    return std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

// ---- codec ----

void test_codec() {
    CHECK(crc32c(span_of("123456789")) == 0xE3069283u);
    CHECK(crc32c(span_of("")) == 0);
    CHECK(crc32c(span_of("6789"), crc32c(span_of("12345"))) == 0xE3069283u);

    Writer w;
    w.u8(7);
    w.u32(0xDEADBEEF);
    w.u64(0x0102030405060708ull);
    w.str("hello");
    Reader r(w.out());
    CHECK(r.u8() == 7);
    CHECK(r.u32() == 0xDEADBEEF);
    CHECK(r.u64() == 0x0102030405060708ull);
    CHECK(r.str() == "hello");
    CHECK(r.ok() && r.done());
    CHECK(r.u32() == 0);
    CHECK(!r.ok());
    Bytes trunc(w.out().begin(), w.out().begin() + 15);
    Reader r2(trunc);
    r2.u8();
    r2.u32();
    r2.u64();
    CHECK(r2.str().empty());
    CHECK(!r2.ok());
}

// ---- MemFs ----

void test_memfs() {
    MemFs fs;
    CHECK_OK(fs.make_dir("d"));
    CHECK_OK(fs.create("d/a"));
    CHECK_OK(fs.append("d/a", span_of("hello")));
    // nothing synced: the create and the bytes go
    {
        MemFs c = fs;
        c.crash(c.plan_all(false));
        CHECK(!c.has("d/a"));
    }
    // kept: everything
    {
        MemFs c = fs;
        c.crash(c.plan_all(true));
        CHECK(c.data("d/a") == bytes_of("hello"));
    }
    CHECK_OK(fs.sync_dir("d"));
    CHECK_OK(fs.sync("d/a"));
    CHECK_OK(fs.append("d/a", span_of("world")));
    // a torn write: the synced bytes, three more, the second of them damaged
    {
        MemFs c = fs;
        MemFs::CrashPlan p;
        p.files["d/a"] = MemFs::FileFate{false, 3, 6, 7};
        c.crash(p);
        Bytes want = bytes_of("hellowor");
        want[6] ^= 0xA5;
        CHECK(c.data("d/a") == want);
        CHECK(c.durable("d/a") == want);
    }
    // a rename is atomic, and kept or not as one change
    CHECK_OK(fs.create("d/b"));
    CHECK_OK(fs.sync("d/b"));
    CHECK_OK(fs.rename("d/b", "d/a"));
    CHECK(fs.data("d/a").empty());
    {
        MemFs c = fs;
        MemFs::CrashPlan p;
        p.dir_keep["d"] = {false, true};  // the create lost, the rename kept: the name a goes to b's file
        c.crash(p);
        CHECK(c.has("d/a") && !c.has("d/b"));
        CHECK(c.data("d/a").empty());
    }
    {
        MemFs c = fs;
        MemFs::CrashPlan p;
        p.dir_keep["d"] = {true, false};
        p.files["d/a"] = MemFs::FileFate{false, 100, 0, 0};
        c.crash(p);
        CHECK(c.has("d/a") && c.has("d/b"));
        CHECK(c.data("d/a") == bytes_of("helloworld"));
    }
    // crash injection: the k-th call fails and every later one too
    MemFs f2;
    CHECK_OK(f2.make_dir("x"));
    f2.fail_at(2);
    CHECK_OK(f2.create("x/1"));
    CHECK(!f2.create("x/2").is_ok());
    CHECK(f2.crashed());
    CHECK(!f2.create("x/3").is_ok());
    f2.crash(f2.plan_all(true));
    CHECK(!f2.crashed());
    CHECK(f2.has("x/1") && !f2.has("x/2"));
    // truncate kept or lost
    MemFs f3;
    CHECK_OK(f3.make_dir("t"));
    CHECK_OK(f3.create("t/f"));
    CHECK_OK(f3.append("t/f", span_of("abcdef")));
    CHECK_OK(f3.sync("t/f"));
    CHECK_OK(f3.sync_dir("t"));
    CHECK_OK(f3.truncate("t/f", 2));
    {
        MemFs c = f3;
        c.crash(c.plan_all(false));
        CHECK(c.data("t/f") == bytes_of("abcdef"));
    }
    {
        MemFs c = f3;
        c.crash(c.plan_all(true));
        CHECK(c.data("t/f") == bytes_of("ab"));
    }
    std::vector<std::string> names;
    CHECK_OK(f3.list("t", names));
    CHECK(names.size() == 1 && names[0] == "f");
    CHECK(f3.list("nope", names).code() == Status::Code::NotFound);
}

// ---- journal ----

std::string rec_text(std::uint64_t i) {
    return "record " + std::to_string(i) + std::string(i % 7, '.');
}

struct OpenedJournal {
    std::unique_ptr<Journal> j;
    Journal::Recovery rec;
    Status st;
};

OpenedJournal open_journal(MemFs& fs) {
    OpenedJournal o;
    o.j = std::make_unique<Journal>(fs, "j");
    o.st = o.j->open(o.rec);
    return o;
}

// What the journal holds: the snapshot's own text (the test's snapshots list the records they stand for, one per
// line) and the records after it.
std::vector<std::string> contents(const Journal::Recovery& rec) {
    std::vector<std::string> out;
    std::string snap(rec.snapshot.begin(), rec.snapshot.end());
    std::size_t at = 0;
    while (at < snap.size()) {
        std::size_t nl = snap.find('\n', at);
        out.push_back(snap.substr(at, nl - at));
        at = nl + 1;
    }
    for (const Bytes& b : rec.records)
        out.push_back(std::string(b.begin(), b.end()));
    return out;
}

std::string snapshot_of(const std::vector<std::string>& recs) {
    std::string s;
    for (const std::string& r : recs)
        s += r + "\n";
    return s;
}

// A whole snapshot file standing for records 1..seq (journal.h's layout), as a disk or a restore could leave it.
Bytes snapshot_file(std::uint64_t seq, const std::string& payload) {
    Bytes out(Journal::kSnapshotHeader + payload.size());
    put_u32(out.data(), 0x4E53584E);  // "NXSN"
    put_u32(out.data() + 4, 1);
    put_u64(out.data() + 8, seq);
    put_u32(out.data() + 16, std::uint32_t(payload.size()));
    std::copy(payload.begin(), payload.end(), out.begin() + Journal::kSnapshotHeader);
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(out.data(), 20));
    crc = crc32c(std::span<const std::uint8_t>(out.data() + Journal::kSnapshotHeader, payload.size()), crc);
    put_u32(out.data() + 20, crc);
    return out;
}

// A whole record numbered seq (journal.h's layout).
Bytes record_file(std::uint64_t seq, const std::string& payload) {
    Bytes out(Journal::kRecordHeader + payload.size());
    put_u32(out.data(), std::uint32_t(payload.size()));
    put_u64(out.data() + 8, seq);
    std::copy(payload.begin(), payload.end(), out.begin() + Journal::kRecordHeader);
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(out.data(), 4));
    crc = crc32c(std::span<const std::uint8_t>(out.data() + 8, out.size() - 8), crc);
    put_u32(out.data() + 4, crc);
    return out;
}

// A journal directory holding `snap` as its snapshot and `log` as its log.
MemFs journal_disk(const Bytes& snap, const Bytes& log) {
    MemFs fs;
    CHECK_OK(fs.make_dir("j"));
    CHECK_OK(fs.write_new("j/snapshot", snap));
    CHECK_OK(fs.write_new("j/log", log));
    return fs;
}

// Record numbers are u64 and never wrap. The highest, 2^64 - 1, is the last a journal takes: append refuses past it
// (never record 0 after it) and compaction refuses there, both Refused with nothing changed. Data never becomes
// unreadable: a journal at the highest number opens, every record and its snapshot readable, and takes no more.
void test_journal_seq_bound() {
    constexpr std::uint64_t kMax = UINT64_MAX;
    // The journal fuzzer's reproducer (journal_fuzz, CRgAAAAAAAAAAAAAAP//////////AAAAAAAAAAA=): a whole snapshot
    // numbered 2^64 - 1, empty, and an empty log. It opened, took record 0 next, and the open after that refused
    // ("the log ends at record 0 but the snapshot stands for records to 18446744073709551615"). Now it opens, readable,
    // and every append and compaction is refused, so the next open reads it the same.
    for (const std::string& payload : {std::string(), std::string("the state")}) {
        MemFs fs = journal_disk(snapshot_file(kMax, payload), Bytes{});
        {
            OpenedJournal o = open_journal(fs);
            CHECK_OK(o.st);
            CHECK(o.rec.snapshot_seq == kMax && o.rec.snapshot == bytes_of(payload) && o.rec.records.empty());
            CHECK(o.j->last_seq() == kMax && o.j->durable_seq() == kMax);
            const Status a = o.j->append(span_of("a"));
            CHECK(a.code() == Status::Code::Refused);
            CHECK(a.message().find("18446744073709551615") != std::string::npos);
            CHECK(o.j->compact(span_of("x")).code() == Status::Code::Refused);
            CHECK_OK(o.j->sync());
            CHECK(!o.j->failed() && o.j->last_seq() == kMax);
            CHECK(fs.data("j/log").empty() && fs.data("j/snapshot") == snapshot_file(kMax, payload));
        }
        OpenedJournal again = open_journal(fs);
        CHECK_OK(again.st);
        CHECK(again.rec.snapshot_seq == kMax && again.rec.snapshot == bytes_of(payload));
    }
    // One below the highest: the journal takes record 2^64 - 1, then refuses the next, and goes on (it is not failed).
    {
        MemFs fs = journal_disk(snapshot_file(kMax - 1, "s"), Bytes{});
        {
            OpenedJournal o = open_journal(fs);
            CHECK_OK(o.st);
            CHECK(o.j->last_seq() == kMax - 1);
            CHECK_OK(o.j->append(span_of("a")));
            CHECK(o.j->last_seq() == kMax);
            const Status full = o.j->append(span_of("b"));
            CHECK(full.code() == Status::Code::Refused);
            CHECK(full.message().find("18446744073709551615") != std::string::npos);
            CHECK(o.j->last_seq() == kMax && !o.j->failed());
            CHECK_OK(o.j->sync());
            CHECK(o.j->durable_seq() == kMax);
            CHECK(fs.data("j/log") == record_file(kMax, "a"));              // record 2^64 - 1, and no record 0
            // at 2^64 - 1 the journal takes no more records: compaction is refused too, and nothing changes on disk
            const Bytes snap = fs.data("j/snapshot");
            const Status c = o.j->compact(span_of("s\na"));
            CHECK(c.code() == Status::Code::Refused);
            CHECK(fs.data("j/snapshot") == snap && !fs.has("j/snapshot.tmp") && fs.data("j/log") == record_file(kMax, "a"));
            CHECK(!o.j->failed());
        }
        // opened again: the record is there, and the next is refused again
        OpenedJournal again = open_journal(fs);
        CHECK_OK(again.st);
        CHECK(again.j->last_seq() == kMax && again.rec.records.size() == 1);
        CHECK(again.j->append(span_of("b")).code() == Status::Code::Refused);
    }
    // A log whose record 2^64 - 1 is followed by a whole record numbered 0 (what main's wrapping append wrote, synced
    // and acknowledged): 0 does not follow 2^64 - 1, so the run ends at 2^64 - 1 and record 0 is never replayed as the
    // next record; but it is whole, so it is kept aside (log.cut.<last>) before the cut, never deleted.
    {
        Bytes log = record_file(kMax, "a");
        const Bytes zero = record_file(0, "b");
        log.insert(log.end(), zero.begin(), zero.end());
        MemFs fs = journal_disk(snapshot_file(kMax - 1, "s"), log);
        OpenedJournal o = open_journal(fs);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == kMax && o.rec.records.size() == 1);
        CHECK(o.rec.records.size() == 1 && o.rec.records[0] == bytes_of("a"));
        CHECK(o.rec.cut_bytes == zero.size());
        CHECK(o.rec.aside == "log.cut.18446744073709551615" && o.rec.aside_records == 1 && o.rec.aside_last == 0);
        CHECK(fs.has("j/log.cut.18446744073709551615") && fs.durable("j/log.cut.18446744073709551615") == zero);
        CHECK(fs.data("j/log") == record_file(kMax, "a"));
    }
}

void test_journal() {
    MemFs fs;
    {
        OpenedJournal o = open_journal(fs);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == 0);
        std::uint64_t calls = fs.calls();
        for (int i = 1; i <= 3; ++i)
            CHECK_OK(o.j->append(span_of(rec_text(std::uint64_t(i)))));
        // appended, not written: nothing reaches the filesystem until the sync
        CHECK(fs.calls() == calls);
        CHECK(fs.data("j/log").empty());
        CHECK(o.j->durable_seq() == 0);
        CHECK_OK(o.j->sync());
        CHECK(o.j->durable_seq() == 3);
        // the batch: one write and one flush
        CHECK(fs.calls() == calls + 2);
        CHECK(fs.durable("j/log").size() == o.j->log_bytes());
        CHECK(o.j->append(Bytes{}).code() == Status::Code::Refused);
        // past the payload limit (4 GiB; 4 bytes here): refused before anything is written, and the journal goes on
        o.j->test_max_payload(4);
        const std::uint64_t at = fs.calls();
        CHECK(o.j->append(span_of("12345")).code() == Status::Code::Refused);
        CHECK(o.j->compact(span_of("12345")).code() == Status::Code::Refused);
        CHECK(fs.calls() == at && !fs.has("j/snapshot") && !fs.has("j/snapshot.tmp") && !o.j->failed());
        CHECK(o.j->last_seq() == 3 && o.j->durable_seq() == 3);
        o.j->test_max_payload(Journal::kMaxPayload);
    }
    fs.crash(fs.plan_all(false));
    {
        OpenedJournal o = open_journal(fs);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == 3);
        std::vector<std::string> want = {rec_text(1), rec_text(2), rec_text(3)};
        CHECK(contents(o.rec) == want);
        // compaction: the snapshot stands for 1..3, the log starts again
        CHECK_OK(o.j->compact(span_of(snapshot_of(want))));
        CHECK(o.j->log_bytes() == 0);
        CHECK_OK(o.j->append(span_of(rec_text(4))));
        CHECK_OK(o.j->sync());
    }
    fs.crash(fs.plan_all(false));
    {
        OpenedJournal o = open_journal(fs);
        CHECK_OK(o.st);
        CHECK(o.rec.snapshot_seq == 3);
        CHECK(o.j->last_seq() == 4);
        std::vector<std::string> want = {rec_text(1), rec_text(2), rec_text(3), rec_text(4)};
        CHECK(contents(o.rec) == want);
    }

    // A flush that fails with an I/O error, and the process goes on to exit (no crash): the batch's bytes stay readable
    // in the page cache but never reach the disk. The journal cuts the batch off the log before it refuses, so the
    // next process reads only what is durable, and a record it then acknowledges is never built on bytes the disk
    // does not hold.
    {
        MemFs io;
        std::uint64_t durable_len = 0;
        {
            OpenedJournal o = open_journal(io);
            CHECK_OK(o.j->append(span_of(rec_text(1))));
            CHECK_OK(o.j->sync());
            durable_len = o.j->log_bytes();
            CHECK_OK(o.j->append(span_of(rec_text(2))));
            io.fail_sync_at(2);     // the batch's write, then its flush
            Status s = o.j->sync();
            CHECK(s.code() == Status::Code::Failed &&
                  s.message().find("injected I/O error on sync") != std::string::npos);
            CHECK(o.j->failed() && io.data("j/log").size() == durable_len);
        }
        io.exit();
        {
            OpenedJournal o = open_journal(io);
            CHECK_OK(o.st);
            CHECK(o.j->last_seq() == 1 && contents(o.rec) == std::vector<std::string>{rec_text(1)});
            CHECK_OK(o.j->append(span_of(rec_text(2))));
            CHECK_OK(o.j->sync());          // record 2, acknowledged
        }
        io.crash(io.plan_all(false));
        OpenedJournal o = open_journal(io);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == 2 && (contents(o.rec) == std::vector<std::string>{rec_text(1), rec_text(2)}));
    }
    // The same flush failing, and the cut back to the durable length failing too (Journal.tla TruncFail): the batch
    // stays in the log, and the journal says both errors and that the server must not start again until the disk
    // works. A restart of the machine then drops the batch, which never reached the disk, and nothing is lost.
    {
        MemFs io;
        std::uint64_t durable_len = 0;
        {
            OpenedJournal o = open_journal(io);
            CHECK_OK(o.j->append(span_of(rec_text(1))));
            CHECK_OK(o.j->sync());
            durable_len = o.j->log_bytes();
            CHECK_OK(o.j->append(span_of(rec_text(2))));
            io.fail_sync_at(2);
            io.fail_next_truncate();
            Status s = o.j->sync();
            CHECK(s.code() == Status::Code::Failed &&
                  s.message().find("injected I/O error on sync") != std::string::npos &&
                  s.message().find("injected I/O error on truncate") != std::string::npos &&
                  s.message().find("restart the server only once the disk works") != std::string::npos);
            CHECK(o.j->failed() && io.data("j/log").size() > durable_len);
            CHECK(!o.j->append(span_of(rec_text(3))).is_ok());
        }
        io.crash(io.plan_all(false));
        OpenedJournal o = open_journal(io);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == 1 && contents(o.rec) == std::vector<std::string>{rec_text(1)});
    }
    // A process that ends between a batch's write and its flush leaves the bytes readable and not durable: the next
    // open syncs the log before it trusts what it read, so that nothing it builds on is lost to a power cut.
    {
        MemFs ended;
        {
            OpenedJournal o = open_journal(ended);
            CHECK_OK(o.j->append(span_of(rec_text(1))));
            ended.fail_at(2);       // the process stops at the flush
            CHECK(!o.j->sync().is_ok());
        }
        ended.exit();
        CHECK(ended.durable("j/log").size() < ended.data("j/log").size());
        OpenedJournal o = open_journal(ended);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == 1 && o.j->durable_seq() == 1);
        CHECK(ended.durable("j/log") == ended.data("j/log"));
    }

    // A torn tail at every length and with every damaged byte: the synced records stay, whole unsynced records stay,
    // the rest is cut, and the log is truncated so that the next record follows cleanly.
    MemFs base;
    std::uint64_t synced_bytes = 0;
    std::uint64_t total = 0;
    {
        OpenedJournal o = open_journal(base);
        CHECK_OK(o.j->append(span_of(rec_text(1))));
        CHECK_OK(o.j->append(span_of(rec_text(2))));
        CHECK_OK(o.j->sync());
        synced_bytes = o.j->log_bytes();
        CHECK_OK(o.j->append(span_of(rec_text(3))));
        CHECK_OK(o.j->append(span_of(rec_text(4))));
        // records 3 and 4 written in one write, and the machine stops before the flush (the second call from here)
        base.fail_at(2);
        CHECK(!o.j->sync().is_ok());
        CHECK(base.data("j/log").size() == o.j->log_bytes());
        total = o.j->log_bytes();
    }
    std::uint64_t rec3_end = synced_bytes + Journal::kRecordHeader + rec_text(3).size();
    std::uint64_t cases = 0;
    for (std::uint64_t keep = 0; keep <= total - synced_bytes; ++keep) {
        for (std::uint64_t bad = synced_bytes; bad <= synced_bytes + keep; ++bad) {
            MemFs c = base;
            MemFs::CrashPlan p;
            p.dir_keep["j"] = {};
            bool damaged = bad < synced_bytes + keep;
            p.files["j/log"] = MemFs::FileFate{false, keep, damaged ? bad : 0, damaged ? bad + 1 : 0};
            c.crash(p);
            OpenedJournal o = open_journal(c);
            CHECK_OK(o.st);
            std::uint64_t end = synced_bytes + keep;
            std::uint64_t want = 2;
            if (end >= rec3_end && !(damaged && bad < rec3_end))
                want = 3;
            if (end == total && !damaged)
                want = 4;
            CHECK(o.j->last_seq() == want);
            CHECK(o.rec.records.size() == want);
            std::uint64_t cut_to = want == 2 ? synced_bytes : want == 3 ? rec3_end : total;
            CHECK(c.data("j/log").size() == cut_to);
            CHECK(o.rec.cut_bytes == end - cut_to);
            // record 4 whole past a damaged record 3: kept aside before the cut; a plain torn tail is not
            const bool aside = damaged && bad < rec3_end && end == total;
            CHECK(o.rec.aside == (aside ? "log.cut.2" : ""));
            CHECK(c.has("j/log.cut.2") == aside);
            CHECK(!aside || (o.rec.aside_records == 1 && o.rec.aside_last == 4 &&
                             c.durable("j/log.cut.2").size() == total - synced_bytes));
            // the next record follows the cut, and survives the next crash once synced
            CHECK_OK(o.j->append(span_of("next")));
            CHECK_OK(o.j->sync());
            c.crash(c.plan_all(false));
            OpenedJournal o2 = open_journal(c);
            CHECK_OK(o2.st);
            CHECK(o2.j->last_seq() == want + 1);
            CHECK(!o2.rec.records.empty() && std::string(o2.rec.records.back().begin(), o2.rec.records.back().end()) ==
                                                 "next");
            ++cases;
        }
    }
    CHECK(cases > 100);

    // A damaged snapshot is a disk fault: open refuses, and says so.
    {
        MemFs c = fs;
        c.corrupt("j/snapshot", 30);
        OpenedJournal o = open_journal(c);
        CHECK(o.st.code() == Status::Code::Failed);
        CHECK(o.st.message().find("snapshot is damaged") != std::string::npos);
    }
    // A damaged durable record, with acknowledged records on both sides of it: the log is cut there (the checksum
    // cannot tell damage from a torn tail), but the whole records past it are kept first, byte for byte, in a side
    // file synced and durably named, and the open says so. Damage to a header as much as to a payload.
    for (std::uint64_t hit : {std::uint64_t(3), std::uint64_t(16 + 2)}) {
        MemFs d;
        std::uint64_t rec3_at = 0;
        {
            OpenedJournal o = open_journal(d);
            for (std::uint64_t i = 1; i <= 5; ++i) {
                if (i == 3)
                    rec3_at = o.j->log_bytes();
                CHECK_OK(o.j->append(span_of(rec_text(i))));
                CHECK_OK(o.j->sync());
            }
        }
        const Bytes before = d.durable("j/log");
        d.corrupt("j/log", rec3_at + hit);
        OpenedJournal o = open_journal(d);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() == 2);
        CHECK(o.rec.aside == "log.cut.2" && o.rec.aside_records == 2 && o.rec.aside_last == 5);
        Bytes kept(before.begin() + std::ptrdiff_t(rec3_at), before.end());
        kept[std::size_t(hit)] ^= 0x5A;     // as the disk holds it
        CHECK(d.has("j/log.cut.2") && d.durable("j/log.cut.2") == kept);
        CHECK(d.data("j/log").size() == rec3_at);
        // durably named: a power cut now keeps the side file and the cut
        d.crash(d.plan_all(false));
        CHECK(d.has("j/log.cut.2") && d.durable("j/log.cut.2") == kept);
        OpenedJournal again = open_journal(d);
        CHECK_OK(again.st);
        CHECK(again.j->last_seq() == 2 && again.rec.aside.empty());
        // damage again at the same record: a new side file, never one written over
        CHECK_OK(again.j->append(span_of(rec_text(3))));
        CHECK_OK(again.j->append(span_of(rec_text(4))));
        CHECK_OK(again.j->sync());
        d.corrupt("j/log", rec3_at + hit);
        OpenedJournal third = open_journal(d);
        CHECK_OK(third.st);
        CHECK(third.rec.aside == "log.cut.2.1" && third.rec.aside_records == 1 && third.rec.aside_last == 4);
        CHECK(d.durable("j/log.cut.2") == kept);
    }
    // A compaction that stops after its snapshot is named, before log.new replaces the log, leaves the old log beside
    // a snapshot that holds every record in it. Damage inside that log then leaves a log that ends before the
    // snapshot's number though nothing is lost: open goes on from the snapshot, keeps the old log aside whole, and
    // empties it. With a record past the snapshot in the old log (appended after that compaction stopped), the same
    // damage would lose it, and open still refuses.
    {
        MemFs d;
        std::uint64_t rec2_at = 0;
        {
            OpenedJournal o = open_journal(d);
            CHECK_OK(o.j->append(span_of(rec_text(1))));
            CHECK_OK(o.j->sync());
            rec2_at = o.j->log_bytes();
            CHECK_OK(o.j->append(span_of(rec_text(2))));
            CHECK_OK(o.j->append(span_of(rec_text(3))));
            CHECK_OK(o.j->sync());
            d.fail_at(6);   // snapshot.tmp made, written, synced, renamed, the directory synced; then log.new
            CHECK(!o.j->compact(span_of(rec_text(1) + "\n" + rec_text(2) + "\n" + rec_text(3) + "\n")).is_ok());
        }
        d.crash(d.plan_all(true));
        CHECK(d.has("j/snapshot") && d.has("j/log") && !d.has("j/log.new"));
        MemFs later = d;    // the same disk, where the next server appends record 4 before the damage
        d.corrupt("j/log", rec2_at + Journal::kRecordHeader + 1);
        const Bytes old_log = d.data("j/log");
        {
            MemFs refused = d;
            Journal j(refused, "j", Journal::Fault::RefuseCovered);
            Journal::Recovery rec;
            CHECK(j.open(rec).code() == Status::Code::Failed);
        }
        OpenedJournal o = open_journal(d);
        CHECK_OK(o.st);
        CHECK(o.rec.from_snapshot && o.rec.snapshot_seq == 3 && o.rec.records.empty() && o.j->last_seq() == 3);
        CHECK(contents(o.rec) == (std::vector<std::string>{rec_text(1), rec_text(2), rec_text(3)}));
        CHECK(o.rec.aside == "log.cut.3" && o.rec.aside_records == 1 && o.rec.aside_last == 3);
        CHECK(d.durable("j/log.cut.3") == old_log && d.data("j/log").empty());
        CHECK_OK(o.j->append(span_of(rec_text(4))));
        CHECK_OK(o.j->sync());
        d.crash(d.plan_all(false));
        OpenedJournal again = open_journal(d);
        CHECK_OK(again.st);
        CHECK(again.j->last_seq() == 4 && !again.rec.from_snapshot &&
              (contents(again.rec) == std::vector<std::string>{rec_text(1), rec_text(2), rec_text(3), rec_text(4)}));

        {
            OpenedJournal o4 = open_journal(later);
            CHECK_OK(o4.st);
            CHECK_OK(o4.j->append(span_of(rec_text(4))));
            CHECK_OK(o4.j->sync());
        }
        later.corrupt("j/log", rec2_at + Journal::kRecordHeader + 1);
        OpenedJournal lost = open_journal(later);
        CHECK(lost.st.code() == Status::Code::Failed);
        CHECK(lost.st.message().find("snapshot stands for records to 3") != std::string::npos);
    }
    // A cut whose side file cannot be written leaves the log as it is, and the open says why.
    {
        MemFs d;
        std::uint64_t rec2_at = 0;
        {
            OpenedJournal o = open_journal(d);
            CHECK_OK(o.j->append(span_of(rec_text(1))));
            CHECK_OK(o.j->sync());
            rec2_at = o.j->log_bytes();
            CHECK_OK(o.j->append(span_of(rec_text(2))));
            CHECK_OK(o.j->append(span_of(rec_text(3))));
            CHECK_OK(o.j->sync());
        }
        d.corrupt("j/log", rec2_at + 3);
        const Bytes damaged = d.data("j/log");
        d.fail_at(1);       // the side file's create
        OpenedJournal o = open_journal(d);
        CHECK(o.st.code() == Status::Code::Failed);
        CHECK(o.st.message().find("could not be kept aside") != std::string::npos);
        CHECK(o.st.message().find("1 whole record after it (to record 3)") != std::string::npos);
        d.crash(d.plan_all(false));
        CHECK(d.data("j/log") == damaged);
    }
    // A log that ends before the snapshot's number, and a gap after it: refused.
    {
        MemFs c;
        OpenedJournal o = open_journal(c);
        CHECK_OK(o.j->append(span_of("a")));
        CHECK_OK(o.j->sync());
        MemFs d = c;  // the log holds record 1
        CHECK_OK(o.j->append(span_of("b")));
        CHECK_OK(o.j->append(span_of("c")));
        CHECK_OK(o.j->compact(span_of("a\nb\nc\n")));
        // put the old log (record 1 only) back beside the snapshot of 1..3
        MemFs e = c;
        CHECK_OK(e.remove("j/log"));
        CHECK_OK(e.create("j/log"));
        CHECK_OK(e.append("j/log", d.data("j/log")));
        OpenedJournal o2 = open_journal(e);
        CHECK(o2.st.code() == Status::Code::Failed);
        CHECK(o2.st.message().find("ends at record 1") != std::string::npos);
        // a log whose first record after the snapshot is 5: records 4 is missing
        MemFs g;
        OpenedJournal o3 = open_journal(g);
        for (int i = 0; i < 5; ++i)
            CHECK_OK(o3.j->append(span_of("x")));
        CHECK_OK(o3.j->sync());
        Bytes log = g.data("j/log");
        Bytes tail(log.begin() + 4 * (Journal::kRecordHeader + 1), log.end());  // record 5 alone
        MemFs h = c;
        CHECK_OK(h.remove("j/log"));
        CHECK_OK(h.create("j/log"));
        CHECK_OK(h.append("j/log", tail));
        OpenedJournal o4 = open_journal(h);
        CHECK(o4.st.code() == Status::Code::Failed);
        CHECK(o4.st.message().find("records 4 to 4 are missing") != std::string::npos);
    }
    // After a failed write the journal refuses everything until it is opened again.
    {
        MemFs c;
        OpenedJournal o = open_journal(c);
        CHECK_OK(o.j->append(span_of("a")));
        c.fail_at(1);
        CHECK(!o.j->sync().is_ok());
        CHECK(o.j->failed());
        c.crash(c.plan_all(true));
        CHECK(o.j->append(span_of("b")).code() == Status::Code::Failed);
        CHECK(o.j->append(span_of("b")).message().find("restart the server") != std::string::npos);
        Journal::Recovery rec;
        CHECK_OK(o.j->open(rec));
        CHECK_OK(o.j->append(span_of("b")));
    }
    test_journal_seq_bound();
}

// Runs `scenario` with a crash injected at each of its mutating calls in turn, each crash taken through several plans;
// `check` is given the filesystem after the crash. Returns the number of crashes taken.
std::uint64_t at_every_point(const MemFs& start, const std::function<void(MemFs&)>& scenario,
                             const std::function<void(MemFs&, std::uint64_t point)>& check) {
    std::uint64_t taken = 0;
    for (std::uint64_t point = 1;; ++point) {
        bool reached = false;
        for (std::uint64_t plan = 0; plan < 10; ++plan) {
            MemFs fs = start;
            fs.fail_at(point);
            scenario(fs);
            if (!fs.crashed())
                break;
            reached = true;
            if (plan == 0) {
                fs.crash(fs.plan_all(false));
            } else if (plan == 1) {
                fs.crash(fs.plan_all(true));
            } else {
                Rng rng(point * 131 + plan);
                fs.crash(fs.plan(rng));
            }
            check(fs, point);
            ++taken;
        }
        if (!reached)
            return taken;
    }
}

void test_journal_crash() {
    // A scenario of appends, syncs and two compactions; record i's text is rec_text(i). Acknowledged: what the last
    // successful sync made durable.
    std::uint64_t acked = 0;
    auto scenario = [&acked](MemFs& fs) {
        acked = 0;
        Journal j(fs, "j");
        Journal::Recovery rec;
        if (!j.open(rec).is_ok())
            return;
        std::vector<std::string> all;
        std::uint64_t n = 0;
        auto add = [&](int count) {
            for (int i = 0; i < count; ++i) {
                ++n;
                if (!j.append(span_of(rec_text(n))).is_ok())
                    return false;
                all.push_back(rec_text(n));
            }
            if (!j.sync().is_ok())
                return false;
            acked = j.durable_seq();
            return true;
        };
        if (!add(2) || !add(1))
            return;
        if (!j.compact(span_of(snapshot_of(all))).is_ok())
            return;
        if (!add(3))
            return;
        if (!j.append(span_of(rec_text(++n))).is_ok())
            return;
        all.push_back(rec_text(n));
        if (!j.compact(span_of(snapshot_of(all))).is_ok())
            return;
        acked = j.durable_seq();
        add(2);
    };
    std::uint64_t taken = at_every_point(MemFs(), scenario, [&acked](MemFs& fs, std::uint64_t point) {
        // Open again, crashing inside open at each of its calls too, then once cleanly.
        for (std::uint64_t k = 1; k <= 4; ++k) {
            MemFs c = fs;
            c.fail_at(k);
            Journal j(c, "j");
            Journal::Recovery rec;
            if (j.open(rec).is_ok())
                break;
            Rng rng(point + k);
            c.crash(c.plan(rng));
            OpenedJournal o = open_journal(c);
            CHECK_OK(o.st);
            CHECK(o.j->last_seq() >= acked);
        }
        OpenedJournal o = open_journal(fs);
        CHECK_OK(o.st);
        CHECK(o.j->last_seq() >= acked);
        std::vector<std::string> got = contents(o.rec);
        CHECK(got.size() == o.j->last_seq());
        for (std::size_t i = 0; i < got.size(); ++i)
            CHECK(got[i] == rec_text(i + 1));
        // and it goes on: a record after the recovered ones survives a crash
        CHECK_OK(o.j->append(span_of("after")));
        CHECK_OK(o.j->sync());
        fs.crash(fs.plan_all(false));
        OpenedJournal o2 = open_journal(fs);
        CHECK_OK(o2.st);
        CHECK(o2.j->last_seq() == got.size() + 1);
    });
    CHECK(taken > 200);
}



// ---- store ----

struct Opened {
    std::unique_ptr<Store> s;
    OpenReport report;
    Status st;
};

Opened open_store(MemFs& fs, StoreOptions options = {}) {
    Opened o;
    o.st = Store::open(fs, "store", options, o.s, &o.report);
    return o;
}

Change append(const std::string& text, std::uint8_t kind = 0, bool closed = true) {
    Change c;
    c.kind = Change::Kind::Append;
    c.entry = Entry{kind, text, closed};
    return c;
}

Change enqueue(const std::string& prompt) {
    Change c;
    c.kind = Change::Kind::Enqueue;
    c.prompt = prompt;
    return c;
}

// What a session is: with `ai_name`, the harness "claude" and the given settings.
Change info(const std::string& ai_name, const std::string& model = std::string()) {
    Change c;
    c.kind = Change::Kind::SetInfo;
    c.info = Info{ai_name, "claude", "", model, ""};
    return c;
}

// The changes of a step, with the session's info first: the step that makes it.
std::vector<Change> made(const std::string& ai_name, std::vector<Change> rest = {}) {
    rest.insert(rest.begin(), info(ai_name));
    return rest;
}

std::string texts(const Session* t) {
    if (t == nullptr)
        return "-";
    std::string out;
    for (const Entry& e : t->transcript)
        out += "[" + std::to_string(e.kind) + ":" + e.text + (e.closed ? "" : "+") + "]";
    out += "|";
    for (const std::string& q : t->queue)
        out += "[" + q + "]";
    const Driver& d = t->driver;
    if (d.next_turn != 1 || d.open_turn != 0 || !d.session.empty() || !d.waiting.empty()) {
        out += "|turn " + std::to_string(d.next_turn) + " open " + std::to_string(d.open_turn) + " session " + d.session;
        for (const std::string& p : d.waiting)
            out += "<" + p + ">";
    }
    return out;
}

std::string about(const Info& i) {
    return i.ai_name + "/" + i.harness + "/" + i.account + "/" + i.model + "/" + i.effort;
}

// A whole-state digest, to compare a recovered store with the states a scenario passed through.
std::string digest(const Store& s, const std::vector<std::string>& clients) {
    std::string d = "next " + std::to_string(s.next_session()) + " ";
    for (const auto& [id, t] : s.sessions()) {
        d += std::to_string(id) + "(" + about(t.info) + ")=" + texts(&t) + " ";
    }
    for (const std::string& c : clients)
        d += c + ":" + std::to_string(s.applied(c)) + " ";
    return d;
}

void test_store() {
    MemFs fs;
    Opened o = open_store(fs);
    CHECK_OK(o.st);
    CHECK(o.report.fresh);
    Store& s = *o.s;
    CHECK(s.session(1) == nullptr && s.applied("w1") == 0 && s.next_session() == 1);

    // a session made by its first step, here with a send: the prompt and the reply, with the window's counter
    std::vector<Change> send = {append("hello", 0), append("(received)", 1)};
    CHECK_OK(s.commit(1, made("ada", send), "w1", 1));
    CHECK(texts(s.session(1)) == "[0:hello][1:(received)]|");
    CHECK(about(s.session(1)->info) == "ada/claude///");
    CHECK(s.applied("w1") == 1 && s.next_session() == 2);
    std::vector<Change> queue = {enqueue("later")};
    CHECK_OK(s.commit(1, queue, "w1", 2));
    CHECK_OK(s.commit(2, made("bo", {append("open", 1, false)})));  // no client: the server's own change
    CHECK(texts(s.session(2)) == "[1:open+]|");

    // a session is made only at the next id, and only by a step whose first change is its info
    CHECK(s.commit(4, made("cy")).code() == Status::Code::Refused);
    CHECK(s.commit(3, std::vector<Change>{append("x")}).code() == Status::Code::Refused);
    CHECK(s.commit(3, std::vector<Change>{append("x"), info("cy")}).code() == Status::Code::Refused);
    CHECK(s.session(3) == nullptr && s.next_session() == 3);
    // a held session's info is replaced whole, and is not a new session
    CHECK_OK(s.commit(2, std::vector<Change>{info("bo", "fast")}));
    CHECK(about(s.session(2)->info) == "bo/claude//fast/" && s.next_session() == 3);
    CHECK(texts(s.session(2)) == "[1:open+]|");

    // exactly once: an action applied before, or one past a gap, is refused and changes nothing
    Status again = s.commit(1, send, "w1", 2);
    CHECK(again.code() == Status::Code::Refused);
    CHECK(again.message().find("next action is 3, not 2") != std::string::npos);
    CHECK(s.commit(1, send, "w1", 4).code() == Status::Code::Refused);
    CHECK(texts(s.session(1)) == "[0:hello][1:(received)]|[later]");
    // a refused action (a limit the server keeps) still counts: the counter moves, no session changes
    CHECK_OK(s.commit(0, std::vector<Change>{}, "w1", 3));
    CHECK(s.applied("w1") == 3 && s.sessions().size() == 2);
    CHECK_OK(s.commit(1, std::vector<Change>{append("A notice.", 2)}, "w2", 1));
    CHECK(s.applied("w2") == 1 && s.applied("w1") == 3);
    CHECK(s.commit(0, std::vector<Change>{append("x")}).code() == Status::Code::Refused);
    CHECK(s.commit(1, std::vector<Change>{}).code() == Status::Code::Refused);

    // durable: a crash that keeps nothing volatile loses nothing committed, the next id included
    std::string before = digest(s, {"w1", "w2"});
    o.s.reset();
    fs.crash(fs.plan_all(false));
    Opened o2 = open_store(fs);
    CHECK_OK(o2.st);
    CHECK(!o2.report.fresh && o2.report.records == 6 && o2.report.cut_bytes == 0 && o2.report.migrated == 0);
    CHECK(digest(*o2.s, {"w1", "w2"}) == before);
    CHECK_OK(o2.s->commit(1, send, "w1", 4));
    CHECK(o2.s->next_session() == 3);
    // an AI entry that goes on the block before it keeps that across a restart (its tail byte); one that does not, none
    Change goesOn = append("](f), done.", 1);
    goesOn.entry.continues = true;
    CHECK_OK(o2.s->commit(2, std::vector<Change>{append("in [b.sh", 1), goesOn}));
    o2.s.reset();
    fs.crash(fs.plan_all(false));
    Opened o3 = open_store(fs);
    CHECK_OK(o3.st);
    const auto& goneOn = o3.s->session(2)->transcript;
    CHECK(goneOn.size() == 3 && !goneOn[1].continues && goneOn[2].continues && goneOn[2].text == "](f), done.");
    CHECK(o3.report.skipped == 0);

    // compaction: a small threshold compacts often; the state, counters and next id included, survives
    StoreOptions small;
    small.compact_bytes = 300;
    MemFs fs2;
    Opened c = open_store(fs2, small);
    CHECK_OK(c.st);
    CHECK_OK(c.s->commit(1, made("ada")));
    CHECK_OK(c.s->commit(2, made("bo")));
    for (std::uint64_t i = 1; i <= 40; ++i)
        CHECK_OK(c.s->commit(i % 3 == 0 ? 2 : 1, std::vector<Change>{append("message " + std::to_string(i)),
                                                                     enqueue("q")}, "w", i));
    CHECK(c.s->journal().log_bytes() <= 300);
    CHECK(c.s->journal().last_seq() == 42);
    std::string compacted = digest(*c.s, {"w"});
    c.s.reset();
    fs2.crash(fs2.plan_all(false));
    Opened c2 = open_store(fs2, small);
    CHECK_OK(c2.st);
    CHECK(digest(*c2.s, {"w"}) == compacted);
    CHECK(c2.s->applied("w") == 40 && c2.s->session(1)->transcript.size() == 27 && c2.s->next_session() == 3);

    // a record of a later format that declares it needs a reader of a later format (byte 2, ' ', 32): refused at
    // open, saying what to do
    MemFs fs3;
    {
        Journal j(fs3, "store");
        Journal::Recovery rec;
        CHECK_OK(j.open(rec));
        CHECK_OK(j.append(span_of("\x09 from a newer server")));
        CHECK_OK(j.sync());
    }
    Opened bad = open_store(fs3);
    CHECK(bad.st.code() == Status::Code::Failed);
    CHECK(bad.st.message().find("record 1 of its journal is in format 9") != std::string::npos);
    CHECK(bad.st.message().find("run the newer nexus-server") != std::string::npos);

    // a failed write: the step is not taken, and every later one is refused until the store is opened again
    MemFs fs4;
    Opened f = open_store(fs4);
    CHECK_OK(f.st);
    fs4.fail_at(2);  // the sync
    CHECK(f.s->commit(1, made("ada", send), "w1", 1).code() == Status::Code::Failed);
    CHECK(f.s->failed() && f.s->session(1) == nullptr && f.s->applied("w1") == 0 && f.s->next_session() == 1);
    fs4.crash(fs4.plan_all(true));
    Status later = f.s->commit(1, made("ada", send), "w1", 1);
    CHECK(later.code() == Status::Code::Failed && later.message().find("restart the server") != std::string::npos);
    CHECK(later.message().find("injected crash before sync") != std::string::npos);    // the cause, said again

    // a compaction that fails: the step it followed is durable (Ok), and every later step is refused naming what the
    // compaction hit, which no one was told of at the step
    StoreOptions tiny;
    tiny.compact_bytes = 1;
    MemFs fs5;
    Opened g = open_store(fs5, tiny);
    CHECK_OK(g.st);
    fs5.fail_at(3);  // the record's write, its sync, then the snapshot's create
    CHECK_OK(g.s->commit(1, made("ada", send), "w1", 1));
    CHECK(g.s->failed());
    Status after = g.s->flush();
    CHECK(after.code() == Status::Code::Failed);
    CHECK(after.message().find("compacting the log: memfs: injected crash before create") != std::string::npos);

    // a snapshot past what its u32 length holds (a limit of 400 bytes here, through the test seam, for 4 GiB): refused
    // before anything changes on disk; the store goes on, says so once, and the log is kept and grows. It never
    // writes a snapshot with its length cut short, which the next open would refuse as damaged.
    StoreOptions capped;
    capped.compact_bytes = 1;
    capped.test_max_payload = 400;
    MemFs fs6;
    Opened h = open_store(fs6, capped);
    CHECK_OK(h.st);
    CHECK_OK(h.s->commit(1, made("ada"), "w1", 1));
    CHECK(fs6.has("store/snapshot") && h.s->take_note().empty());       // compacted: the snapshot still fits
    std::string said;
    Bytes snapBefore;
    std::uint64_t num = 2;
    for (; num < 40 && said.empty(); ++num) {
        snapBefore = fs6.data("store/snapshot");
        CHECK_OK(h.s->commit(1, std::vector<Change>{append("message " + std::to_string(num))}, "w1", num));
        said = h.s->take_note();
    }
    CHECK(said.find("is past the 400 its length holds") != std::string::npos);
    CHECK(!h.s->failed() && h.s->take_note().empty());
    CHECK(fs6.data("store/snapshot") == snapBefore && !fs6.has("store/snapshot.tmp"));   // nothing changed on disk
    const std::uint64_t grown = h.s->journal().log_bytes();
    CHECK_OK(h.s->commit(1, std::vector<Change>{append("more")}, "w1", num));
    CHECK(!h.s->failed() && h.s->journal().log_bytes() > grown);
    const std::string kept = digest(*h.s, {"w1"});
    h.s.reset();
    fs6.crash(fs6.plan_all(false));
    Opened h2 = open_store(fs6);
    CHECK_OK(h2.st);
    CHECK(digest(*h2.s, {"w1"}) == kept);
}

// Ids are never reused: the next id is durable, across a crash, a compaction and a reopen, and a snapshot that names
// an id at or past its next id, or a next id of 0, is not one this store writes.
void test_ids() {
    StoreOptions small;
    small.compact_bytes = 150;
    MemFs fs;
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        for (std::uint64_t id = 1; id <= 3; ++id) {
            CHECK_OK(o.s->commit(id, made(id == 2 ? "bo" : "ada")));   // two sessions with ada
        }
        for (int i = 0; i < 10; ++i) {
            CHECK_OK(o.s->commit(3, std::vector<Change>{append("filler " + std::to_string(i))}));
        }
        CHECK(o.s->journal().log_bytes() <= 150);
        CHECK(o.s->sessions().size() == 3 && o.s->next_session() == 4);
        CHECK(o.s->session(1)->info.ai_name == "ada" && o.s->session(3)->info.ai_name == "ada");
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s->next_session() == 4);
        // an info to a held session replaces what it is, and makes no new session
        CHECK_OK(o.s->commit(3, made("cy")));
        CHECK(o.s->session(3)->info.ai_name == "cy" && o.s->next_session() == 4);
        CHECK_OK(o.s->commit(4, made("dee")));
        CHECK(o.s->next_session() == 5);
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s->next_session() == 5 && o.s->session(4)->info.ai_name == "dee");
    }
    // snapshots this store never writes
    auto snapshot_with = [](std::uint64_t next, std::uint64_t id) {
        Writer w;
        w.u8(3);
        w.u64(next);
        w.u32(1);
        w.u64(id);
        for (int i = 0; i < 5; ++i) {
            w.str("x");
        }
        w.u32(0);
        w.u32(0);
        w.u64(1);
        w.u64(0);
        w.str("");
        w.u32(0);
        w.u32(0);
        return w.out();
    };
    for (auto [next, id] : std::vector<std::pair<std::uint64_t, std::uint64_t>>{{0, 1}, {2, 2}, {2, 0}, {3, 1}}) {
        MemFs b;
        {
            Opened first = open_store(b);
            CHECK_OK(first.st);
            CHECK_OK(first.s->commit(1, made("ada")));
        }
        {
            Journal j(b, "store");
            Journal::Recovery rec;
            CHECK_OK(j.open(rec));
            CHECK_OK(j.compact(snapshot_with(next, id)));
        }
        Opened o = open_store(b);
        CHECK((o.st.is_ok()) == (next == 3 && id == 1));
    }
    // The store's own counters never wrap either: with the next session id and a client's counter at 2^64 - 1 (a
    // snapshot this store never writes), a session numbered 2^64 - 1 is not made (its next id would be 0, which no
    // open reads) and the client's next action (0) is refused, nothing journalled; the store opens again as it was.
    {
        constexpr std::uint64_t kMax = UINT64_MAX;
        MemFs b;
        {
            Opened first = open_store(b);
            CHECK_OK(first.st);
            CHECK_OK(first.s->commit(1, made("ada")));   // record 1, for the snapshot to stand for
        }
        {
            Writer w;
            w.u8(3);
            w.u64(kMax);  // next session
            w.u32(0);     // no sessions
            w.u32(1);     // one client
            w.str("w");
            w.u64(kMax);  // its counter
            Journal j(b, "store");
            Journal::Recovery rec;
            CHECK_OK(j.open(rec));
            CHECK_OK(j.compact(w.out()));
        }
        {
            Opened o = open_store(b);
            CHECK_OK(o.st);
            CHECK(o.s->next_session() == kMax && o.s->applied("w") == kMax);
            const Status s1 = o.s->commit(kMax, made("max"));
            CHECK(s1.code() == Status::Code::Refused);
            CHECK(s1.message().find("18446744073709551615") != std::string::npos);
            const Status s2 = o.s->commit(0, {}, "w", 0);
            CHECK(s2.code() == Status::Code::Refused);
            CHECK(s2.message().find("18446744073709551615") != std::string::npos);
            CHECK(o.s->session(kMax) == nullptr && o.s->next_session() == kMax && o.s->applied("w") == kMax);
            CHECK(!o.s->failed());
        }
        Opened again = open_store(b);
        CHECK_OK(again.st);
        CHECK(again.s->next_session() == kMax && again.s->applied("w") == kMax);
    }
}

void test_store_crash() {
    // A scenario of two sessions made, sends, queues, refusals as counter-only steps and two windows, long enough to
    // compact. Each step's digest is recorded on a run without crashes; after a crash at any point the store must show
    // the digest of some step at or after the last one committed.
    StoreOptions options;
    options.compact_bytes = 250;
    std::vector<std::string> clients = {"w1", "w2"};
    std::vector<std::string> digests;
    std::size_t acked = 0;
    bool reference = true;
    auto scenario = [&](MemFs& fs) {
        acked = 0;
        Opened o = open_store(fs, options);
        if (!o.st.is_ok())
            return;
        Store& s = *o.s;
        if (reference)
            digests.push_back(digest(s, clients));
        for (std::uint64_t id = 1; id <= 2; ++id) {
            if (!s.commit(id, made(id == 1 ? "ada" : "bo")).is_ok()) {
                return;
            }
            if (reference) {
                digests.push_back(digest(s, clients));
            }
            ++acked;
        }
        std::uint64_t num[2] = {0, 0};
        for (int i = 0; i < 14; ++i) {
            std::size_t w = std::size_t(i % 3 == 2);
            std::vector<Change> ch;
            std::uint64_t id = i % 2 == 0 ? 1 : 2;
            if (i % 5 == 4) {
                id = 0;  // refused by the server's limits: only the counter moves
            } else if (i % 4 == 3) {
                ch.push_back(enqueue("q" + std::to_string(i)));
            } else {
                ch.push_back(append("p" + std::to_string(i), 0));
                ch.push_back(append("(received)", 1));
            }
            if (!s.commit(id, ch, clients[w], ++num[w]).is_ok()) {
                return;
            }
            if (reference)
                digests.push_back(digest(s, clients));
            ++acked;
        }
    };
    {
        MemFs ref;
        scenario(ref);
        reference = false;
        CHECK(acked == 16 && digests.size() == 17);
    }
    std::uint64_t taken = at_every_point(MemFs(), scenario, [&](MemFs& fs, std::uint64_t) {
        Opened o = open_store(fs, options);
        CHECK_OK(o.st);
        if (!o.st.is_ok())
            return;
        std::string d = digest(*o.s, clients);
        bool found = false;
        for (std::size_t i = acked; i < digests.size(); ++i)
            found = found || digests[i] == d;
        CHECK(found);
        if (!found)
            std::fprintf(stderr, "  acked %zu, recovered %s\n", acked, d.c_str());
    });
    CHECK(taken > 300);
}

Change setDriver(std::uint64_t next, std::uint64_t open, const std::string& session,
                 std::vector<std::string> waiting = {}) {
    Change c;
    c.kind = Change::Kind::SetDriver;
    c.driver = Driver{next, open, session, std::move(waiting)};
    return c;
}

// A session's driver state: replaced whole in the same step as the entries beside it, durable across a crash and
// across compaction.
void test_driver() {
    MemFs fs;
    Opened o = open_store(fs);
    CHECK_OK(o.st);
    // a send: the prompt, and the turn it was written as, in one step with the window's counter
    CHECK_OK(o.s->commit(1, made("ada", {append("hello", 0), setDriver(2, 1, "", {})}), "w1", 1));
    CHECK_OK(o.s->commit(1, std::vector<Change>{append("hi back", 1), setDriver(2, 0, "s-1", {"next"})}));
    CHECK_OK(o.s->commit(1, std::vector<Change>{setDriver(3, 2, "s-1", {"a", "b"}), setDriver(3, 2, "s-2", {})}));
    CHECK(texts(o.s->session(1)) == "[0:hello][1:hi back]||turn 3 open 2 session s-2");
    const std::string before = digest(*o.s, {"w1"});
    o.s.reset();
    fs.crash(fs.plan_all(false));
    Opened o2 = open_store(fs);
    CHECK_OK(o2.st);
    CHECK(digest(*o2.s, {"w1"}) == before);

    // compaction writes the driver state into the snapshot
    StoreOptions small;
    small.compact_bytes = 200;
    MemFs fs2;
    Opened c = open_store(fs2, small);
    CHECK_OK(c.st);
    CHECK_OK(c.s->commit(1, made("ada")));
    for (std::uint64_t i = 1; i <= 20; ++i)
        CHECK_OK(c.s->commit(1, std::vector<Change>{append("m" + std::to_string(i)),
                                                    setDriver(i + 1, i, "s-" + std::to_string(i), {"w"})}));
    CHECK(c.s->journal().log_bytes() <= 200);
    const std::string compacted = digest(*c.s, {});
    c.s.reset();
    fs2.crash(fs2.plan_all(false));
    Opened c2 = open_store(fs2, small);
    CHECK_OK(c2.st);
    CHECK(digest(*c2.s, {}) == compacted);
    CHECK(c2.s->session(1)->driver == (Driver{21, 20, "s-20", {"w"}}));
}

// ---- the older formats, keyed by AI tab ----

void put_legacy_tab(Writer& w, const std::string& name, const std::vector<std::string>& entries,
                    const std::vector<std::string>& queue, bool driver) {
    w.str(name);
    w.u32(std::uint32_t(entries.size()));
    for (const std::string& e : entries) {
        w.u8(0);
        w.u8(1);
        w.str(e);
    }
    w.u32(std::uint32_t(queue.size()));
    for (const std::string& q : queue) {
        w.str(q);
    }
    if (driver) {
        w.u64(4);
        w.u64(0);
        w.str("s-" + name);
        w.u32(0);
    }
}

// A record of format 1: its tab by name, then the changes (appends of person entries, or enqueues), the client and
// its counter.
Bytes legacy_record(const std::string& tab, const std::vector<std::string>& appends,
                    const std::vector<std::string>& enqueues, const std::string& client, std::uint64_t num) {
    Writer w;
    w.u8(1);
    w.str(tab);
    w.u32(std::uint32_t(appends.size() + enqueues.size()));
    for (const std::string& a : appends) {
        w.u8(1);
        w.u8(0);
        w.u8(1);
        w.str(a);
    }
    for (const std::string& e : enqueues) {
        w.u8(2);
        w.str(e);
    }
    w.str(client);
    w.u64(num);
    return w.out();
}

// A store as an older server left it: a snapshot of `snapshot` (written over a first step, which it stands for) and
// the records after it.
MemFs legacy_store(const Bytes& snapshot, const std::vector<Bytes>& records) {
    MemFs fs;
    {
        Opened first = open_store(fs);
        CHECK_OK(first.st);
        CHECK_OK(first.s->commit(1, made("old")));
    }
    Journal j(fs, "store");
    Journal::Recovery rec;
    CHECK_OK(j.open(rec));
    if (!snapshot.empty()) {
        CHECK_OK(j.compact(snapshot));
    }
    for (const Bytes& r : records) {
        CHECK_OK(j.append(r));
    }
    CHECK_OK(j.sync());
    return fs;
}

// A format-3 snapshot (one this store reads but no longer writes) with the next session id `next` and, if `id` is not
// 0, one session `id` whose five info fields are `name`.
Bytes sessions_snapshot(std::uint64_t next, std::uint64_t id = 0, const std::string& name = "x") {
    Writer w;
    w.u8(3);
    w.u64(next);
    w.u32(id == 0 ? 0 : 1);
    if (id != 0) {
        w.u64(id);
        for (int i = 0; i < 5; ++i) {
            w.str(name);
        }
        w.u32(0);   // entries
        w.u32(0);   // prompts
        w.u64(1);   // the driver
        w.u64(0);
        w.str("");
        w.u32(0);
    }
    w.u32(0);       // clients
    return w.out();
}

// Data never becomes unreadable at the highest numbers: a store at them opens, reads every session, and refuses only
// the steps whose numbers would wrap, with Refused, the store not failed.
void test_at_max() {
    constexpr std::uint64_t kMax = UINT64_MAX;
    // Each case returns early when an open fails, so that each one's checks run on main too (red) without the next
    // dereferencing a store that did not open.
    // A journal at record 2^64 - 1 (its snapshot stands for it): the store opens and reads it, and a step is Refused,
    // nothing written, without failing the store (the next step is refused for the same reason, not "an earlier
    // write failed").
    [&] {
        MemFs fs;
        CHECK_OK(fs.make_dir("store"));
        const Bytes state = sessions_snapshot(3, 1, "ada");
        CHECK_OK(fs.write_new("store/snapshot", snapshot_file(kMax, std::string(state.begin(), state.end()))));
        CHECK_OK(fs.write_new("store/log", Bytes{}));
        {
            Opened o = open_store(fs);
            CHECK_OK(o.st);
            if (!o.s) return;
            CHECK(o.s->session(1) != nullptr && o.s->session(1)->info.ai_name == "ada" && o.s->next_session() == 3);
            for (int i = 0; i < 2; ++i) {
                const Status st = o.s->commit(1, std::vector<Change>{append("hi")});
                CHECK(st.code() == Status::Code::Refused);
                CHECK(st.message().find("18446744073709551615") != std::string::npos);
                CHECK(!o.s->failed());
            }
            CHECK(o.s->session(1)->transcript.empty());
            CHECK(fs.data("store/log").empty());
        }
        Opened again = open_store(fs);
        CHECK_OK(again.st);
        if (!again.s) return;
        CHECK(again.s->session(1) != nullptr && again.s->session(1)->info.ai_name == "ada");
    }();
    // A session at the highest id, made by an older server's record (the next id was 2^64 - 1): replayed and opened,
    // the next id stays at the highest, steps to it go on, no session is made after it, and compaction is refused
    // (a snapshot cannot hold it: its next id would be 0), so the log keeps every step.
    [&] {
        Writer r;
        r.u8(2);
        r.u64(kMax);
        r.u32(1);
        r.u8(std::uint8_t(Change::Kind::SetInfo));
        for (const char* f : {"big", "claude", "", "", ""}) {
            r.str(f);
        }
        r.str("");
        r.u64(0);
        MemFs fs = legacy_store(sessions_snapshot(kMax), {r.out()});
        StoreOptions small;
        small.compact_bytes = 1;
        {
            Opened o = open_store(fs, small);
            CHECK_OK(o.st);
            if (!o.s) return;
            CHECK(o.s->session(kMax) != nullptr && o.s->session(kMax)->info.ai_name == "big");
            CHECK(o.s->next_session() == kMax);
            CHECK_OK(o.s->commit(kMax, std::vector<Change>{append("more")}));
            const Status made_after = o.s->commit(5, made("after"));
            CHECK(made_after.code() == Status::Code::Refused);
            CHECK(o.s->take_note().find("highest session id") != std::string::npos);
            CHECK(!o.s->failed() && o.s->next_session() == kMax);
        }
        Opened again = open_store(fs, small);
        CHECK_OK(again.st);
        if (!again.s) return;
        CHECK(again.s->session(kMax) != nullptr && texts(again.s->session(kMax)).find("more") != std::string::npos);
        CHECK(again.s->next_session() == kMax);
    }();
    // An AI tab (format 1) read after a snapshot whose next id is the highest: the tab becomes session 2^64 - 1 and
    // is read; its migration cannot be written (a snapshot cannot hold that id), so the store opens to read only,
    // refusing steps, and the next open reads the same.
    [&] {
        MemFs fs = legacy_store(sessions_snapshot(kMax), {legacy_record("ada", {"one"}, {}, "", 0)});
        for (int i = 0; i < 2; ++i) {
            Opened o = open_store(fs);
            CHECK_OK(o.st);
            if (!o.s) return;
            CHECK(o.s->session(kMax) != nullptr && o.s->session(kMax)->info.ai_name == "ada");
            CHECK(texts(o.s->session(kMax)).find("one") != std::string::npos);
            CHECK(o.s->next_session() == kMax);
            const Status st = o.s->commit(kMax, std::vector<Change>{append("two")});
            CHECK(st.code() == Status::Code::Refused);
            CHECK(st.message().find("read only") != std::string::npos);
            CHECK(!o.s->failed());
        }
        // A second new tab past it has no id left. Main refused this disk too (the second tab got session 0, "a
        // change names no session"); now the refusal says why.
        MemFs two = legacy_store(sessions_snapshot(kMax), {legacy_record("ada", {"one"}, {}, "", 0),
                                                           legacy_record("bo", {"hi"}, {}, "", 0)});
        Opened o = open_store(two);
        CHECK(o.st.code() == Status::Code::Failed);
        CHECK(o.st.message().find("no id is left") != std::string::npos);
    }();
}

// An AI-tab store opens as sessions: each tab a session with its AI and the legacy harness, transcript, queue
// and driver intact; the snapshot's tabs get ids 1, 2, ... in name order, a tab a record names first the next id;
// clients' counters kept. It is compacted into the sessions format at open, and reads the same from then on, with
// nothing migrated again; the next id goes on from there.
void test_migrate() {
    Writer snap;
    snap.u8(2);
    snap.u32(2);
    put_legacy_tab(snap, "ada", {"one", "two"}, {"queued"}, true);
    put_legacy_tab(snap, "bo", {"hi"}, {}, true);
    snap.u32(2);
    snap.str("w1");
    snap.u64(7);
    snap.str("w2");
    snap.u64(2);
    MemFs fs = legacy_store(snap.out(), {legacy_record("bo", {"later"}, {}, "w1", 8),
                                         legacy_record("cy", {"new"}, {"q"}, "w2", 3),
                                         legacy_record("", {}, {}, "w1", 9),
                                         legacy_record("ada", {"three"}, {}, "", 0)});
    StoreOptions options;
    options.legacy_harness = "claude";
    std::string after;
    {
        Opened o = open_store(fs, options);
        CHECK_OK(o.st);
        CHECK(o.report.migrated == 3);
        const Store& s = *o.s;
        CHECK(s.sessions().size() == 3 && s.next_session() == 4);
        CHECK(about(s.session(1)->info) == "ada/claude///" && about(s.session(2)->info) == "bo/claude///" &&
              about(s.session(3)->info) == "cy/claude///");
        CHECK(texts(s.session(1)) == "[0:one][0:two][0:three]|[queued]|turn 4 open 0 session s-ada");
        CHECK(texts(s.session(2)) == "[0:hi][0:later]||turn 4 open 0 session s-bo");
        CHECK(texts(s.session(3)) == "[0:new]|[q]");
        CHECK(s.applied("w1") == 9 && s.applied("w2") == 3);
        // compacted at open: the snapshot is of this format, the log empty
        CHECK(s.journal().log_bytes() == 0);
        after = digest(s, {"w1", "w2"});
    }
    {
        Journal j(fs, "store");
        Journal::Recovery rec;
        CHECK_OK(j.open(rec));
        CHECK(!rec.snapshot.empty() && rec.snapshot[0] == 4 && rec.records.empty());
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, options);
        CHECK_OK(o.st);
        CHECK(o.report.migrated == 0);
        CHECK(digest(*o.s, {"w1", "w2"}) == after);
        CHECK_OK(o.s->commit(4, made("ada"), "w1", 10));     // a second session with ada: the next id
        CHECK(o.s->next_session() == 5);
    }

    // records alone (no snapshot): each tab the next id in the order the records name them
    MemFs logs = legacy_store(Bytes{}, {legacy_record("zed", {"z"}, {}, "w1", 1),
                                        legacy_record("amy", {"a"}, {}, "w1", 2),
                                        legacy_record("zed", {"z2"}, {}, "w1", 3)});
    {
        Opened o = open_store(logs);
        CHECK_OK(o.st);
        // the first step of legacy_store made session 1 in this format; the tabs follow it
        CHECK(o.report.migrated == 2 && o.s->next_session() == 4);
        CHECK(o.s->session(2)->info.ai_name == "zed" && texts(o.s->session(2)) == "[0:z][0:z2]|");
        CHECK(o.s->session(3)->info.ai_name == "amy" && o.s->applied("w1") == 3);
    }

    // a snapshot of format 1 (before drivers): read, every session's driver at its start
    Writer one;
    one.u8(1);
    one.u32(1);
    put_legacy_tab(one, "ada", {"old"}, {"queued"}, false);
    one.u32(1);
    one.str("w1");
    one.u64(1);
    MemFs fs1 = legacy_store(one.out(), {});
    {
        Opened o = open_store(fs1);
        CHECK_OK(o.st);
        CHECK(o.report.migrated == 1);
        CHECK(texts(o.s->session(1)) == "[0:old]|[queued]");
        CHECK(o.s->session(1)->driver == Driver{});
        CHECK(o.s->applied("w1") == 1);
        CHECK_OK(o.s->commit(1, std::vector<Change>{setDriver(2, 1, "")}, "w1", 2));
        CHECK(texts(o.s->session(1)) == "[0:old]|[queued]|turn 2 open 1 session ");
    }

    // a crash at any point of the migration's compaction leaves a store that opens to the same sessions
    const MemFs unmigrated = legacy_store(one.out(), {});
    auto opens = [](MemFs& f) { Opened o = open_store(f); };
    std::uint64_t taken = at_every_point(unmigrated, opens, [&](MemFs& f, std::uint64_t) {
        Opened o = open_store(f);
        CHECK_OK(o.st);
        if (o.st.is_ok()) {
            CHECK(texts(o.s->session(1)) == "[0:old]|[queued]");
            CHECK(o.s->next_session() == 2 && o.s->applied("w1") == 1);
        }
    });
    CHECK(taken > 5);

    // a format-1 record with changes but no tab is not one this store writes
    MemFs nameless = legacy_store(Bytes{}, {legacy_record("", {"x"}, {}, "w1", 1)});
    Opened bad = open_store(nameless);
    CHECK(bad.st.code() == Status::Code::Failed);
}

Change dequeue() {
    Change c;
    c.kind = Change::Kind::Dequeue;
    return c;
}

void test_dequeue() {
    MemFs fs;
    Opened o = open_store(fs);
    CHECK_OK(o.st);
    CHECK_OK(o.s->commit(1, made("ada")));
    // a dequeue from an empty queue, or one more than the step leaves, is refused and changes nothing
    Status none = o.s->commit(1, std::vector<Change>{dequeue()});
    CHECK(none.code() == Status::Code::Refused);
    CHECK(none.message().find("a dequeue from a queue with nothing left in it") != std::string::npos);
    CHECK(o.s->commit(1, std::vector<Change>{enqueue("one"), dequeue(), dequeue()}, "w1", 1).code() ==
          Status::Code::Refused);
    CHECK(texts(o.s->session(1)) == "|" && o.s->applied("w1") == 0);
    // queued, then taken at a turn's end with the person's entry, in one step
    CHECK_OK(o.s->commit(1, std::vector<Change>{enqueue("one")}, "w1", 1));
    CHECK_OK(o.s->commit(1, std::vector<Change>{enqueue("two")}, "w1", 2));
    CHECK_OK(o.s->commit(1, std::vector<Change>{dequeue(), append("one", 0)}));
    CHECK(texts(o.s->session(1)) == "[0:one]|[two]");
    // replayed after a crash as it was: each taken once
    const std::string before = digest(*o.s, {"w1"});
    o.s.reset();
    fs.crash(fs.plan_all(false));
    Opened o2 = open_store(fs);
    CHECK_OK(o2.st);
    CHECK(digest(*o2.s, {"w1"}) == before);
    CHECK_OK(o2.s->commit(1, std::vector<Change>{dequeue(), append("two", 0)}));
    CHECK(texts(o2.s->session(1)) == "[0:one][0:two]|");
    // and kept by compaction
    StoreOptions small;
    small.compact_bytes = 120;
    MemFs fs2;
    Opened c = open_store(fs2, small);
    CHECK_OK(c.st);
    CHECK_OK(c.s->commit(1, made("ada")));
    for (int i = 0; i < 10; ++i) {
        CHECK_OK(c.s->commit(1, std::vector<Change>{enqueue("q" + std::to_string(i))}));
        CHECK_OK(c.s->commit(1, std::vector<Change>{dequeue(), append("q" + std::to_string(i), 0)}));
    }
    CHECK(c.s->session(1)->queue.empty() && c.s->session(1)->transcript.size() == 10);
    const std::string compacted = digest(*c.s, {});
    c.s.reset();
    fs2.crash(fs2.plan_all(false));
    Opened c2 = open_store(fs2, small);
    CHECK_OK(c2.st);
    CHECK(digest(*c2.s, {}) == compacted);

    // a journaled dequeue from an empty queue is not one this store writes: the store does not open
    for (int format = 1; format <= 2; ++format) {
        MemFs fs3;
        {
            Opened first = open_store(fs3);
            CHECK_OK(first.st);
            CHECK_OK(first.s->commit(1, made("ada")));
        }
        {
            Writer w;
            w.u8(std::uint8_t(format));
            if (format == 1) {
                w.str("ada");
            } else {
                w.u64(1);
            }
            w.u32(1);
            w.u8(4);
            w.str("");
            w.u64(0);
            Journal j(fs3, "store");
            Journal::Recovery rec;
            CHECK_OK(j.open(rec));
            CHECK_OK(j.append(w.out()));
            CHECK_OK(j.sync());
        }
        Opened bad = open_store(fs3);
        CHECK(bad.st.code() == Status::Code::Failed);
        CHECK(bad.st.message().find("record") != std::string::npos);
    }
}

// A store of `records` alone, journaled as they are (no snapshot).
MemFs journaled(const std::vector<Bytes>& records, const Bytes& snapshot = Bytes{}) {
    MemFs fs;
    Journal j(fs, "store");
    Journal::Recovery rec;
    CHECK_OK(j.open(rec));
    if (!snapshot.empty()) {
        CHECK_OK(j.append(Bytes{0}));       // a record for the snapshot to stand for
        CHECK_OK(j.compact(snapshot));
    }
    for (const Bytes& r : records) {
        CHECK_OK(j.append(r));
    }
    CHECK_OK(j.sync());
    return fs;
}

template <std::size_t N>
Bytes fixture(const std::uint8_t (&bytes)[N]) {
    return Bytes(bytes, bytes + N);
}

// What main's steps leave (fixtures/main_store_fixture.cpp).
void check_main_steps(const Store& s) {
    CHECK(s.session(1) != nullptr && about(s.session(1)->info) == "ada/claude/work/opus/high");
    CHECK(texts(s.session(1)) ==
          "[0:Why did the nightly go red?][1:Looking at the log.][2:Stopped.]||turn 2 open 0 session s-1");
    CHECK(s.applied("w1") == 2 && s.next_session() == 2);
}

// A record of a later format than this build's (5), written the way a framed format is: `reader` the oldest format its
// reader must know; a change of a kind this build does not know (9), an entry of a kind it does not know (7) with a
// field after its text, and a field after the record's counter.
Bytes later_record(std::uint8_t reader) {
    Writer w;
    w.u8(5);
    w.u8(reader);
    w.u64(1);
    w.u32(3);
    w.u8(9);
    {
        Writer frame;
        frame.str("a change a later format adds");
        w.bytes(frame.out());
    }
    w.u8(std::uint8_t(Change::Kind::Append));
    {
        Writer entry;
        entry.u8(7);
        entry.u8(1);
        entry.str("from a later server");
        entry.u64(42);              // a later field of an entry
        Writer frame;
        frame.bytes(entry.out());
        w.bytes(frame.out());
    }
    w.u8(std::uint8_t(Change::Kind::Enqueue));
    {
        Writer frame;
        frame.str("later");
        frame.u32(7);               // a later field of a change
        w.bytes(frame.out());
    }
    w.str("w1");
    w.u64(3);
    w.str("a later field of the record");
    return w.out();
}

// Across versions (store.h, docs/formats.md): main's stores (records of format 2, a snapshot of format 3) are read and
// go on in this format; an unframed record holding a kind its format does not have is refused, saying so; a record or
// snapshot of a later format is read, past what it adds, unless it declares a reader this build is not.
void test_formats() {
    // main's two records, then a step of this build's, then reopened
    {
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second)});
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s != nullptr) {
            check_main_steps(*o.s);
            CHECK_OK(o.s->commit(1, std::vector<Change>{append("ls -la", 3)}, "w1", 3));
            o.s.reset();
            Opened o2 = open_store(fs);
            CHECK_OK(o2.st);
            CHECK(o2.s != nullptr && texts(o2.s->session(1)).find("[3:ls -la]|") != std::string::npos);
        }
    }
    // main's snapshot
    {
        MemFs fs = journaled({}, fixture(kMainSnapshot3));
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s != nullptr) {
            check_main_steps(*o.s);
        }
    }
    // a format 2 record with an entry of kind 3, which format 2 never had: refused, naming the record and the kind
    {
        Writer w;
        w.u8(2);
        w.u64(1);
        w.u32(1);
        w.u8(std::uint8_t(Change::Kind::Append));
        w.u8(3);
        w.u8(1);
        w.str("tool");
        w.str("w1");
        w.u64(3);
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second), w.out()});
        Opened o = open_store(fs);
        CHECK(o.st.code() == Status::Code::Failed);
        CHECK(o.st.message().find("record 3 of its journal (an entry of kind 3, which format 2 does not have") !=
              std::string::npos);
    }
    // a later format this build can read: what it adds is skipped, the unknown entry kind kept as it is
    {
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second), later_record(3)});
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s != nullptr) {
            CHECK(texts(o.s->session(1)) == "[0:Why did the nightly go red?][1:Looking at the log.][2:Stopped.]"
                                            "[7:from a later server]|[later]|turn 2 open 0 session s-1");
            CHECK(o.s->applied("w1") == 3);
        }
    }
    // a later format that declares this build cannot read it: refused, saying which nexus-server can
    {
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second), later_record(5)});
        Opened o = open_store(fs);
        CHECK(o.st.code() == Status::Code::Failed);
        CHECK(o.st.message().find("record 3 of its journal is in format 5") != std::string::npos);
        CHECK(o.st.message().find("run the newer nexus-server") != std::string::npos);
    }
    // a later snapshot format this build can read: a later field of a session, of an entry and of the snapshot
    // skipped; one that declares a later reader refused
    for (std::uint8_t reader : {std::uint8_t(4), std::uint8_t(6)}) {
        Writer w;
        w.u8(6);
        w.u8(reader);
        w.u64(2);
        w.u32(1);
        Writer session;
        session.u64(1);
        for (const char* s : {"ada", "claude", "", "", ""}) {
            session.str(s);
        }
        session.u32(1);
        {
            Writer entry;
            entry.u8(3);
            entry.u8(1);
            entry.str("ls");
            entry.str("a later field of an entry");
            session.bytes(entry.out());
        }
        session.u32(0);
        session.u64(1);
        session.u64(0);
        session.str("");
        session.u32(0);
        session.u8(0);              // the tails appended to format 4 since it began: no summary, no directory,
        session.str("");            // no instance
        session.str("");
        session.str("a later field of a session");
        w.bytes(session.out());
        w.u32(1);
        w.str("w1");
        w.u64(4);
        w.str("a later field of the snapshot");
        MemFs fs = journaled({}, w.out());
        Opened o = open_store(fs);
        if (reader == 4) {
            CHECK_OK(o.st);
            CHECK(o.s != nullptr && texts(o.s->session(1)) == "[3:ls]|" && o.s->applied("w1") == 4);
            CHECK(o.report.skipped > 0);
        } else {
            CHECK(o.st.code() == Status::Code::Failed);
            CHECK(o.st.message().find("its snapshot is in format 6") != std::string::npos);
        }
    }
    // Rollback across a record whose ONLY change on a held session is an unknown Change::Kind (9), carrying a client's
    // counter: the unknown change is skipped, the client's counter still advances, and a later compaction and reopen
    // keep the session and the unknown entry kind intact (models/rollback/Rollback.tla RollbackReadable).
    {
        Writer unknownOnly;
        unknownOnly.u8(5);
        unknownOnly.u8(3);
        unknownOnly.u64(1);     // session 1
        unknownOnly.u32(1);     // one change, unknown to this build
        unknownOnly.u8(9);
        {
            Writer frame;
            frame.str("future session attribute");
            unknownOnly.bytes(frame.out());
        }
        unknownOnly.str("w1");
        unknownOnly.u64(4);
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second), later_record(3),
                              unknownOnly.out()});
        StoreOptions compactSoon;
        compactSoon.compact_bytes = 1;
        Opened o = open_store(fs, compactSoon);
        CHECK_OK(o.st);
        CHECK(o.report.skipped >= 4);
        if (o.s != nullptr) {
            CHECK(o.s->applied("w1") == 4);
            CHECK_OK(o.s->commit(1, std::vector<Change>{append("after rollback", 0)}, "w1", 5));
            o.s.reset();
            Opened o2 = open_store(fs);
            CHECK_OK(o2.st);
            CHECK(o2.s != nullptr && o2.s->applied("w1") == 5 &&
                  texts(o2.s->session(1)).find("[7:from a later server][0:after rollback]") != std::string::npos);
        }
        // An unknown-only change naming a session not held (99) is still refused as damage.
        Writer unheld;
        unheld.u8(5);
        unheld.u8(3);
        unheld.u64(99);
        unheld.u32(1);
        unheld.u8(9);
        unheld.bytes(Bytes{1});
        unheld.str("");
        unheld.u64(0);
        MemFs badFs = journaled({fixture(kMainRecord2First), unheld.out()});
        CHECK(open_store(badFs).st.code() == Status::Code::Failed);
    }
    // Store::inspect_readers: reports the store's actual reader floor on disk, even for a format newer than this build
    // can replay, without mutating anything.
    {
        MemFs empty;
        StoreReaders r;
        CHECK_OK(Store::inspect_readers(empty, "store", r));
        CHECK(!r.exists && r.record_reader == 0 && r.snapshot_reader == 0);

        MemFs compat = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second), later_record(3)});
        CHECK_OK(Store::inspect_readers(compat, "store", r));
        CHECK(r.exists && r.record_reader == 3 && r.record_seq == 3 && r.snapshot_reader == 0);

        MemFs breaking = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second), later_record(5)});
        const std::uint64_t callsBefore = breaking.calls();
        CHECK_OK(Store::inspect_readers(breaking, "store", r));
        CHECK(r.exists && r.record_reader == 5 && r.record_seq == 3 && breaking.calls() == callsBefore);
    }
}

// An entry's time (Entry::at_ms, docs/formats.md "An entry's time"): the bytes the build that added it wrote (a record
// and a snapshot, fixtures/entry_time_fixture.cpp) read back with every time and every other tail field; main's stores
// from before it read every time as 0; and a store this build writes keeps them across recovery and a snapshot.
void test_entry_time() {
    const auto check = [](const Store& s) {
        const Session* got = s.session(1);
        CHECK(got != nullptr && got->transcript.size() == 6);
        if (got == nullptr || got->transcript.size() != 6) return;
        const auto& t = got->transcript;
        CHECK(t[0].kind == 0 && t[0].text == "Why?" && t[0].at_ms == 1000);
        CHECK(t[1].kind == 1 && t[1].continues && !t[1].peer && t[1].at_ms == 2000);
        CHECK(t[2].kind == 2 && t[2].compaction && !t[2].answer && t[2].at_ms == 3000);
        CHECK(t[3].kind == 3 && t[3].peer && t[3].at_ms == 4000);
        CHECK(t[4].kind == 5 && t[4].bus_prompt == "Message from bo" && !t[4].peer && t[4].at_ms == 5000);
        CHECK(t[5].kind == 1 && t[5].text == "untimed" && t[5].at_ms == 0 && !t[5].continues);
    };
    {
        MemFs fs = journaled({fixture(kEntryTimeRecord)});
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s != nullptr) check(*o.s);
        CHECK(o.report.skipped == 0);
    }
    {
        MemFs fs = journaled({}, fixture(kEntryTimeSnapshot));
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s != nullptr) check(*o.s);
    }
    {
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second)});
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s != nullptr && o.s->session(1) != nullptr)
            for (const auto& e : o.s->session(1)->transcript) CHECK(e.at_ms == 0);
    }
    for (bool compact : {false, true}) {
        MemFs fs;
        StoreOptions options;
        if (compact) options.compact_bytes = 1;
        {
            Opened o = open_store(fs, options);
            CHECK_OK(o.st);
            if (o.s == nullptr) continue;
            Change info;
            info.kind = Change::Kind::SetInfo;
            info.info = Info{"ada", "claude", "", "", ""};
            std::vector<Change> step{info};
            for (std::uint8_t kind : {0, 1, 2, 3, 5}) {
                Change c = append("t" + std::to_string(kind), kind);
                c.entry.at_ms = 1796762460000ull + kind;
                step.push_back(c);
            }
            CHECK_OK(o.s->commit(1, step, "w1", 1));
        }
        Opened o = open_store(fs, options);
        CHECK_OK(o.st);
        const Session* got = o.s ? o.s->session(1) : nullptr;
        CHECK(got != nullptr && got->transcript.size() == 5);
        if (got != nullptr && got->transcript.size() == 5) {
            std::size_t i = 0;
            for (std::uint8_t kind : {0, 1, 2, 3, 5}) CHECK(got->transcript[i++].at_ms == 1796762460000ull + kind);
        }
    }
}

// A session's info and driver as main writes them in the framed formats, before the tails (store.h): an info of five
// fields, and a driver of four.
void put_main_info(Writer& w, std::initializer_list<const char*> fields) {
    for (const char* f : fields) {
        w.str(f);
    }
}

void put_main_driver(Writer& w, std::uint64_t next, const std::string& session) {
    w.u64(next);
    w.u64(0);
    w.str(session);
    w.u32(0);
}

// The tails (a session's instance, a driver's summary flag and its session's directory) are appended inside formats 3
// and 4's frames, so neither format's number changed. Old to new: main's stores, unframed (records of format 2, a
// snapshot of format 3) and framed as main writes them (a record of format 3, a snapshot of format 4, without the
// tails), open with each session on no instance (its AI's default), no summary owed and its session's directory
// not known. New to old: this build's record is main's, each tail at its frame's end, which a reader from before skips
// as it skips what any later frame adds. Both kept across a crash and a compaction.
void test_instance() {
    auto defaults = [](const Session* t) {
        return t != nullptr && t->info.instance.empty() && !t->info.auto_account && !t->driver.summary && t->driver.session_dir.empty() &&
               !t->driver.session_account;
    };
    {
        MemFs fs = journaled({fixture(kMainRecord2First), fixture(kMainRecord2Second)});
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && defaults(o.s->session(1)));
    }
    {
        MemFs fs = journaled({}, fixture(kMainSnapshot3));
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && defaults(o.s->session(1)));
    }
    Writer snap;
    snap.u8(4);
    snap.u8(4);
    snap.u64(2);
    snap.u32(1);
    {
        Writer session;
        session.u64(1);
        put_main_info(session, {"ada", "claude", "work", "", ""});
        session.u32(0);
        session.u32(0);
        put_main_driver(session, 2, "s-1");
        snap.bytes(session.out());
    }
    snap.u32(0);
    Writer rec;
    rec.u8(3);
    rec.u8(3);
    rec.u64(1);
    rec.u32(1);
    rec.u8(std::uint8_t(Change::Kind::SetInfo));
    {
        Writer frame;
        put_main_info(frame, {"ada", "claude", "home", "fast", ""});
        rec.bytes(frame.out());
    }
    rec.str("w1");
    rec.u64(4);
    MemFs fs = journaled({rec.out()}, snap.out());
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        if (o.s == nullptr) {
            return;
        }
        CHECK(about(o.s->session(1)->info) == "ada/claude/home/fast/" && defaults(o.s->session(1)));
        CHECK(o.s->session(1)->driver.session == "s-1" && o.s->applied("w1") == 4);
        Change c = info("ada");
        c.info.instance = "rocketnet";
        c.info.auto_account = true;
        Change d = setDriver(3, 0, "", {});
        d.driver.summary = true;
        d.driver.session_dir = "/work/rocketnet";
        d.driver.session_account = "work";
        d.driver.continuation_prompt = "finish the report";
        d.driver.exhausted_accounts = {"home", "work"};
        d.driver.model_limit_pending = true;
        d.driver.working = true;
        CHECK_OK(o.s->commit(1, std::vector<Change>{c, d}, "w1", 5));
    }
    {
        Writer want;
        want.u8(3);
        want.u8(3);
        want.u64(1);
        want.u32(2);
        want.u8(std::uint8_t(Change::Kind::SetInfo));
        Writer infoFrame;
        put_main_info(infoFrame, {"ada", "claude", "", "", ""});
        infoFrame.str("rocketnet");
        infoFrame.u8(0xA2);
        want.bytes(infoFrame.out());
        want.u8(std::uint8_t(Change::Kind::SetDriver));
        Writer driverFrame;
        put_main_driver(driverFrame, 3, "");
        driverFrame.u8(1);
        driverFrame.str("/work/rocketnet");
        driverFrame.u8(0xA1);
        driverFrame.str("work");
        driverFrame.u8(0xA3);
        driverFrame.str("finish the report");
        driverFrame.u32(2);
        driverFrame.str("home");
        driverFrame.str("work");
        driverFrame.u8(1);
        driverFrame.u8(0xA6);     // the AI was working: last, after the continuation
        want.bytes(driverFrame.out());
        want.str("w1");
        want.u64(5);
        Journal j(fs, "store");
        Journal::Recovery r;
        CHECK_OK(j.open(r));
        CHECK(!r.records.empty() && r.records.back() == want.out());
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.instance == "rocketnet" && o.s->session(1)->info.auto_account && o.s->applied("w1") == 5);
        CHECK(o.s != nullptr && o.s->session(1)->driver.summary &&
              o.s->session(1)->driver.continuation_prompt == "finish the report" &&
              o.s->session(1)->driver.exhausted_accounts == std::vector<std::string>({"home", "work"}) &&
              o.s->session(1)->driver.model_limit_pending && o.s->session(1)->driver.session_account == "work" && o.s->session(1)->driver.session_dir == "/work/rocketnet");
        CHECK(o.s != nullptr && o.s->session(1)->driver.working);
    }
    // Through a snapshot of this build's: a store that compacts at every step.
    StoreOptions small;
    small.compact_bytes = 1;
    MemFs fs2;
    {
        Opened o = open_store(fs2, small);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, made("ada")));
        Change c = info("ada");
        c.info.instance = "rocketnet";
        c.info.auto_account = true;
        Change d = setDriver(3, 0, "s-2", {});
        d.driver.summary = true;
        d.driver.session_dir = "/work/rocketnet";
        d.driver.session_account = "work";
        d.driver.continuation_prompt = "finish the report";
        d.driver.exhausted_accounts = {"home", "work"};
        d.driver.model_limit_pending = true;
        d.driver.working = true;
        CHECK_OK(o.s->commit(1, std::vector<Change>{c, d}));
    }
    fs2.crash(fs2.plan_all(false));
    {
        Opened o = open_store(fs2, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.instance == "rocketnet" && o.s->session(1)->info.auto_account && o.s->session(1)->driver.summary &&
              o.s->session(1)->driver.continuation_prompt == "finish the report" &&
              o.s->session(1)->driver.exhausted_accounts == std::vector<std::string>({"home", "work"}) &&
              o.s->session(1)->driver.model_limit_pending && o.s->session(1)->driver.session_account == "work" && o.s->session(1)->driver.session_dir == "/work/rocketnet" &&
              o.s->session(1)->driver.session == "s-2");
        CHECK(o.s != nullptr && o.s->session(1)->driver.working && o.s->session(1)->info.auto_account);
    }
}

// What ended with a session's last driver, owed to its AI, and whether a driver is alive that nexus has not seen end
// (Driver::ended_work, driver_live; the trailing tag 0xAE): last in a SetDriver change, after every other tag, so a
// reader from before skips it as any later field; absent, nothing owed and no driver alive. Kept across a crash, in the
// journal and through a snapshot.
void test_ended_work() {
    MemFs fs;
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, made("ada")));
        Change d = setDriver(3, 0, "", {});
        d.driver.working = true;
        d.driver.driver_live = true;
        d.driver.ended_work = {"zsh (pid 102): ended by nexus at 2026-12-05T03:12:00Z", "java (pid 106): unknown"};
        d.driver.ended_work_id = 4;
        d.driver.ended_work_repeat = 1;
        CHECK_OK(o.s->commit(1, std::vector<Change>{d}, "w1", 1));
    }
    {
        Writer want;
        want.u8(3);
        want.u8(3);
        want.u64(1);
        want.u32(1);
        want.u8(std::uint8_t(Change::Kind::SetDriver));
        Writer driverFrame;
        put_main_driver(driverFrame, 3, "");
        driverFrame.u8(0);
        driverFrame.str("");
        driverFrame.u8(0xA6);
        driverFrame.u8(0xAE);     // after every other tag
        driverFrame.u8(1);
        driverFrame.u32(2);
        driverFrame.str("zsh (pid 102): ended by nexus at 2026-12-05T03:12:00Z");
        driverFrame.str("java (pid 106): unknown");
        driverFrame.u64(4);       // the notice's id
        driverFrame.u64(0);       // not yet written to a driver
        driverFrame.u8(1);        // to be sent again: nexus restarted before it was confirmed
        driverFrame.u32(0);       // no newer evidence beside it
        want.bytes(driverFrame.out());
        want.str("w1");
        want.u64(1);
        Journal j(fs, "store");
        Journal::Recovery r;
        CHECK_OK(j.open(r));
        CHECK(!r.records.empty() && r.records.back() == want.out());
    }
    fs.crash(fs.plan_all(false));
    const std::vector<std::string> lines{"zsh (pid 102): ended by nexus at 2026-12-05T03:12:00Z", "java (pid 106): unknown"};
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->driver.driver_live && o.s->session(1)->driver.ended_work == lines &&
              o.s->session(1)->driver.working && o.s->session(1)->driver.ended_work_id == 4 &&
              o.s->session(1)->driver.ended_work_turn == 0 && o.s->session(1)->driver.ended_work_repeat == 1);
        // Told and cleared: no tag at all, as every older record.
        CHECK_OK(o.s->commit(1, std::vector<Change>{setDriver(4, 0, "", {})}, "w1", 2));
        CHECK(!o.s->session(1)->driver.driver_live && o.s->session(1)->driver.ended_work.empty());
    }
    // Through a snapshot.
    StoreOptions small;
    small.compact_bytes = 1;
    MemFs fs2;
    {
        Opened o = open_store(fs2, small);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, made("ada")));
        Change d = setDriver(3, 0, "s-2", {});
        d.driver.driver_live = true;
        d.driver.ended_work = lines;
        d.driver.ended_work_id = 2;
        d.driver.ended_work_turn = 3;   // written in turn 3, not yet confirmed
        d.driver.ended_work_later = {"zsh (pid 102): ended: gone"};   // newer evidence, beside it
        CHECK_OK(o.s->commit(1, std::vector<Change>{d}));
    }
    fs2.crash(fs2.plan_all(false));
    {
        Opened o = open_store(fs2, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->driver.driver_live && o.s->session(1)->driver.ended_work == lines &&
              o.s->session(1)->driver.session == "s-2" && o.s->session(1)->driver.ended_work_id == 2 &&
              o.s->session(1)->driver.ended_work_turn == 3 &&
              o.s->session(1)->driver.ended_work_later == std::vector<std::string>{"zsh (pid 102): ended: gone"});
    }
}

// The open turn's messages (Driver::turn_mail, the trailing tag 0xAA): kept in a SetDriver record and in a snapshot,
// through a crash; a record without it reads none.
void test_turn_mail() {
    for (const bool compact : {false, true}) {
        StoreOptions options;
        if (compact) options.compact_bytes = 1;
        MemFs fs;
        {
            Opened o = open_store(fs, options);
            CHECK_OK(o.st);
            CHECK_OK(o.s->commit(1, made("ada")));
            Change d = setDriver(3, 2, "s-1", {});
            d.driver.working = true;
            d.driver.turn_mail = {"nx-1-aa", "nx-1-bb"};
            CHECK_OK(o.s->commit(1, std::vector<Change>{d}));
        }
        fs.crash(fs.plan_all(false));
        {
            Opened o = open_store(fs, options);
            CHECK_OK(o.st);
            CHECK(o.s != nullptr && o.s->session(1)->driver.turn_mail == std::vector<std::string>({"nx-1-aa", "nx-1-bb"}) &&
                  o.s->session(1)->driver.working && o.s->session(1)->driver.open_turn == 2);
            CHECK_OK(o.s->commit(1, std::vector<Change>{setDriver(3, 0, "s-1", {})}));
            CHECK(o.s->session(1)->driver.turn_mail.empty());
        }
    }
}

// A closed session (Info::closed, the trailing tag 0xA5): its SetInfo record is main's record with the tag after every
// other, at the frame's end, so a reader from before skips it (and reads the session open) as it skips what any later
// frame adds; neither format's number nor its reader byte changes. A frame without it reads open. The closed session is
// kept whole, its transcript included, across a crash and a compaction, and the next id stays past it.
void test_closed() {
    MemFs fs;
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, made("ada", {append("hello")})));
        CHECK_OK(o.s->commit(2, made("bo")));
        CHECK(!o.s->session(1)->info.closed);
        Change c = info("ada");
        c.info.closed = true;
        CHECK_OK(o.s->commit(1, std::vector<Change>{append("closed", 2), c}, "w1", 1));
        CHECK(o.s->session(1)->info.closed && o.s->next_session() == 3);
    }
    {
        Writer want;
        want.u8(kRecordFormat);
        want.u8(kRecordReader);
        want.u64(1);
        want.u32(2);
        want.u8(std::uint8_t(Change::Kind::Append));
        Writer entryFrame;
        entryFrame.u8(2);
        entryFrame.u8(1);
        entryFrame.str("closed");
        Writer appendFrame;
        appendFrame.bytes(entryFrame.out());     // the change's frame holds the entry's own
        want.bytes(appendFrame.out());
        want.u8(std::uint8_t(Change::Kind::SetInfo));
        Writer infoFrame;
        put_main_info(infoFrame, {"ada", "claude", "", "", ""});
        infoFrame.str("");
        infoFrame.u8(0xA5);
        want.bytes(infoFrame.out());
        want.str("w1");
        want.u64(1);
        Journal j(fs, "store");
        Journal::Recovery r;
        CHECK_OK(j.open(r));
        CHECK(!r.records.empty() && r.records.back() == want.out());
    }
    fs.crash(fs.plan_all(false));
    StoreOptions small;
    small.compact_bytes = 1;
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.closed && !o.s->session(2)->info.closed);
        CHECK(o.s != nullptr && o.s->session(1)->transcript.size() == 2);
        CHECK(o.s != nullptr && o.s->next_session() == 3 && o.s->applied("w1") == 1);
        CHECK_OK(o.s->commit(3, made("cy")));    // compacts: the snapshot carries the tag
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.closed && o.s->session(1)->transcript.size() == 2 &&
              o.s->session(1)->transcript[0].text == "hello" && o.s->session(1)->transcript[1].text == "closed");
        CHECK(o.s != nullptr && !o.s->session(2)->info.closed && !o.s->session(3)->info.closed && o.s->next_session() == 4);
    }
}

// A session's names (Info::name, harness_name, prompt_name; the trailing tag 0xA9): after every other tag in a SetInfo
// change and at the end of a session's snapshot frame, so a reader from before skips them; across a crash and a
// compaction they read back as written, and a session with none writes no tag. Plant: drop get_names from the snapshot
// read; the compacted check fails.
void test_names() {
    MemFs fs;
    StoreOptions small;
    small.compact_bytes = 1;
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, made("ada", {append("hello")})));
        CHECK_OK(o.s->commit(2, made("ada")));
        Change c = info("ada");
        c.info.name = "Physics";
        c.info.harness_name = "physics-step";
        c.info.prompt_name = "Profile the physics step";
        CHECK_OK(o.s->commit(1, std::vector<Change>{c}, "w1", 1));
        CHECK(o.s->session(1)->info.name == "Physics" && o.s->session(2)->info.name.empty());
    }
    {
        Journal j(fs, "store");
        Journal::Recovery r;
        CHECK_OK(j.open(r));
        // The record ends with the tag, its three strings, then the client and its number.
        Writer tail;
        tail.u8(0xA9);
        tail.str("Physics");
        tail.str("physics-step");
        tail.str("Profile the physics step");
        const auto& want = tail.out();
        const auto& last = r.records.empty() ? want : r.records.back();
        CHECK(!r.records.empty() && std::search(last.begin(), last.end(), want.begin(), want.end()) != last.end());
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.name == "Physics" &&
              o.s->session(1)->info.harness_name == "physics-step" &&
              o.s->session(1)->info.prompt_name == "Profile the physics step");
        CHECK_OK(o.s->commit(3, made("cy")));    // compacts: the snapshot carries the tag
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.name == "Physics" &&
              o.s->session(1)->info.prompt_name == "Profile the physics step" &&
              o.s->session(2)->info.name.empty() && o.s->session(2)->info.prompt_name.empty());
    }
}

// An archived session (Info::archived, archived_ms; the trailing tag 0xAC, written only beside the closed tag 0xA5):
// the record carries 0xA5 then 0xAC and the time, so a reader from before, which skips the unknown tag, reads the
// session as closed for good; across a crash and a compaction it reads back archived with its time; a load is the
// info with neither tag, and the session reads back open; the tag without the closed one means nothing. Plants: drop
// get_archived from the snapshot read (the compacted check fails); write the tag without 0xA5 (the record check fails).
void test_archived() {
    MemFs fs;
    StoreOptions small;
    small.compact_bytes = 1;
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, made("ada", {append("hello")})));
        CHECK_OK(o.s->commit(2, made("ada")));
        Change c = info("ada");
        c.info.closed = true;
        c.info.archived = true;
        c.info.archived_ms = 1764892800123;
        CHECK_OK(o.s->commit(1, std::vector<Change>{c}, "w1", 1));
        CHECK(o.s->session(1)->info.closed && o.s->session(1)->info.archived);
        // The tag alone, on an open session, is not written and reads as nothing.
        Change open2 = info("ada");
        open2.info.archived = true;
        open2.info.archived_ms = 7;
        CHECK_OK(o.s->commit(2, std::vector<Change>{open2}, "w1", 2));
        CHECK(!o.s->session(2)->info.closed);
    }
    {
        Journal j(fs, "store");
        Journal::Recovery r;
        CHECK_OK(j.open(r));
        Writer tail;
        tail.u8(0xA5);
        tail.u8(0xAC);
        tail.u64(1764892800123);
        const auto& want = tail.out();
        CHECK(r.records.size() >= 2);
        if (r.records.size() >= 2) {
            const auto& archive = r.records[r.records.size() - 2];
            CHECK(std::search(archive.begin(), archive.end(), want.begin(), want.end()) != archive.end());
        }
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.closed && o.s->session(1)->info.archived &&
              o.s->session(1)->info.archived_ms == 1764892800123);
        CHECK(o.s != nullptr && !o.s->session(2)->info.archived && o.s->session(2)->info.archived_ms == 0);
        CHECK_OK(o.s->commit(3, made("cy")));    // compacts: the snapshot carries the tag
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && o.s->session(1)->info.archived && o.s->session(1)->info.archived_ms == 1764892800123 &&
              o.s->session(1)->transcript.size() == 1 && o.s->session(1)->transcript[0].text == "hello");
        // The load: the info with neither tag, the same id, the transcript kept.
        CHECK_OK(o.s->commit(1, std::vector<Change>{info("ada")}, "w1", 3));
        CHECK(!o.s->session(1)->info.closed && !o.s->session(1)->info.archived && o.s->next_session() == 4);
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && !o.s->session(1)->info.closed && !o.s->session(1)->info.archived &&
              o.s->session(1)->transcript.size() == 1 && o.s->next_session() == 4);
        CHECK_OK(o.s->commit(4, made("dee")));   // compacts again: the loaded session stays open
    }
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        CHECK(o.s != nullptr && !o.s->session(1)->info.closed && !o.s->session(1)->info.archived);
    }
}

// A session's clean tag (Info::clean 0xAB; AGENTS.md "Sessions": "so there is a dirty flag per-session, and if not
// dirty, no confirm"). Only the info that makes a session sets clean; a later info that says clean keeps it as held; a
// notice keeps it, and so do the AI's and its tools' entries (its answer to Command-N's opening prompt, which keeps no
// entry; Glenn, 2026-12-05: "when I cmd-w on a session, "Let's begin" is marking it dirty, and it shouldn't :)"); the
// person's prompt, after the AI's answer too, a bus message, a cleared context, or a queued prompt, clears it for good;
// a close clears it. The same on commit, on replay of the log and from a snapshot. Plants: drop the `dirtied` clear in
// Store::apply (the session with a prompt reads clean), let a later info set clean (the session reads clean again), or
// let an AI's entry dirty it (session 7 reads dirty); each fails here.
void test_clean() {
    MemFs fs;
    StoreOptions small;
    small.compact_bytes = 1;
    const auto clean = [](const std::string& ai) {
        std::vector<Change> step = made(ai);
        step[0].info.clean = true;
        return step;
    };
    const auto check = [](const Store& s, const char* when) {
        const bool ok = s.session(1)->info.clean && !s.session(2)->info.clean && !s.session(3)->info.clean &&
            !s.session(4)->info.clean && !s.session(5)->info.clean && s.session(5)->info.closed &&
            !s.session(6)->info.clean && s.session(7)->info.clean && !s.session(8)->info.clean &&
            !s.session(9)->info.clean && !s.session(10)->info.clean;
        if (!ok) std::fprintf(stderr, "clean: %s\n", when);
        CHECK(ok);
    };
    {
        Opened o = open_store(fs);
        CHECK_OK(o.st);
        CHECK_OK(o.s->commit(1, clean("ada"))); // clean
        CHECK_OK(o.s->commit(1, std::vector<Change>{append("Session made.", 2)})); // a notice: still clean
        CHECK(o.s->session(1)->info.clean);
        CHECK_OK(o.s->commit(2, clean("ada")));
        CHECK_OK(o.s->commit(2, std::vector<Change>{append("hello", 0)})); // the person's prompt: dirty
        CHECK_OK(o.s->commit(3, clean("ada")));
        CHECK_OK(o.s->commit(3, std::vector<Change>{enqueue("later")})); // a queued prompt: dirty
        Change again = info("ada");
        again.info.clean = true;
        CHECK_OK(o.s->commit(3, std::vector<Change>{again}));                   // a later info cannot make it clean
        CHECK_OK(o.s->commit(4, made("ada")));                                  // made without the tag: not clean
        CHECK_OK(o.s->commit(5, clean("ada")));
        Change archived = info("ada");
        archived.info.closed = true;
        archived.info.clean = true;                                             // a close clears it whatever it says
        CHECK_OK(o.s->commit(5, std::vector<Change>{append("This session was archived.", 2), archived}));
        std::vector<Change> both = clean("ada");                                // made with a prompt in the step
        both.push_back(append("first", 0));
        CHECK_OK(o.s->commit(6, both));
        // Command-N's opening prompt keeps no entry; the AI's answer to it, and its tools', leave the session clean.
        CHECK_OK(o.s->commit(7, clean("ada")));
        CHECK_OK(o.s->commit(7, std::vector<Change>{append("Hello.", 1), append("ls", 3), append("Ready.", 1)}));
        CHECK(o.s->session(7)->info.clean);
        CHECK_OK(o.s->commit(8, clean("ada")));                                 // answered, then the person types
        CHECK_OK(o.s->commit(8, std::vector<Change>{append("Hello.", 1)}));
        CHECK(o.s->session(8)->info.clean);
        CHECK_OK(o.s->commit(8, std::vector<Change>{append("Fix the build", 0)}));
        CHECK_OK(o.s->commit(9, clean("ada")));
        CHECK_OK(o.s->commit(9, std::vector<Change>{append("bo\nhi", 5)}));    // a bus message: dirty
        CHECK_OK(o.s->commit(10, clean("ada")));
        CHECK_OK(o.s->commit(10, std::vector<Change>{append("Context cleared.", 4)}));  // a cleared context: dirty
        check(*o.s, "on commit");
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        check(*o.s, "replayed from the log");
        CHECK_OK(o.s->commit(11, made("cy")));   // compacts: the snapshot carries the tag
    }
    fs.crash(fs.plan_all(false));
    {
        Opened o = open_store(fs, small);
        CHECK_OK(o.st);
        check(*o.s, "read from the snapshot");
    }
}

// ---- lock ----

// The store's lock (Fs::lock, Store::open, Store::inspect; models/store/StoreLock.tla) on MemFs: on the store's
// directory, at most one writer, taken before anything of the store is read, released when its Store goes or a crash
// ends every process; a reader shares it with readers only, reads without changing or making anything, and gives up a
// copy that outlasts its limit. The opener's choice when refused (next_lock_step) with time as an argument.
void test_lock() {
    // The modes, on MemFs: a writer refuses all (Busy); readers refuse a writer as a failure, not as another writer.
    MemFs fs;
    CHECK_OK(fs.make_dir("d"));
    {
        std::unique_ptr<FileLock> a;
        std::unique_ptr<FileLock> b;
        CHECK_OK(fs.lock("d", LockMode::Exclusive, a));
        CHECK(fs.lock("d", LockMode::Exclusive, b).code() == Status::Code::Busy && b == nullptr);
        CHECK(fs.lock("d", LockMode::Shared, b).code() == Status::Code::Busy && b == nullptr);
        CHECK(fs.lock_holders("d", LockMode::Exclusive) == 1);
        a.reset();
        CHECK(fs.lock_holders("d", LockMode::Exclusive) == 0);
        CHECK_OK(fs.lock("d", LockMode::Exclusive, b));
    }
    {
        std::unique_ptr<FileLock> r1;
        std::unique_ptr<FileLock> r2;
        std::unique_ptr<FileLock> w;
        CHECK_OK(fs.lock("d", LockMode::Shared, r1));
        CHECK_OK(fs.lock("d", LockMode::Shared, r2));
        CHECK(fs.lock_holders("d", LockMode::Shared) == 2);
        CHECK(fs.lock("d", LockMode::Exclusive, w).code() == Status::Code::Failed);
        r1.reset();
        CHECK(fs.lock("d", LockMode::Exclusive, w).code() == Status::Code::Failed);
        r2.reset();
        CHECK_OK(fs.lock("d", LockMode::Exclusive, w));
        // A lock is no file and no mutating call: the directory holds nothing, and fail_at does not count it.
        std::vector<std::string> names;
        CHECK_OK(fs.list("d", names));
        CHECK(names.empty());
    }
    {
        std::unique_ptr<FileLock> none;
        CHECK(fs.lock("nowhere", LockMode::Exclusive, none).code() == Status::Code::NotFound);
    }
    // A crash ends every process: the locks they held are gone, and a lock from before the crash, destroyed after it,
    // takes nothing from a holder since.
    {
        std::unique_ptr<FileLock> before;
        CHECK_OK(fs.lock("d", LockMode::Exclusive, before));
        fs.crash(fs.plan_all(true));
        CHECK(fs.lock_holders("d", LockMode::Exclusive) == 0);
        std::unique_ptr<FileLock> after;
        CHECK_OK(fs.lock("d", LockMode::Exclusive, after));
        before.reset();
        CHECK(fs.lock_holders("d", LockMode::Exclusive) == 1);
    }

    // Store::open: a second writer on the store is Busy, and has read and written nothing.
    {
        MemFs m;
        Opened first = open_store(m);
        CHECK_OK(first.st);
        CHECK_OK(first.s->commit(1, made("ada", {enqueue("queued")})));
        const std::uint64_t calls = m.calls();
        const Bytes log = m.data("store/log");
        Opened second = open_store(m);
        CHECK(second.st.code() == Status::Code::Busy && second.s == nullptr);
        CHECK(second.st.message().find("holds its lock") != std::string::npos);
        CHECK(m.calls() == calls && m.data("store/log") == log);
        // The holder goes (a process ending): the next opener has the store, all of it.
        first.s.reset();
        Opened third = open_store(m);
        CHECK_OK(third.st);
        CHECK(third.s != nullptr && third.s->session(1) != nullptr && third.s->session(1)->queue.size() == 1);
        // The holder dies with the machine: the lock goes with it.
        m.crash(m.plan_all(true));
        Opened fourth = open_store(m);
        CHECK_OK(fourth.st);
        third.s.reset();    // the dead process's Store, destroyed late, takes nothing from the live one
        CHECK(m.lock_holders("store", LockMode::Exclusive) == 1);
    }

    // Damage inside the store's log with a whole record past it: a reader is told, and an open keeps the cut bytes in
    // the side file its report names (the server says so loudly), then goes on from the records before the damage.
    {
        MemFs m;
        std::uint64_t second = 0;
        {
            Opened o = open_store(m);
            CHECK_OK(o.st);
            CHECK_OK(o.s->commit(1, made("ada", {enqueue("queued")})));
            second = m.data("store/log").size();
            CHECK_OK(o.s->commit(1, std::vector<Change>{append("hello")}));
            CHECK_OK(o.s->commit(1, std::vector<Change>{append("again")}));
        }
        m.corrupt("store/log", second + Journal::kRecordHeader + 1);
        MemFs copy;
        std::unique_ptr<Store> s;
        OpenReport r;
        CHECK_OK(Store::inspect(m, "store", copy, s, &r));
        CHECK(r.aside_records == 1 && !r.aside.empty() && !m.has("store/" + r.aside));
        Opened o = open_store(m);
        CHECK_OK(o.st);
        CHECK(o.report.aside == r.aside && o.report.aside_records == 1 && o.report.aside_last == r.aside_last);
        CHECK(m.has("store/" + o.report.aside));
        CHECK(o.s->session(1) != nullptr && o.s->session(1)->transcript.empty());
    }

    // Store::inspect: a reader changes nothing on the disk and makes nothing there, sees what an open would, and is
    // refused while a writer holds the lock.
    {
        MemFs m;
        {
            Opened o = open_store(m);
            CHECK_OK(o.st);
            CHECK_OK(o.s->commit(1, made("ada", {enqueue("queued")})));
            CHECK_OK(o.s->commit(1, std::vector<Change>{append("hello")}));
            // A torn tail: bytes written and never synced, which a crash keeps in part.
            CHECK_OK(m.append("store/log", span_of("torn tail")));
            m.crash(m.plan_all(true));
        }
        const Bytes log = m.data("store/log");
        const std::uint64_t calls = m.calls();
        std::vector<std::string> before;
        CHECK_OK(m.list("store", before));
        MemFs copy;
        std::unique_ptr<Store> s;
        OpenReport r;
        CHECK_OK(Store::inspect(m, "store", copy, s, &r));
        CHECK(s != nullptr && s->sessions().size() == 1 && s->session(1)->transcript.size() == 1);
        CHECK(r.records == 2 && r.cut_bytes == 9);
        CHECK(m.data("store/log") == log && m.calls() == calls);
        std::vector<std::string> after;
        CHECK_OK(m.list("store", after));
        CHECK(after == before);     // no lock file, nor anything else, made
        CHECK(m.lock_holders("store", LockMode::Shared) == 0);
        // A writer has it: the reader is refused, and reads nothing.
        Opened w = open_store(m);
        CHECK_OK(w.st);
        MemFs copy2;
        std::unique_ptr<Store> s2;
        const Status busy = Store::inspect(m, "store", copy2, s2);
        CHECK(busy.code() == Status::Code::Busy && s2 == nullptr && !copy2.has("store/log"));
        CHECK(busy.message().find("running nexus-server") != std::string::npos);
        w.s.reset();
        // A copy that outlasts its limit (the clock given): the reader fails itself and lets the lock go.
        std::uint64_t clock = 1000;
        const auto slow = [&clock] {
            const std::uint64_t now = clock;
            clock += kReaderCopyLimitMs;
            return now;
        };
        MemFs copy4;
        std::unique_ptr<Store> s4;
        const Status late = Store::inspect(m, "store", copy4, s4, nullptr, slow);
        CHECK(late.code() == Status::Code::Failed && s4 == nullptr);
        CHECK(late.message().find("given up") != std::string::npos);
        CHECK(m.lock_holders("store", LockMode::Shared) == 0);
        Opened again = open_store(m);
        CHECK_OK(again.st);
        // No store at all: NotFound, and nothing made.
        MemFs empty;
        MemFs copy3;
        std::unique_ptr<Store> s3;
        CHECK(Store::inspect(empty, "store", copy3, s3).code() == Status::Code::NotFound);
        std::vector<std::string> names;
        CHECK(empty.list("store", names).code() == Status::Code::NotFound);
    }

    // The test-only unlocked open takes no lock (the trace binding's negative check), so a second open succeeds.
    {
        MemFs m;
        StoreOptions unlocked;
        unlocked.test_unlocked = true;
        Opened a = open_store(m, unlocked);
        Opened b = open_store(m, unlocked);
        CHECK_OK(a.st);
        CHECK_OK(b.st);
        CHECK(m.lock_holders("store", LockMode::Exclusive) == 0);
    }

    // next_lock_step: a free lock is taken; readers only are waited for, up to the wait, then given up on as readers
    // (a failed start); a writer refuses at once.
    CHECK(next_lock_step(true, true, 0) == LockStep::Take);
    CHECK(next_lock_step(true, false, kLockReaderWaitMs * 2) == LockStep::Take);
    CHECK(next_lock_step(false, true, 0) == LockStep::Wait);
    CHECK(next_lock_step(false, true, kLockReaderWaitMs - 1) == LockStep::Wait);
    CHECK(next_lock_step(false, true, kLockReaderWaitMs) == LockStep::Readers);
    CHECK(next_lock_step(false, true, 30, 30) == LockStep::Readers);
    CHECK(next_lock_step(false, false, 0) == LockStep::Busy);
    CHECK(kReaderCopyLimitMs < kLockReaderWaitMs);
}

// ---- start order ----

// nexus-server's start-up order (src/server/start_order.h): the socket asked, the store opened (its lock first), the
// socket bound, the drivers restored, then the loop; a live server answering is a refusal (exit 0); a lock held by a
// writer is waited for, the socket asked at each try, a bounded time, then Stuck (exit 3); anything else a failure
// (exit 1); and the faulty orders the trace binding must see rejected. Time is an argument.
void test_start_order() {
    using nexus::server::StartOrder;
    using nexus::server::StartSteps;
    using Step = StartOrder::Step;
    using Outcome = StartOrder::Outcome;
    auto run = [](StartOrder o, const std::vector<Outcome>& outcomes) {
        std::vector<Step> steps;
        std::uint64_t now = 1000;
        for (Outcome out : outcomes) {
            steps.push_back(o.next());
            o.done(out, now);
            now += nexus::server::kWaitRetryMs;
        }
        steps.push_back(o.next());
        return steps;
    };
    const std::vector<Outcome> ok(4, Outcome::Ok);
    CHECK((run(StartOrder(), ok) == std::vector<Step>{Step::Probe, Step::Open, Step::Listen, Step::Restore,
                                                      Step::Serve}));
    CHECK((run(StartOrder(), {Outcome::Answered}) == std::vector<Step>{Step::Probe, Step::Refused}));
    CHECK((run(StartOrder(), {Outcome::Ok, Outcome::Ok, Outcome::Answered}) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Listen, Step::Refused}));
    CHECK((run(StartOrder(), {Outcome::Ok, Outcome::Ok, Outcome::Ok, Outcome::Failed}) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Listen, Step::Restore, Step::Failed}));
    CHECK((run(StartOrder(), {Outcome::Ok, Outcome::Failed}) == std::vector<Step>{Step::Probe, Step::Open,
                                                                                   Step::Failed}));
    // A writer holds the lock: wait, ask the socket, open again; a server answers: refused; the lock let go: on.
    CHECK((run(StartOrder(), {Outcome::Ok, Outcome::Held, Outcome::Ok, Outcome::Held, Outcome::Answered}) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Wait, Step::Open, Step::Wait, Step::Refused}));
    CHECK((run(StartOrder(), {Outcome::Ok, Outcome::Held, Outcome::Ok, Outcome::Ok, Outcome::Ok, Outcome::Ok}) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Wait, Step::Open, Step::Listen, Step::Restore,
                             Step::Serve}));
    // Held at a step no writer holds (the socket's, the restore's) is a failure, never a refusal.
    CHECK((run(StartOrder(), {Outcome::Held}) == std::vector<Step>{Step::Probe, Step::Failed}));
    CHECK((run(StartOrder(), {Outcome::Ok, Outcome::Ok, Outcome::Held}) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Listen, Step::Failed}));
    // The wait is bounded from the first time the lock was found held: past it, Stuck.
    {
        StartOrder o(StartOrder::Fault::None, 50);
        o.done(Outcome::Ok, 1000);       // probe
        o.done(Outcome::Held, 1000);     // open: held since 1000
        CHECK(o.next() == Step::Wait);
        o.done(Outcome::Ok, 1040);       // still inside: open again
        CHECK(o.next() == Step::Open);
        o.done(Outcome::Held, 1040);
        o.done(Outcome::Ok, 1050);       // 50 since the first hold: Stuck
        CHECK(o.next() == Step::Stuck);
        o.done(Outcome::Ok, 1060);
        CHECK(o.next() == Step::Stuck);
    }
    // Once ended, nothing changes it.
    StartOrder ended;
    ended.done(Outcome::Answered, 0);
    ended.done(Outcome::Ok, 0);
    CHECK(ended.next() == Step::Refused);
    StartOrder served;
    for (int i = 0; i < 4; ++i) {
        served.done(Outcome::Ok, 0);
    }
    served.done(Outcome::Failed, 0);
    CHECK(served.next() == Step::Serve);
    // The faulty orders.
    CHECK((run(StartOrder(StartOrder::Fault::Unlocked), {Outcome::Ok, Outcome::Ok, Outcome::Ok}) ==
           std::vector<Step>{Step::OpenUnlocked, Step::Restore, Step::Listen, Step::Serve}));
    CHECK((run(StartOrder(StartOrder::Fault::RestoreFirst), ok) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Restore, Step::Listen, Step::Serve}));
    CHECK((run(StartOrder(StartOrder::Fault::HeldRefused), {Outcome::Ok, Outcome::Held}) ==
           std::vector<Step>{Step::Probe, Step::Open, Step::Refused}));
    CHECK(nexus::server::kRefusedExit == 0 && nexus::server::kFailedExit == 1 && nexus::server::kStuckExit == 3);

    // take_step: the one dispatch the server and the trace walk share. A Wait pauses, then asks the socket.
    struct Script : StartSteps {
        std::vector<std::string> calls;
        std::vector<Outcome> outcomes;
        std::size_t next = 0;
        std::uint64_t clock = 1000;
        Outcome pop(const char* what) {
            calls.push_back(what);
            return next < outcomes.size() ? outcomes[next++] : Outcome::Ok;
        }
        Outcome probe(std::string*) override { return pop("probe"); }
        Outcome open(bool unlocked, std::string*) override { return pop(unlocked ? "open-unlocked" : "open"); }
        Outcome listen(std::string*) override { return pop("listen"); }
        Outcome restore(std::string*) override { return pop("restore"); }
        void pause(std::uint64_t ms) override {
            calls.push_back("pause");
            clock += ms;
        }
        std::uint64_t now_ms() override { return clock; }
    };
    Script script;
    script.outcomes = {Outcome::Ok, Outcome::Held, Outcome::Ok, Outcome::Ok, Outcome::Ok, Outcome::Ok};
    StartOrder order;
    std::string why;
    std::vector<Step> taken;
    for (int i = 0; i < 8 && order.next() != Step::Serve; ++i) {
        taken.push_back(nexus::server::take_step(order, script, &why));
    }
    CHECK((taken == std::vector<Step>{Step::Probe, Step::Open, Step::Wait, Step::Open, Step::Listen, Step::Restore}));
    CHECK((script.calls == std::vector<std::string>{"probe", "open", "pause", "probe", "open", "listen", "restore"}));
    CHECK(order.next() == Step::Serve);
    CHECK(nexus::server::take_step(order, script, &why) == Step::Serve && script.calls.size() == 7);
}

// Opt-in measurement for docs/store-growth.md. Every workload writes 32 KiB of text per batch.
// Count actual journal file lengths, including headers. Only the new snapshot and log survive a rotation.
enum class Workload { Transcript, Archive, Drain, DistinctClients };

struct GrowthFs : MemFs {
    std::uint64_t rotations = 0, snapshots = 0, logs = 0, latest = 0;

    Status rename(const std::string& from, const std::string& to) override {
        if (to == "store/snapshot") {
            std::uint64_t covered = 0;
            CHECK_OK(size("store/log", covered));
            CHECK_OK(size(from, latest));
            logs += covered;
            snapshots += latest;
            ++rotations;
        }
        return MemFs::rename(from, to);
    }
};

void measure_growth(Workload work, const char* name) {
    GrowthFs fs;
    Opened o = open_store(fs);
    CHECK_OK(o.st);
    if (!o.s) return;
    const bool drain = work == Workload::Drain || work == Workload::DistinctClients;
    const bool archive = work == Workload::Archive;
    const bool distinct = work == Workload::DistinctClients;
    for (std::uint64_t batch = 1; batch <= 1024; ++batch) {
        o.s->begin_batch();
        const auto id = archive ? batch : 1;
        for (std::uint64_t i = 0; i < 32; ++i) {
            const auto step = (batch - 1) * 32 + i + 1;
            std::vector<Change> changes;
            if (i == 0 && (archive || batch == 1)) changes.push_back(info("probe"));
            std::string text = std::to_string(step);
            text.resize(1024, '.');
            if (drain) {
                changes.push_back(enqueue(text));
                Change pop;
                pop.kind = Change::Kind::Dequeue;
                changes.push_back(pop);
            } else {
                changes.push_back(append(text, 1));
                changes.back().entry.at_ms = step;
            }
            if (archive && i == 31) {
                changes.push_back(info("probe"));
                changes.back().info.closed = true;
                changes.back().info.archived = true;
                changes.back().info.archived_ms = step;
            }
            const std::string client = distinct ? std::to_string(100000 + step) : "100000";
            CHECK_OK(o.s->commit(id, changes, client, distinct ? 1 : step));
        }
        CHECK_OK(o.s->flush());
        CHECK(!o.s->failed() && o.s->take_note().empty());
        const auto tail = o.s->journal().log_bytes();
        if (batch == 256 || batch == 512 || batch == 1024) {
            std::printf("%s %llu %llu %llu %llu %llu %llu\n", name,
                        static_cast<unsigned long long>(batch), static_cast<unsigned long long>(fs.rotations),
                        static_cast<unsigned long long>(fs.logs + tail), static_cast<unsigned long long>(fs.snapshots),
                        static_cast<unsigned long long>(fs.latest), static_cast<unsigned long long>(tail));
        }
    }
    CHECK(fs.rotations > 0);
    o.s.reset();
    Opened restored = open_store(fs);
    CHECK_OK(restored.st);
    if (!restored.s) return;
    CHECK(restored.s->next_session() == (archive ? 1025 : 2));
    CHECK(restored.s->applied_from("").size() == (distinct ? 32768 : 1));
    CHECK(restored.s->applied(distinct ? "132768" : "100000") == (distinct ? 1 : 32768));
    std::uint64_t entries = 0;
    for (const auto& [id, session] : restored.s->sessions()) {
        CHECK(session.queue.empty() && session.info.archived == archive && session.info.closed == archive);
        if (archive) CHECK(session.info.archived_ms == id * 32 && session.transcript.size() == 32);
        for (const auto& entry : session.transcript) {
            ++entries;
            CHECK(entry.at_ms == entries && entry.text.size() == 1024 && entry.text.starts_with(std::to_string(entries) + "."));
        }
    }
    CHECK(entries == (drain ? 0 : 32768));
}

struct Group {
    const char* name;
    void (*run)();
};

const Group kGroups[] = {
    {"codec", test_codec},
    {"memfs", test_memfs},
    {"journal", test_journal},
    {"journal_crash", test_journal_crash},
    {"store", test_store},
    {"store_crash", test_store_crash},
    {"ids", test_ids},
    {"at_max", test_at_max},
    {"driver", test_driver},
    {"migrate", test_migrate},
    {"dequeue", test_dequeue},
    {"instance", test_instance},
    {"closed", test_closed},
    {"turn_mail", test_turn_mail},
    {"names", test_names},
    {"archived", test_archived},
    {"clean", test_clean},
    {"ended_work", test_ended_work},
    {"formats", test_formats},
    {"entry_time", test_entry_time},
    {"lock", test_lock},
    {"start_order", test_start_order},
};

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--growth") == 0) {
        std::puts("workload batches rotations log_written snapshot_written snapshot log");
        measure_growth(Workload::Transcript, "transcript");
        measure_growth(Workload::Archive, "archive");
        measure_growth(Workload::Drain, "drain");
        measure_growth(Workload::DistinctClients, "clients");
        return failures != 0;
    }
    bool ran = false;
    for (const Group& g : kGroups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0)
            continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "store_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "store_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("store_test: ok\n");
    return 0;
}
