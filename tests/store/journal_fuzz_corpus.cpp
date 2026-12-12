// The seed corpus of the journal's fuzz target (journal_fuzz_check.h seeds()): one input per shape of store directory,
// in the target's input form (journal_fuzz.h). journal_fuzz_seeds writes them to a directory; journal_fuzz_selftest
// runs the checks over them. The records and the snapshot are real: a
// Store on a MemFs commits a server's kinds of step (a session made, entries, a queue, a driver, a dequeue, a closed
// session, a client's counter) and compacts, and the seeds are made from the bytes it wrote. So the corpus follows the
// formats as they change, and is never a binary kept in the repository.

#include "journal_fuzz_check.h"

#include "journal_fuzz.h"
#include "store/codec.h"
#include "store/journal.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::store;
namespace fz = nexus::store::fuzz;

[[noreturn]] void die(const std::string& what) {
    std::fprintf(stderr, "journal fuzz seeds: %s\n", what.c_str());
    std::exit(1);
}

void ok(const Status& s, const char* what) {
    if (!s.is_ok())
        die(std::string(what) + ": " + s.message());
}

Change info(const std::string& ai, bool closed = false) {
    Change c;
    c.kind = Change::Kind::SetInfo;
    c.info = Info{ai, "claude", "glenn", "opus", "high"};
    c.info.closed = closed;
    c.info.name = closed ? "old work" : "";
    return c;
}

Change entry(std::uint8_t kind, const std::string& text, bool closed = true) {
    Change c;
    c.kind = Change::Kind::Append;
    c.entry = Entry{kind, text, closed};
    c.entry.at_ms = 1765500000000;
    return c;
}

Change enqueue(const std::string& prompt) {
    Change c;
    c.kind = Change::Kind::Enqueue;
    c.prompt = prompt;
    return c;
}

Change dequeue() {
    Change c;
    c.kind = Change::Kind::Dequeue;
    return c;
}

Change driver(std::uint64_t turn) {
    Change c;
    c.kind = Change::Kind::SetDriver;
    c.driver.next_turn = turn + 1;
    c.driver.open_turn = turn;
    c.driver.session = "8f2c0d6e-harness-session";
    c.driver.waiting = {"a prompt waiting"};
    c.driver.session_dir = "/home/ai/work";
    c.driver.session_account = "glenn";
    c.driver.working = true;
    return c;
}

// The steps a server commits, in order, on `s`.
void commit_steps(Store& s) {
    std::uint64_t num = 0;
    auto step = [&](std::uint64_t session, std::vector<Change> changes, bool client) {
        ok(s.commit(session, changes, client ? "window-1" : "", client ? ++num : 0), "commit");
    };
    step(1, {info("rowan"), entry(0, "hello")}, true);
    step(1, {enqueue("what is the journal?")}, true);
    step(1, {driver(1), entry(1, "The journal is", false)}, false);
    step(1, {entry(1, "The journal is a log of records.")}, false);
    step(1, {dequeue()}, false);
    step(2, {info("emma"), entry(2, "a notice")}, true);
    step(3, {info("patrick", true)}, true);
    step(0, {}, true);
}

struct Disk {
    Bytes log;
    bool has_snapshot = false;
    Bytes snapshot;
};

Disk files(MemFs& fs) {
    Disk d;
    ok(fs.read_all(std::string(fz::kDir) + "/log", d.log), "read the log");
    std::vector<std::string> names;
    ok(fs.list(fz::kDir, names), "list the store");
    for (const std::string& n : names) {
        if (n == "snapshot") {
            d.has_snapshot = true;
            ok(fs.read_all(std::string(fz::kDir) + "/snapshot", d.snapshot), "read the snapshot");
        }
    }
    return d;
}

// The payloads of the records in `log` (whole, one after another).
std::vector<std::pair<std::uint64_t, std::uint64_t>> record_spans(const Bytes& log) {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> out;  // (offset, length with header)
    std::uint64_t at = 0;
    while (log.size() - at >= Journal::kRecordHeader) {
        const std::uint64_t n = get_u32(log.data() + at);
        if (n == 0 || n > log.size() - at - Journal::kRecordHeader)
            break;
        out.emplace_back(at, Journal::kRecordHeader + n);
        at += Journal::kRecordHeader + n;
    }
    return out;
}

Bytes snapshot_with(const Bytes& snapshot, std::uint64_t seq) {
    Bytes s = snapshot;
    put_u64(s.data() + 8, seq);
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(s.data(), 20));
    crc = crc32c(std::span<const std::uint8_t>(s.data() + Journal::kSnapshotHeader, s.size() - Journal::kSnapshotHeader),
                 crc);
    put_u32(s.data() + 20, crc);
    return s;
}

