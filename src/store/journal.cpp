// The journal: models/store/Journal.tla, step for step. Each filesystem call below is one action of that spec; the
// comments name it.

#include "store/journal.h"

#include <algorithm>
#include <array>

namespace nexus::store {

namespace {

constexpr std::uint32_t kMagic = 0x4E53584E;  // "NXSN"
constexpr std::uint32_t kFormat = 1;
constexpr std::uint32_t kBatchEnd = 0x3142584Eu;  // "NXB1"

// The batch end is part of the last payload, never a pseudo-record an older journal might truncate.
// Its length and sequence can be checked independently of the record header and its CRC.
using Trailer = std::array<std::uint8_t, Journal::kTrailer>;

Trailer trailer(std::uint32_t n, std::uint64_t seq) {
    Trailer t{};
    put_u32(t.data(), kBatchEnd);
    put_u32(t.data() + 4, n);
    put_u64(t.data() + 8, seq);
    put_u32(t.data() + 16, crc32c(std::span(t).first(16)));
    return t;
}

// Does the first damaged record end a batch? A later short append may follow it. Its independent
// trailer survives a damaged length or sequence. If the header agrees, tolerate one damaged byte
// in the trailer itself too. Only use this evidence to keep bytes aside, never to replay them.
bool damaged_end(std::span<const std::uint8_t> tail, std::uint64_t next) {
    if (tail.size() <= Journal::kRecordHeader + Journal::kTrailer)
        return false;
    const auto payload = tail.subspan(Journal::kRecordHeader);
    const auto n = get_u32(tail.data());
    if (n > Journal::kTrailer && n <= payload.size() && get_u64(tail.data() + 8) == next) {
        const auto suffix = payload.first(n).last(Journal::kTrailer);
        const Trailer expected = trailer(n, next);
        unsigned different = 0;
        for (std::size_t i = 0; i < expected.size(); ++i)
            different += expected[i] != suffix[i];
        if (different <= 1)
            return true;
    }
    // An intact footer points back to this exact start even if its header cannot be read.
    const auto limit = std::min<std::uint64_t>(payload.size(), Journal::kMaxPayload);
    for (std::size_t end = Journal::kTrailer + 1; end <= limit; ++end) {
        const auto* candidate = payload.data() + end - Journal::kTrailer;
        if (get_u32(candidate) == kBatchEnd && get_u32(candidate + 4) == end &&
            Journal::has_trailer(payload.first(end), next))
            return true;
    }
    return false;
}

void seal(std::span<std::uint8_t> record) {
    put_u32(record.data(), std::uint32_t(record.size() - Journal::kRecordHeader));
    const auto crc = crc32c(record.first(4));
    put_u32(record.data() + 4, crc32c(record.subspan(8), crc));
}

Bytes snapshot_bytes(std::uint64_t seq, std::span<const std::uint8_t> payload) {
    Bytes out(Journal::kSnapshotHeader + payload.size());
    put_u32(out.data(), kMagic);
    put_u32(out.data() + 4, kFormat);
    put_u64(out.data() + 8, seq);
    put_u32(out.data() + 16, std::uint32_t(payload.size()));
    std::copy(payload.begin(), payload.end(), out.begin() + Journal::kSnapshotHeader);
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(out.data(), 20));
    crc = crc32c(std::span<const std::uint8_t>(out.data() + Journal::kSnapshotHeader, payload.size()), crc);
    put_u32(out.data() + 20, crc);
    return out;
}

bool has(const std::vector<std::string>& names, const char* name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

// The whole records in the log from byte `from` on whose number is past `last` (and within the log's length of it, so
// that random bytes are not checksummed at every offset): how many, and the highest number. Every offset is tried, as
// the damage may have hit a header.
void whole_after(const Bytes& log, std::uint64_t from, std::uint64_t last, std::uint64_t& whole, std::uint64_t& upto) {
    whole = upto = 0;
    for (std::uint64_t at = from; log.size() - at >= Journal::kRecordHeader; ++at) {
        const std::uint8_t* p = log.data() + at;
        const std::uint32_t n = get_u32(p);
        if (n == 0 || n > log.size() - at - Journal::kRecordHeader)
            continue;
        const std::uint64_t seq = get_u64(p + 8);
        if (seq <= last || seq - last > log.size())
            continue;
        std::uint32_t crc = crc32c(std::span<const std::uint8_t>(p, 4));
        crc = crc32c(std::span<const std::uint8_t>(p + 8, 8 + std::size_t(n)), crc);
        if (crc != get_u32(p + 4))
            continue;
        ++whole;
        upto = std::max(upto, seq);
        at += Journal::kRecordHeader + n - 1;
    }
}

// Whether the log past byte `from` holds only records the snapshot stands for, ending with the snapshot's own last
// record (number `snap`), whole, at the log's very end: the log a compaction was replacing when it stopped, damaged
// inside records the snapshot holds. `whole`: the whole records found past `from` (numbered past `prev`).
bool covered_by_snapshot(const Bytes& log, std::uint64_t from, std::uint64_t prev, std::uint64_t snap,
                         std::uint64_t& whole) {
    whole = 0;
    std::uint64_t last_seq = 0, last_end = 0;
    for (std::uint64_t at = from; log.size() - at >= Journal::kRecordHeader; ++at) {
        const std::uint8_t* p = log.data() + at;
        const std::uint32_t n = get_u32(p);
        if (n == 0 || n > log.size() - at - Journal::kRecordHeader)
            continue;
        const std::uint64_t seq = get_u64(p + 8);
        if (seq <= prev || seq - prev > log.size())
            continue;
        std::uint32_t crc = crc32c(std::span<const std::uint8_t>(p, 4));
        crc = crc32c(std::span<const std::uint8_t>(p + 8, 8 + std::size_t(n)), crc);
        if (crc != get_u32(p + 4))
            continue;
        if (seq > snap)
            return false;   // a record the snapshot does not hold
        ++whole;
        last_seq = seq;
        last_end = at + Journal::kRecordHeader + n;
        at = last_end - 1;
    }
    return last_seq == snap && last_end == log.size();
}

// A side file's name no file in the directory has: log.cut.<last>, then .1, .2, ... (one a crash left half written
// keeps its name, and is not written over).
std::string aside_name(const std::vector<std::string>& names, std::uint64_t last) {
    const std::string base = "log.cut." + std::to_string(last);
    std::string name = base;
    for (int i = 1; std::find(names.begin(), names.end(), name) != names.end(); ++i)
        name = base + "." + std::to_string(i);
    return name;
}

} // namespace

bool Journal::has_trailer(std::span<const std::uint8_t> payload, std::uint64_t seq) {
    if (payload.size() <= kTrailer || payload.size() > kMaxPayload)
        return false;
    const auto suffix = payload.last(kTrailer);
    const Trailer expected = trailer(std::uint32_t(payload.size()), seq);
    return std::equal(expected.begin(), expected.end(), suffix.begin());
}

Journal::Journal(Fs& fs, std::string dir, Fault fault, Observer* observer)
    : fs_(fs), dir_(std::move(dir)), fault_(fault), observer_(observer) {}

Status Journal::fail(Status s) {
    if (!s.is_ok())
        failed_ = true;
    return s;
}

Status Journal::check() const {
    if (failed_)
        return Status::failed("journal " + dir_ + ": an earlier write or sync failed, so what is on disk is unknown; "
                              "restart the server to reopen the store from what is durable");
    if (!open_)
        return Status::failed("journal " + dir_ + ": not open");
    return Status::ok();
}

Status Journal::open(Recovery& out) {
    out = Recovery{};
    last_ = durable_ = log_bytes_ = 0;
    open_ = false;
    failed_ = false;
    log_.reset();
    unwritten_.clear();
    framed_end_.reset();
    Status s = fs_.make_dir(dir_);
    if (!s.is_ok())
        return fail(s);
    std::vector<std::string> names;
    s = fs_.list(dir_, names);
    if (!s.is_ok())
        return fail(s);

    // RemoveTmp: a compaction that did not finish.
    if (has(names, "snapshot.tmp") && !(s = fs_.remove(path("snapshot.tmp"))).is_ok())
        return fail(s);
    if (has(names, "log.new") && !(s = fs_.remove(path("log.new"))).is_ok())
        return fail(s);

    // Recover: the snapshot, then the longest run of whole records in the log.
    std::uint64_t snap_seq = 0;
    if (has(names, "snapshot")) {
        Bytes b;
        if (!(s = fs_.read_all(path("snapshot"), b)).is_ok())
            return fail(s);
        bool whole = b.size() >= kSnapshotHeader && get_u32(b.data()) == kMagic && get_u32(b.data() + 4) == kFormat &&
                     get_u32(b.data() + 16) == b.size() - kSnapshotHeader;
        if (whole) {
            std::uint32_t crc = crc32c(std::span<const std::uint8_t>(b.data(), 20));
            crc = crc32c(std::span<const std::uint8_t>(b.data() + kSnapshotHeader, b.size() - kSnapshotHeader), crc);
            whole = crc == get_u32(b.data() + 20);
        }
        if (!whole)
            return fail(Status::failed(
                "journal " + dir_ + ": the snapshot is damaged (it is synced before it is named, so this is a disk "
                "fault, not a crash); restore the store directory from a backup"));
        snap_seq = get_u64(b.data() + 8);
        out.snapshot.assign(b.begin() + kSnapshotHeader, b.end());
    }
    out.snapshot_seq = snap_seq;

    if (!has(names, "log")) {
        if (has(names, "snapshot"))
            return fail(Status::failed("journal " + dir_ + ": the snapshot is there but the log is missing; restore "
                                       "the store directory from a backup"));
        // A new journal: the log, durably named.
        if (!(s = fs_.create(path("log"))).is_ok() || !(s = fs_.sync_dir(dir_)).is_ok())
            return fail(s);
    }

    Bytes log;
    if (!(s = fs_.read_all(path("log"), log)).is_ok())
        return fail(s);
    std::uint64_t at = 0;
    std::uint64_t prev = 0;
    std::uint64_t last_at = 0;
    std::uint64_t first_after = 0;
    std::uint64_t count = 0;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> spans;  // (offset, seq) of each record kept
    while (log.size() - at >= kRecordHeader) {
        const std::uint8_t* p = log.data() + at;
        std::uint32_t n = get_u32(p);
        if (n == 0 || n > log.size() - at - kRecordHeader)
            break;
        std::uint32_t crc = crc32c(std::span<const std::uint8_t>(p, 4));
        crc = crc32c(std::span<const std::uint8_t>(p + 8, 8 + std::size_t(n)), crc);
        if (crc != get_u32(p + 4) && fault_ != Fault::AcceptTorn)
            break;
        std::uint64_t seq = get_u64(p + 8);
        if (count > 0 && seq != prev + 1)
            break;
        spans.emplace_back(at, seq);
        prev = seq;
        last_at = at;
        at += kRecordHeader + n;
        ++count;
    }
    std::uint64_t cut = at;
    if (fault_ == Fault::CutTooFar && cut < log.size() && !spans.empty()) {
        cut = last_at;
        spans.pop_back();
        prev = spans.empty() ? 0 : spans.back().second;
    }
    // Covered: the log ends before the snapshot's number only because it is damaged inside records the snapshot holds.
    // It is the log a compaction was replacing when it stopped (the snapshot named, log.new not yet renamed over it):
    // past the damage it still holds the snapshot's own last record, whole, at its very end, and nothing the snapshot
    // does not hold. Nothing is lost, so the store opens from the snapshot: the old log is kept aside, then emptied
    // (Journal.tla Recover, CoveredLog; BROKEN refusecovered: refused as a log that ends early).
    bool covered = false;
    std::uint64_t covered_whole = 0;
    if (!spans.empty() && prev < snap_seq && cut < log.size() && fault_ != Fault::RefuseCovered &&
        covered_by_snapshot(log, cut, prev, snap_seq, covered_whole)) {
        covered = true;
        spans.clear();
        prev = 0;
        cut = 0;
    }
    // The decision: the last record is the log's last whole one, or the snapshot's when the log holds nothing after it.
    // It goes to the observer before it is checked, so that a trace shows a faulty decision even when the checks below
    // then refuse the disk it leaves.
    for (const auto& [off, seq] : spans) {
        if (seq > snap_seq && first_after == 0)
            first_after = seq;
    }
    std::uint64_t last = first_after == 0 ? snap_seq : prev;
    if (observer_ != nullptr)
        observer_->recovered(last, snap_seq, cut);

    if (!spans.empty() && prev < snap_seq)
        return fail(Status::failed("journal " + dir_ + ": the log ends at record " + std::to_string(prev) +
                                   " but the snapshot stands for records to " + std::to_string(snap_seq) +
                                   "; restore the store directory from a backup"));
    if (first_after != 0 && first_after != snap_seq + 1)
        return fail(Status::failed("journal " + dir_ + ": records " + std::to_string(snap_seq + 1) + " to " +
                                   std::to_string(first_after - 1) + " are missing; restore the store directory "
                                   "from a backup"));
    for (const auto& [off, seq] : spans) {
        if (seq <= snap_seq)
            continue;
        std::uint32_t n = get_u32(log.data() + off);
        out.records.emplace_back(log.begin() + std::ptrdiff_t(off + kRecordHeader),
                                 log.begin() + std::ptrdiff_t(off + kRecordHeader + n));
    }
    last_ = last;
    durable_ = last_;
    out.cut_bytes = log.size() - cut;

    // KeepAside: a whole record past the cut means the cut is not only a torn tail. It is damage inside what was
    // written (a bad sector or a badly restored log under synced records, or a crash that tore a batch in its middle),
    // and the checksum cannot tell which. The cut bytes are kept in a side file, synced and durably named, before the
    // log is cut, and the open says so (Recovery::aside).
    if (cut < log.size() && fault_ != Fault::NoTruncate) {
        std::uint64_t whole = 0, upto = 0;
        whole_after(log, cut, last, whole, upto);
        if (covered) {
            whole = covered_whole;
            upto = snap_seq;
        }
        out.damaged_end = whole == 0 && fault_ != Fault::IgnoreBatchEnd &&
                          damaged_end(std::span(log).subspan(cut), last + 1);
        if (out.damaged_end || (whole > 0 && fault_ != Fault::NoKeepAside) || covered) {
            const std::string name = aside_name(names, last);
            const std::string at = dir_ + "/" + name;
            if (!(s = fs_.write_new(at, std::span<const std::uint8_t>(log.data() + cut, log.size() - cut))).is_ok() ||
                !(s = fs_.sync_dir(dir_)).is_ok())
                return fail(Status::failed(
                    "journal " + dir_ + ": the log is damaged at byte " + std::to_string(cut) +
                    (out.damaged_end ? " in a record with a batch trailer" :
                     ", with " + std::to_string(whole) + " whole record" + (whole == 1 ? "" : "s") +
                     " after it (to record " + std::to_string(upto) + ")") +
                    "; the cut bytes could not be kept aside in " + at + " (" + s.message() +
                    "), so the log was left as it is; free the disk, then start the server again"));
            out.aside = name;
            out.aside_records = whole;
            out.aside_last = upto;
            out.from_snapshot = covered;
        }
    }

    // Truncate, then sync it: the next record starts at a clean end. Synced with no cut too: what was read may be bytes
    // a process wrote and never synced (it ended first), which are trusted only once they are durable.
    // (Journal.tla Recover, Truncate, then SyncFile("log") in "truncsync".)
    const bool cutting = cut < log.size() && fault_ != Fault::NoTruncate;
    if (cutting) {
        if (!(s = fs_.truncate(path("log"), cut)).is_ok())
            return fail(s);
        log_bytes_ = cut;
    } else {
        log_bytes_ = log.size();
    }
    if ((cutting || fault_ != Fault::NoOpenSync) && !(s = fs_.sync(path("log"))).is_ok())
        return fail(s);
    durable_bytes_ = log_bytes_;
    // The log, open from here on: every batch is written and flushed through it.
    if (!(s = fs_.open_append(path("log"), log_)).is_ok()) {
        return fail(s);
    }
    open_ = true;
    return Status::ok();
}

Status Journal::append(std::span<const std::uint8_t> payload, Payload kind) {
    Status s = check();
    if (!s.is_ok())
        return s;
    if (payload.empty())
        return Status::refused("journal " + dir_ + ": a record needs at least one byte");
    if (payload.size() > max_payload_)
        return Status::refused("journal " + dir_ + ": a record of " + std::to_string(payload.size()) +
                               " bytes is past the " + std::to_string(max_payload_) + " its length holds");
    if (kind == Payload::Framed && kTrailer > max_payload_ - payload.size())
        return Status::refused("journal " + dir_ + ": record and batch trailer exceed the size limit; shorten the record");
    // A following record ends the previous one without a trailer. Delay its checksum until we
    // know that, so even a single large record is checksummed just once.
    if (framed_end_)
        seal(std::span(unwritten_).subspan(*framed_end_));
    const auto start = unwritten_.size();
    unwritten_.resize(start + kRecordHeader);
    put_u64(unwritten_.data() + start + 8, ++last_);
    unwritten_.insert(unwritten_.end(), payload.begin(), payload.end());
    if (kind == Payload::Framed) {
        framed_end_ = start;
    } else {
        seal(std::span(unwritten_).subspan(start));
        framed_end_.reset();
    }
    log_bytes_ += kRecordHeader + payload.size();
    return Status::ok();
}

Status Journal::sync() {
    Status s = check();
    if (!s.is_ok())
        return s;
    if (durable_ == last_)
        return Status::ok();
    // AppendRec, once per record since the last sync: the batch at the end of the log in one write, not yet durable.
    if (!unwritten_.empty()) {
        if (framed_end_) {
            const auto n = std::uint32_t(unwritten_.size() - *framed_end_ - kRecordHeader + kTrailer);
            const Trailer t = trailer(n, last_);
            unwritten_.insert(unwritten_.end(), t.begin(), t.end());
            seal(std::span(unwritten_).subspan(*framed_end_));
            log_bytes_ += kTrailer;
            framed_end_.reset();
        }
        if (!(s = log_->append(unwritten_)).is_ok()) {
            return fail_unsynced(s);
        }
        unwritten_.clear();
    }
    // SyncFile("log"): every record appended so far is durable.
    if (fault_ != Fault::NoSync && !(s = log_->sync()).is_ok()) {
        return fail_unsynced(s);
    }
    durable_ = last_;
    durable_bytes_ = log_bytes_;
    return Status::ok();
}

// SyncFail, then TruncAfterFail: a batch whose write or flush failed is cut off the log, back to its durable length,
// before the journal refuses. A failed flush may leave its bytes readable in the page cache that never reach the disk
// (Linux marks them clean): a process started next would read them as records and build on them. The cut is tried
// once; if it fails too, the message says so, and only a restart of the machine keeps the batch from the next process
// (Journal.tla TruncFail; witness JCutFails).
Status Journal::fail_unsynced(Status s) {
    failed_ = true;
    if (fault_ == Fault::NoFailCut)
        return s;
    if (Status t = fs_.truncate(path("log"), durable_bytes_); !t.is_ok())
        return Status::failed(s.message() + "; cutting the log back to its last durable byte failed too (" +
                              t.message() + "), so restart the server only once the disk works");
    return s;
}

Status Journal::compact(std::span<const std::uint8_t> snapshot) {
    // Before anything changes on disk: a snapshot whose length its header cannot hold is never written (Journal.tla
    // AppendSnap, SnapCap; witness JSnapTooLong).
    if (Status c = check(); !c.is_ok())
        return c;
    if (snapshot.size() > max_payload_)
        return Status::refused("journal " + dir_ + ": a snapshot of " + std::to_string(snapshot.size()) +
                               " bytes is past the " + std::to_string(max_payload_) + " its length holds, so the "
                               "log is not compacted; the snapshot and the log stay as they are, and the log grows");
    Status s = sync();
    if (!s.is_ok())
        return s;
    Bytes b = snapshot_bytes(last_, snapshot);
    // CreateSnapTmp, AppendSnap, SyncFile("snapshot.tmp"), RenameSnap, SyncDir: the snapshot, durably named.
    if (!(s = fs_.create(path("snapshot.tmp"))).is_ok() || !(s = fs_.append(path("snapshot.tmp"), b)).is_ok() ||
        !(s = fs_.sync(path("snapshot.tmp"))).is_ok() ||
        !(s = fs_.rename(path("snapshot.tmp"), path("snapshot"))).is_ok() || !(s = fs_.sync_dir(dir_)).is_ok())
        return fail(s);
    // CreateLogNew, RenameLog, SyncDir: the log starts again, empty.
    if (!(s = fs_.create(path("log.new"))).is_ok() || !(s = fs_.rename(path("log.new"), path("log"))).is_ok() ||
        !(s = fs_.sync_dir(dir_)).is_ok())
        return fail(s);
    // The open log is the old one, no longer named: open the new one.
    if (!(s = fs_.open_append(path("log"), log_)).is_ok()) {
        return fail(s);
    }
    log_bytes_ = 0;
    durable_bytes_ = 0;
    return Status::ok();
}

} // namespace nexus::store
