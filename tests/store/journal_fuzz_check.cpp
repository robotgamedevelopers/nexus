// The journal's fuzz checks (journal_fuzz_check.h). Each input is a store directory (journal_fuzz.h); every run is in
// memory (MemFs): no files, time or network.
//
// Two kinds of check. Against a reference: the input's bytes are read again here, by code that shares nothing with
// Journal but the CRC, as journal.h describes the layout (the longest run of whole, checksummed records numbered one
// after another; the snapshot whole or damaged; a gap or a log that ends before its snapshot refused; a log the
// snapshot covers opened from the snapshot; whole records past the cut kept aside), and Journal::open must agree:
// open or refuse as the reference does, and return the same snapshot, records, last number, cut and side file. And
// self-consistency: the log kept and the tail cut are the whole log, a side file holds the cut bytes exactly, the
// journal opened again finds the same and nothing to cut, a record appended after open reads back, and a store that
// opens opens again to the same state.

#include "journal_fuzz_check.h"

#include "journal_fuzz.h"
#include "store/store.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>

namespace nexus::store::fuzz {

namespace {

std::string at(const char* name) { return std::string(kDir) + "/" + name; }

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

constexpr std::uint32_t kMagic = 0x4E53584E;  // "NXSN"
constexpr std::uint64_t kMaxSeq = ~std::uint64_t(0);  // the highest record number: numbers never wrap

void fix_snapshot(Bytes& snap) {
    if (snap.size() < Journal::kSnapshotHeader)
        snap.resize(Journal::kSnapshotHeader);
    put_u32(snap.data(), kMagic);
    put_u32(snap.data() + 4, 1);
    put_u32(snap.data() + 16, std::uint32_t(snap.size() - Journal::kSnapshotHeader));
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(snap.data(), 20));
    crc = crc32c(std::span<const std::uint8_t>(snap.data() + Journal::kSnapshotHeader,
                                               snap.size() - Journal::kSnapshotHeader), crc);
    put_u32(snap.data() + 20, crc);
}

// One input, read: the files of the store directory it stands for.
struct Input {
    bool has_snapshot = false;
    bool has_log = true;
    bool leftovers = false;
    Bytes snapshot;
    Bytes log;
};

Input decode(std::span<const std::uint8_t> in) {
    Input out;
    if (in.empty())
        return out;
    const std::uint8_t flags = in[0];
    std::size_t pos = 1;
    out.has_snapshot = (flags & kSnapshot) != 0;
    out.has_log = (flags & kNoLog) == 0;
    out.leftovers = (flags & kLeftovers) != 0;
    if (out.has_snapshot) {
        std::uint32_t n = 0;
        if (in.size() - pos >= 4) {
            n = get_u32(in.data() + pos);
            pos += 4;
        } else {
            pos = in.size();
        }
        const std::size_t take = std::min<std::size_t>(n, in.size() - pos);
        out.snapshot.assign(in.begin() + std::ptrdiff_t(pos), in.begin() + std::ptrdiff_t(pos + take));
        pos += take;
        if ((flags & kFixSnapshot) != 0)
            fix_snapshot(out.snapshot);
    }
    out.log.assign(in.begin() + std::ptrdiff_t(pos), in.end());
    if ((flags & kFixRecords) != 0)
        fix_records(out.log, (flags & kRenumber) != 0);
    return out;
}

MemFs disk_of(const Input& in) {
    MemFs disk;
    (void)disk.make_dir(kDir);
    if (in.has_snapshot)
        (void)disk.write_new(at("snapshot"), in.snapshot);
    if (in.has_log)
        (void)disk.write_new(at("log"), in.log);
    if (in.leftovers) {
        (void)disk.write_new(at("snapshot.tmp"), in.snapshot);
        (void)disk.write_new(at("log.new"), Bytes{});
    }
    (void)disk.sync_dir(kDir);
    return disk;
}

// ---- the reference: journal.h's layout, read with no code of Journal's ----

// A whole record at `p` with `room` bytes after it: its length fits and is not 0, and its checksum holds.
bool whole_record(const std::uint8_t* p, std::uint64_t room, std::uint32_t& n, std::uint64_t& seq) {
    if (room < Journal::kRecordHeader)
        return false;
    n = std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
    if (n == 0 || n > room - Journal::kRecordHeader)
        return false;
    seq = 0;
    for (int i = 7; i >= 0; --i)
        seq = seq << 8 | p[8 + i];
    const std::uint32_t want =
        std::uint32_t(p[4]) | std::uint32_t(p[5]) << 8 | std::uint32_t(p[6]) << 16 | std::uint32_t(p[7]) << 24;
    Bytes covered(p, p + 4);
    covered.insert(covered.end(), p + 8, p + Journal::kRecordHeader + n);
    return crc32c(covered) == want;
}

struct Expect {
    bool opens = false;
    std::string why;  // when it does not: which rule refuses it
    std::uint64_t snapshot_seq = 0;
    Bytes snapshot;
    std::vector<Bytes> records;
    std::uint64_t last = 0;
    std::uint64_t cut_bytes = 0;
    bool aside = false;
    bool from_snapshot = false;
};

Expect reference(const Input& in) {
    Expect e;
    if (in.has_snapshot) {
        const Bytes& s = in.snapshot;
        bool whole = s.size() >= Journal::kSnapshotHeader && get_u32(s.data()) == kMagic && get_u32(s.data() + 4) == 1 &&
                     std::uint64_t(get_u32(s.data() + 16)) == s.size() - Journal::kSnapshotHeader;
        if (whole) {
            Bytes covered(s.begin(), s.begin() + 20);
            covered.insert(covered.end(), s.begin() + Journal::kSnapshotHeader, s.end());
            whole = crc32c(covered) == get_u32(s.data() + 20);
        }
        if (!whole) {
            e.why = "a damaged snapshot";
            return e;
        }
        e.snapshot_seq = get_u64(s.data() + 8);
        e.snapshot.assign(s.begin() + Journal::kSnapshotHeader, s.end());
    }
    if (!in.has_log) {
        if (in.has_snapshot) {
            e.why = "a snapshot with no log";
            return e;
        }
        e.opens = true;
        return e;
    }
    const Bytes& log = in.log;
    const std::uint64_t size = log.size();
    // The longest run of whole records numbered one after another, from the start.
    std::vector<std::pair<std::uint64_t, Bytes>> run;
    std::uint64_t cut = 0;
    for (;;) {
        std::uint32_t n = 0;
        std::uint64_t seq = 0;
        if (!whole_record(log.data() + cut, size - cut, n, seq))
            break;
        // One after another; nothing follows the highest number (journal.h: numbers never wrap).
        if (!run.empty() && (run.back().first == kMaxSeq || seq != run.back().first + 1))
            break;
        run.emplace_back(seq, Bytes(log.begin() + std::ptrdiff_t(cut + Journal::kRecordHeader),
                                    log.begin() + std::ptrdiff_t(cut + Journal::kRecordHeader + n)));
        cut += Journal::kRecordHeader + n;
    }
    const std::uint64_t snap = e.snapshot_seq;
    const std::uint64_t prev = run.empty() ? 0 : run.back().first;
    // Whole records numbered past `after` (and within the log's length of it) from byte `from` on, at any offset.
    struct Found {
        std::uint64_t count = 0, highest = 0, last_seq = 0, last_end = 0;
    };
    auto past = [&](std::uint64_t from, std::uint64_t after) {
        Found f;
        for (std::uint64_t o = from; size - o >= Journal::kRecordHeader; ++o) {
            std::uint32_t n = 0;
            std::uint64_t seq = 0;
            if (!whole_record(log.data() + o, size - o, n, seq) || seq <= after || seq - after > size)
                continue;
            ++f.count;
            f.highest = std::max(f.highest, seq);
            f.last_seq = seq;
            f.last_end = o + Journal::kRecordHeader + n;
            o = f.last_end - 1;
        }
        return f;
    };
    if (!run.empty() && prev < snap) {
        // Covered: past the damage, only records the snapshot holds, ending with its own last record at the log's end.
        const Found f = cut < size ? past(cut, prev) : Found{};
        if (cut < size && f.highest <= snap && f.last_seq == snap && f.last_end == size) {
            e.opens = true;
            e.from_snapshot = true;
            e.aside = true;
            e.last = snap;
            e.cut_bytes = size;
            return e;
        }
        e.why = "a log that ends before its snapshot";
        return e;
    }
    std::optional<std::uint64_t> first_after;
    for (const auto& [seq, payload] : run) {
        if (seq > snap) {
            if (!first_after)
                first_after = seq;
            e.records.push_back(payload);
        }
    }
    if (first_after && *first_after != snap + 1) {
        e.why = "a gap after the snapshot";
        e.records.clear();
        return e;
    }
    e.opens = true;
    e.last = first_after ? prev : snap;
    e.cut_bytes = size - cut;
    e.aside = cut < size && past(cut, e.last).count > 0;
    return e;
}

// ---- the checks ----

std::string check_journal(const MemFs& disk, const Input& in, Journal::Fault fault) {
    const Expect want = reference(in);
    MemFs fs(disk);
    Journal::Recovery first;
    const Bytes appended{0x5A, 0xA5};
    std::uint64_t last = 0;
    {
        Journal j(fs, kDir, fault);
        const Status s = j.open(first);
        if (!s.is_ok()) {
            if (want.opens)
                return "Journal::open refused a store the reference opens: " + s.message();
            return "";
        }
        if (!want.opens)
            return "Journal::open opened a store the reference refuses (" + want.why + ")";
        last = j.last_seq();
        if (first.snapshot_seq != want.snapshot_seq || first.snapshot != want.snapshot)
            return "the snapshot opened is not the reference's";
        if (first.records != want.records)
            return "the records opened are not the reference's (" + std::to_string(first.records.size()) + " for " +
                   std::to_string(want.records.size()) + ")";
        if (last != want.last)
            return "last_seq() is " + std::to_string(last) + ", the reference's " + std::to_string(want.last);
        if (first.cut_bytes != want.cut_bytes)
            return "the tail cut is " + std::to_string(first.cut_bytes) + " bytes, the reference's " +
                   std::to_string(want.cut_bytes);
        if (first.from_snapshot != want.from_snapshot)
            return "opened from the snapshot where the reference does not, or not where it does";
        if (first.aside.empty() == want.aside)
            return want.aside ? "whole records past the cut were not kept aside" : "a side file with no whole record past the cut";
        if (first.records.size() != last - first.snapshot_seq)
            return "the records returned are not the numbers after the snapshot up to last_seq()";
        if (j.durable_seq() != last)
            return "durable_seq() is not last_seq() after open";
        if (j.log_bytes() + first.cut_bytes != (in.has_log ? in.log.size() : 0))
            return "the log kept and the tail cut are not the whole log";
        if (!first.aside.empty()) {
            Bytes aside;
            if (!fs.read_all(at(first.aside.c_str()), aside).is_ok())
                return "the side file named is not there";
            if (aside.size() != first.cut_bytes ||
                !std::equal(aside.begin(), aside.end(), in.log.end() - std::ptrdiff_t(first.cut_bytes)))
                return "the side file does not hold the cut bytes exactly";
        }
        if (last == kMaxSeq) {
            // At the highest number the next record (and a compaction) is refused before anything changes, the
            // journal does not fail, and goes on; reopened below, it holds what it held.
            const std::uint64_t bytes = j.log_bytes();
            const Status a = j.append(appended);
            if (a.code() != Status::Code::Refused || j.failed() || j.last_seq() != last || j.log_bytes() != bytes ||
                !j.sync().is_ok())
                return "a record after the highest number was not refused cleanly";
            const Status c = j.compact(appended);
            if (c.code() != Status::Code::Refused || j.failed())
                return "a compaction at the highest number was not refused cleanly";
        } else if (!j.append(appended).is_ok() || !j.sync().is_ok()) {
            return "a record could not be appended after open";
        }
    }
    const bool took = last != kMaxSeq;
    Journal::Recovery again;
    Journal j(fs, kDir);
    const Status s = j.open(again);
    if (!s.is_ok())
        return "a journal that opened did not open again: " + s.message();
    if (again.cut_bytes != 0 || !again.aside.empty() || again.from_snapshot)
        return "opened again, the journal found more to cut or keep aside";
    if (again.snapshot_seq != first.snapshot_seq || again.snapshot != first.snapshot)
        return "opened again, the journal found another snapshot";
    if (again.records.size() != first.records.size() + (took ? 1 : 0) || j.last_seq() != last + (took ? 1 : 0))
        return took ? "opened again, the journal does not end with the record appended after the first open"
                    : "opened again, the journal holds a record past the highest number";
    if (!std::equal(first.records.begin(), first.records.end(), again.records.begin()))
        return "opened again, the journal found other records";
    if (took && again.records.back() != appended)
        return "opened again, the record appended reads back otherwise";
    return "";
}

struct StoreState {
    std::map<std::uint64_t, Session> sessions;
    std::uint64_t next = 0;
    std::vector<std::pair<std::string, std::uint64_t>> applied;
    bool operator==(const StoreState&) const = default;
};

std::string check_store(const MemFs& disk) {
    MemFs fs(disk);
    StoreState first;
    {
        std::unique_ptr<Store> s;
        if (!Store::open(fs, kDir, StoreOptions{}, s).is_ok())
            return "";
        first = StoreState{s->sessions(), s->next_session(), s->applied_from("")};
        if (s->journal().last_seq() == kMaxSeq) {
            // At the highest record number a step is refused, nothing changes, and the store goes on, readable.
            const Status c = s->commit(0, std::vector<Change>{}, "journal-fuzz", s->applied("journal-fuzz") + 1);
            if (c.code() != Status::Code::Refused || s->failed())
                return "a step at the highest record number was not refused cleanly";
            if (!(StoreState{s->sessions(), s->next_session(), s->applied_from("")} == first))
                return "a step refused at the highest record number changed the store";
        }
    }
    std::unique_ptr<Store> s;
    const Status st = Store::open(fs, kDir, StoreOptions{}, s);
    if (!st.is_ok())
        return "a store that opened did not open again: " + st.message();
    if (!(StoreState{s->sessions(), s->next_session(), s->applied_from("")} == first))
        return "opened again, the store holds another state";
    return "";
}

} // namespace

std::string check(std::span<const std::uint8_t> input, Journal::Fault fault) {
    if (input.empty())
        return "";
    const Input in = decode(input);
    const MemFs disk = disk_of(in);
    std::string broken = check_journal(disk, in, fault);
    if (broken.empty() && fault == Journal::Fault::None)
        broken = check_store(disk);
    return broken;
}

bool opens(std::span<const std::uint8_t> input) {
    const Input in = decode(input);
    MemFs fs = disk_of(in);
    Journal::Recovery out;
    Journal j(fs, kDir);
    return j.open(out).is_ok();
}

bool opens_at_max(std::span<const std::uint8_t> input) {
    const Input in = decode(input);
    MemFs fs = disk_of(in);
    Journal::Recovery out;
    Journal j(fs, kDir);
    return j.open(out).is_ok() && j.last_seq() == kMaxSeq;
}

} // namespace nexus::store::fuzz