Bytes input(std::uint8_t flags, const Bytes* snapshot, const Bytes& log) {
    Bytes in{flags};
    if (snapshot != nullptr) {
        in.resize(5);
        put_u32(in.data() + 1, std::uint32_t(snapshot->size()));
        in.insert(in.end(), snapshot->begin(), snapshot->end());
    }
    in.insert(in.end(), log.begin(), log.end());
    return in;
}

} // namespace

namespace nexus::store::fuzz {

std::vector<std::pair<std::string, Bytes>> seeds() {
    std::vector<std::pair<std::string, Bytes>> out;
    auto seed = [&](const char* name, std::uint8_t flags, const Bytes* snapshot, const Bytes& log) {
        out.emplace_back(name, input(flags, snapshot, log));
    };

    // A store that never compacts: every step a record in the log.
    MemFs plain;
    {
        StoreOptions o;
        o.compact_bytes = std::uint64_t(1) << 40;
        std::unique_ptr<Store> s;
        ok(Store::open(plain, fz::kDir, o, s), "open the plain store");
        commit_steps(*s);
    }
    const Disk p = files(plain);
    const auto spans = record_spans(p.log);
    if (spans.size() < 4 || p.has_snapshot)
        die("the plain store did not leave a log of at least four records and no snapshot");

    // A store that compacts as it goes: a snapshot and the records after it.
    MemFs compacting;
    {
        StoreOptions o;
        o.compact_bytes = 300;
        std::unique_ptr<Store> s;
        ok(Store::open(compacting, fz::kDir, o, s), "open the compacting store");
        commit_steps(*s);
        ok(s->commit(1, std::vector<Change>{entry(0, "one more after the snapshot")}), "commit after the snapshot");
    }
    const Disk c = files(compacting);
    if (!c.has_snapshot)
        die("the compacting store wrote no snapshot");

    // Each record's payload byte, damaged.
    auto damaged = [&](std::size_t record) {
        Bytes log = p.log;
        log[spans[record].first + Journal::kRecordHeader] ^= 0x40;
        return log;
    };
    const Bytes torn(p.log.begin(), p.log.end() - std::ptrdiff_t(spans.back().second / 2));
    const std::uint64_t last = spans.size();

    seed("empty", 0, nullptr, Bytes{});
    seed("log", 0, nullptr, p.log);
    seed("snapshot-and-log", fz::kSnapshot, &c.snapshot, c.log);
    seed("snapshot-no-log", fz::kSnapshot | fz::kNoLog, &c.snapshot, Bytes{});
    seed("torn-tail", 0, nullptr, torn);
    seed("damaged-inside", 0, nullptr, damaged(1));                     // whole records after it: kept aside
    // A compaction stopped before it replaced the log: the snapshot stands for every record in it, one damaged.
    const Bytes covering = snapshot_with(c.snapshot, last);
    seed("covered", fz::kSnapshot, &covering, damaged(1));
    // The snapshot stands for the first records, and the log goes on after them.
    const Bytes partway = snapshot_with(c.snapshot, 2);
    seed("snapshot-partway", fz::kSnapshot, &partway, p.log);
    // A gap: the log's records start two after the snapshot's.
    const Bytes early(p.log.begin() + std::ptrdiff_t(spans[3].first), p.log.end());
    const Bytes first = snapshot_with(c.snapshot, 1);
    seed("gap", fz::kSnapshot, &first, early);
    // A log that ends before its snapshot.
    const Bytes beyond = snapshot_with(c.snapshot, last + 5);
    seed("log-before-snapshot", fz::kSnapshot, &beyond, p.log);
    seed("leftovers", fz::kSnapshot | fz::kLeftovers, &c.snapshot, c.log);
    // The same log for the fixing modes: a damaged checksum made right, and the numbers made consecutive.
    seed("fix-records", fz::kFixRecords | fz::kRenumber, nullptr, damaged(2));
    // A damaged snapshot: one byte of its payload changed under its checksum.
    Bytes bad = c.snapshot;
    bad.back() ^= 0x01;
    seed("damaged-snapshot", fz::kSnapshot, &bad, c.log);
    // The highest record number (the fuzzer's first finding, PR #1993: numbers never wrap): a snapshot standing for it,
    // with no record after; and a snapshot one before it with the record numbered it after. Both open, and take no
    // more records.
    const std::uint64_t max = ~std::uint64_t(0);
    const Bytes at_max = snapshot_with(c.snapshot, max);
    seed("max-snapshot", fz::kSnapshot, &at_max, Bytes{});
    const Bytes before_max = snapshot_with(c.snapshot, max - 1);
    Bytes last_record(p.log.begin() + std::ptrdiff_t(spans[0].first),
                      p.log.begin() + std::ptrdiff_t(spans[0].first + spans[0].second));
    put_u64(last_record.data() + 8, max);
    seed("max-record", fz::kSnapshot | fz::kFixRecords, &before_max, last_record);
    return out;
}

} // namespace nexus::store::fuzz
