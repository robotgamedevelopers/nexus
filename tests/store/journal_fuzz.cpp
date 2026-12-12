// libFuzzer target: the journal's recovery, which parses the log's records (and the snapshot) from the bytes a crash,
// a damaged disk or a bad restore left (Journal::open, src/store/journal.cpp), and the store's open over it
// (Store::open, which replays each record and the snapshot through its own decoders, src/store/store.cpp).
//
// The input is a store directory (journal_fuzz.h). Every run is in memory (MemFs): no files, time or network. Besides
// what AddressSanitizer and UndefinedBehaviorSanitizer catch, each open that succeeds is held to what journal.h says it
// does, and a failed check aborts with what was found:
//   - the records it returns are the numbers after the snapshot's up to last_seq(), none empty;
//   - the log it keeps and the tail it cut are the whole log, and a side file holds the cut bytes exactly;
//   - opened again, the journal finds the same snapshot and records, and nothing to cut or keep aside;
//   - a record appended and synced after that is read back after them;
//   - a store that opens opens again to the same sessions, next session id and client counters.
//
// Built with NEXUS_FUZZ=ON (clang): CMakeLists.txt. The seed corpus is written by journal_fuzz_seeds; the CI runs
// (.github/workflows/ci.yml, nightly.yml) and docs/ci-tiers.md, "Sanitizers and fuzzing" say how to run it.

#include "journal_fuzz.h"
#include "store/codec.h"
#include "store/journal.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace {

using namespace nexus::store;
namespace fz = nexus::store::fuzz;

[[noreturn]] void broken(const char* what) {
    std::fprintf(stderr, "journal_fuzz: %s\n", what);
    std::abort();
}

void expect(bool ok, const char* what) {
    if (!ok)
        broken(what);
}

std::string at(const char* name) { return std::string(fz::kDir) + "/" + name; }

// The record checksums made right (kFixRecords), and the numbers one after another (kRenumber).
void fix_records(Bytes& log, bool renumber) {
    std::uint64_t at = 0;
    std::uint64_t seq = 0;
    bool first = true;
    while (log.size() - at >= Journal::kRecordHeader) {
        std::uint8_t* p = log.data() + at;
        const std::uint64_t room = log.size() - at - Journal::kRecordHeader;
        std::uint32_t n = get_u32(p);
        if (room == 0)
            break;
        if (n == 0 || n > room) {
            n = std::uint32_t(1 + n % room);
            put_u32(p, n);
        }
        if (renumber) {
            if (first)
                seq = get_u64(p + 8);
            else
                put_u64(p + 8, ++seq);
            first = false;
        }
        std::uint32_t crc = crc32c(std::span<const std::uint8_t>(p, 4));
        crc = crc32c(std::span<const std::uint8_t>(p + 8, 8 + std::size_t(n)), crc);
        put_u32(p + 4, crc);
        at += Journal::kRecordHeader + n;
    }
}

void fix_snapshot(Bytes& snap) {
    if (snap.size() < Journal::kSnapshotHeader)
        snap.resize(Journal::kSnapshotHeader);
    put_u32(snap.data(), 0x4E53584E);  // "NXSN"
    put_u32(snap.data() + 4, 1);
    put_u32(snap.data() + 16, std::uint32_t(snap.size() - Journal::kSnapshotHeader));
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(snap.data(), 20));
    crc = crc32c(std::span<const std::uint8_t>(snap.data() + Journal::kSnapshotHeader,
                                               snap.size() - Journal::kSnapshotHeader), crc);
    put_u32(snap.data() + 20, crc);
}

void write(MemFs& fs, const char* name, const Bytes& b) {
    expect(fs.write_new(at(name), b).is_ok(), "MemFs refused a file of the input");
}

