// Writes the seed corpus of the journal's fuzz target (journal_fuzz.cpp) into the directory it is given, one file per
// shape of store directory, in the target's input form (journal_fuzz.h). The records and the snapshot are real: a
// Store on a MemFs commits a server's kinds of step (a session made, entries, a queue, a driver, a dequeue, a closed
// session, a client's counter) and compacts, and the seeds are made from the bytes it wrote. So the corpus follows the
// formats as they change, and is never a binary kept in the repository.
//
//   usage: journal_fuzz_seeds <directory>

#include "journal_fuzz.h"
#include "store/codec.h"
#include "store/journal.h"
#include "store/store.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::store;
namespace fz = nexus::store::fuzz;

[[noreturn]] void die(const std::string& what) {
    std::fprintf(stderr, "journal_fuzz_seeds: %s\n", what.c_str());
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

void seed(const std::string& dir, const char* name, std::uint8_t flags, const Bytes* snapshot, const Bytes& log) {
    Bytes in{flags};
    if (snapshot != nullptr) {
        in.resize(5);
        put_u32(in.data() + 1, std::uint32_t(snapshot->size()));
        in.insert(in.end(), snapshot->begin(), snapshot->end());
    }
    in.insert(in.end(), log.begin(), log.end());
    std::ofstream f(dir + "/" + name, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(in.data()), std::streamsize(in.size()));
    if (!f)
        die("could not write " + dir + "/" + name);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2)
        die("usage: journal_fuzz_seeds <directory>");
    const std::string dir = argv[1];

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

    seed(dir, "empty", 0, nullptr, Bytes{});
    seed(dir, "log", 0, nullptr, p.log);
    seed(dir, "snapshot-and-log", fz::kSnapshot, &c.snapshot, c.log);
    seed(dir, "snapshot-no-log", fz::kSnapshot | fz::kNoLog, &c.snapshot, Bytes{});
    seed(dir, "torn-tail", 0, nullptr, torn);
    seed(dir, "damaged-inside", 0, nullptr, damaged(1));                     // whole records after it: kept aside
    // A compaction stopped before it replaced the log: the snapshot stands for every record in it, one damaged.
    const Bytes covering = snapshot_with(c.snapshot, last);
    seed(dir, "covered", fz::kSnapshot, &covering, damaged(1));
    // The snapshot stands for the first records, and the log goes on after them.
    const Bytes partway = snapshot_with(c.snapshot, 2);
    seed(dir, "snapshot-partway", fz::kSnapshot, &partway, p.log);
    // A gap: the log's records start two after the snapshot's.
    const Bytes early(p.log.begin() + std::ptrdiff_t(spans[3].first), p.log.end());
    const Bytes first = snapshot_with(c.snapshot, 1);
    seed(dir, "gap", fz::kSnapshot, &first, early);
    // A log that ends before its snapshot.
    const Bytes beyond = snapshot_with(c.snapshot, last + 5);
    seed(dir, "log-before-snapshot", fz::kSnapshot, &beyond, p.log);
    seed(dir, "leftovers", fz::kSnapshot | fz::kLeftovers, &c.snapshot, c.log);
    // The same log for the fixing modes: a damaged checksum made right, and the numbers made consecutive.
    seed(dir, "fix-records", fz::kFixRecords | fz::kRenumber, nullptr, damaged(2));
    std::printf("journal_fuzz_seeds: 12 seeds in %s (%zu records, %zu bytes of log)\n", dir.c_str(), spans.size(),
                p.log.size());
    return 0;
}