void check_journal(const MemFs& disk, const Bytes& log, bool has_log) {
    MemFs fs(disk);
    Journal::Recovery first;
    Bytes appended{0x5A, 0xA5};
    std::uint64_t last = 0;
    {
        Journal j(fs, fz::kDir);
        if (!j.open(first).is_ok())
            return;
        last = j.last_seq();
        expect(last >= first.snapshot_seq, "last_seq() is before the snapshot's number");
        expect(first.records.size() == last - first.snapshot_seq,
               "the records returned are not the numbers after the snapshot up to last_seq()");
        for (const Bytes& r : first.records)
            expect(!r.empty(), "a record returned is empty (a record holds at least one byte)");
        expect(j.durable_seq() == last, "durable_seq() is not last_seq() after open");
        const std::uint64_t whole = has_log ? log.size() : 0;
        expect(j.log_bytes() + first.cut_bytes == whole, "the log kept and the tail cut are not the whole log");
        if (!first.aside.empty()) {
            Bytes aside;
            expect(fs.read_all(at(first.aside.c_str()), aside).is_ok(), "the side file named is not there");
            expect(aside.size() == first.cut_bytes &&
                       std::equal(aside.begin(), aside.end(), log.end() - std::ptrdiff_t(first.cut_bytes)),
                   "the side file does not hold the cut bytes exactly");
        } else {
            expect(first.aside_records == 0 && !first.from_snapshot, "whole records past the cut, but no side file");
        }
        expect(j.append(appended).is_ok() && j.sync().is_ok(), "a record could not be appended after open");
    }
    Journal::Recovery again;
    Journal j(fs, fz::kDir);
    expect(j.open(again).is_ok(), "a journal that opened did not open again");
    expect(again.cut_bytes == 0 && again.aside.empty() && !again.from_snapshot,
           "opened again, the journal found more to cut or keep aside");
    expect(again.snapshot_seq == first.snapshot_seq && again.snapshot == first.snapshot,
           "opened again, the journal found another snapshot");
    expect(again.records.size() == first.records.size() + 1 && j.last_seq() == last + 1,
           "opened again, the journal does not end with the record appended after the first open");
    expect(std::equal(first.records.begin(), first.records.end(), again.records.begin()),
           "opened again, the journal found other records");
    expect(again.records.back() == appended, "opened again, the record appended reads back otherwise");
}

struct StoreState {
    std::map<std::uint64_t, Session> sessions;
    std::uint64_t next = 0;
    std::vector<std::pair<std::string, std::uint64_t>> applied;
    bool operator==(const StoreState&) const = default;
};

void check_store(const MemFs& disk) {
    MemFs fs(disk);
    StoreState first;
    {
        std::unique_ptr<Store> s;
        if (!Store::open(fs, fz::kDir, StoreOptions{}, s).is_ok())
            return;
        first = StoreState{s->sessions(), s->next_session(), s->applied_from("")};
    }
    std::unique_ptr<Store> s;
    expect(Store::open(fs, fz::kDir, StoreOptions{}, s).is_ok(), "a store that opened did not open again");
    expect(StoreState{s->sessions(), s->next_session(), s->applied_from("")} == first,
           "opened again, the store holds another state");
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0)
        return 0;
    const std::uint8_t flags = data[0];
    std::size_t pos = 1;
    Bytes snap;
    if ((flags & fz::kSnapshot) != 0) {
        std::uint32_t n = 0;
        if (size - pos >= 4) {
            n = get_u32(data + pos);
            pos += 4;
        } else {
            pos = size;
        }
        const std::size_t take = std::min<std::size_t>(n, size - pos);
        snap.assign(data + pos, data + pos + take);
        pos += take;
        if ((flags & fz::kFixSnapshot) != 0)
            fix_snapshot(snap);
    }
    Bytes log(data + pos, data + size);
    if ((flags & fz::kFixRecords) != 0)
        fix_records(log, (flags & fz::kRenumber) != 0);

    MemFs disk;
    expect(disk.make_dir(fz::kDir).is_ok(), "MemFs refused the store directory");
    if ((flags & fz::kSnapshot) != 0)
        write(disk, "snapshot", snap);
    const bool has_log = (flags & fz::kNoLog) == 0;
    if (has_log)
        write(disk, "log", log);
    if ((flags & fz::kLeftovers) != 0) {
        write(disk, "snapshot.tmp", snap);
        write(disk, "log.new", Bytes{});
    }
    expect(disk.sync_dir(fz::kDir).is_ok(), "MemFs refused to sync the store directory");

    check_journal(disk, log, has_log);
    check_store(disk);
    return 0;
}
