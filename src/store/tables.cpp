// The server's tables (tables.h): models/store/Tables.tla, action for action; the comments name them.

#include "store/tables.h"

#include <algorithm>
#include <charconv>
#include <set>

namespace nexus::store {

namespace {

bool plain_name(const std::string& name) {
    if (name.empty() || name.size() > 200) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
               c == '.';
    });
}

Bytes entry_bytes(std::uint64_t seq, std::span<const std::uint8_t> payload) {
    Bytes out(Journal::kRecordHeader + payload.size());
    put_u32(out.data(), std::uint32_t(payload.size()));
    put_u64(out.data() + 8, seq);
    std::copy(payload.begin(), payload.end(), out.begin() + Journal::kRecordHeader);
    std::uint32_t crc = crc32c(std::span<const std::uint8_t>(out.data(), 4));
    crc = crc32c(std::span<const std::uint8_t>(out.data() + 8, out.size() - 8), crc);
    put_u32(out.data() + 4, crc);
    return out;
}

Bytes text_bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }

Bytes document_frame(const TableChange& d) {
    Writer w;
    w.str(d.table);
    w.str(d.key);
    w.str(d.value);
    return w.out();
}

} // namespace

std::string log_segment_name(std::uint64_t first, std::uint64_t last) {
    return std::string(kLogSegmentPrefix) + std::to_string(first) + "-" + std::to_string(last);
}

bool parse_log_segment_name(const std::string& name, std::uint64_t& first, std::uint64_t& last) {
    const std::string prefix = kLogSegmentPrefix;
    if (name.rfind(prefix, 0) != 0) return false;
    const std::string rest = name.substr(prefix.size());
    const auto dash = rest.find('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= rest.size()) return false;
    const char* b = rest.data();
    auto r1 = std::from_chars(b, b + dash, first);
    auto r2 = std::from_chars(b + dash + 1, b + rest.size(), last);
    return r1.ec == std::errc() && r1.ptr == b + dash && r2.ec == std::errc() && r2.ptr == b + rest.size() &&
           first >= 1 && first <= last;
}

Bytes Tables::segment_bytes(const std::vector<std::pair<std::uint64_t, Bytes>>& entries) {
    Bytes out;
    for (const auto& [seq, payload] : entries) {
        Bytes e = entry_bytes(seq, payload);
        out.insert(out.end(), e.begin(), e.end());
    }
    return out;
}

Status Tables::read_segment(const Bytes& b, const std::string& what,
                            const std::function<bool(std::uint64_t, std::span<const std::uint8_t>)>& visit) {
    std::size_t at = 0;
    while (at < b.size()) {
        if (b.size() - at < Journal::kRecordHeader)
            return Status::failed(what + " ends inside an entry's header at byte " + std::to_string(at) +
                                  " (segments are written whole and synced, so this is a disk fault); restore the "
                                  "store directory from a backup");
        const std::uint8_t* p = b.data() + at;
        const std::uint32_t n = get_u32(p);
        if (n > b.size() - at - Journal::kRecordHeader)
            return Status::failed(what + ": the entry at byte " + std::to_string(at) +
                                  " runs past the end of the file (a disk fault); restore the store directory from a "
                                  "backup");
        std::uint32_t crc = crc32c(std::span<const std::uint8_t>(p, 4));
        crc = crc32c(std::span<const std::uint8_t>(p + 8, 8 + std::size_t(n)), crc);
        if (crc != get_u32(p + 4))
            return Status::failed(what + ": the entry at byte " + std::to_string(at) +
                                  " fails its checksum (a disk fault); restore the store directory from a backup");
        if (!visit(get_u64(p + 8), std::span<const std::uint8_t>(p + Journal::kRecordHeader, n)))
            return Status::ok();
        at += Journal::kRecordHeader + n;
    }
    return Status::ok();
}

Tables::Tables(Fs& fs, std::string dir, const TablesOptions& options)
    : fs_(fs), dir_(std::move(dir)), options_(options), journal_(fs_, dir_, Journal::Fault::None, nullptr, kTablesPrefix) {}

Status Tables::open(Fs& fs, const std::string& dir, const TablesOptions& options, std::unique_ptr<Tables>& out,
                    TablesReport* report) {
    std::unique_ptr<Tables> t(new Tables(fs, dir, options));
    TablesReport rep;
    std::vector<std::string> names;
    Status s = fs.list(dir, names);
    if (!s.is_ok()) return s;
    std::sort(names.begin(), names.end());
    // Open, first: a segment written a piece at a time that did not finish goes (SegmentWriter).
    for (const std::string& n : names) {
        if (n.rfind("tables-tmp.", 0) == 0 && !(s = fs.remove(dir + "/" + n)).is_ok()) return s;
    }
    rep.fresh = std::none_of(names.begin(), names.end(), [](const std::string& n) {
        return n.rfind(kTablesPrefix, 0) == 0 || n.rfind(kLogSegmentPrefix, 0) == 0 || n.rfind(kArchivePrefix, 0) == 0;
    });
    // Open: the segments by name (their ranges), the archives by name.
    for (const std::string& n : names) {
        std::uint64_t first = 0, last = 0;
        if (parse_log_segment_name(n, first, last)) {
            t->segments_.emplace_back(first, last);
        } else if (n.rfind(kArchivePrefix, 0) == 0) {
            t->archives_.push_back(n.substr(std::string(kArchivePrefix).size()));
        }
    }
    std::sort(t->segments_.begin(), t->segments_.end());
    for (std::size_t i = 1; i < t->segments_.size(); ++i) {
        if (t->segments_[i].first <= t->segments_[i - 1].second)
            return Status::failed("tables in " + dir + ": log segments " + log_segment_name(t->segments_[i - 1].first,
                                  t->segments_[i - 1].second) + " and " + log_segment_name(t->segments_[i].first,
                                  t->segments_[i].second) + " overlap, which no build writes; restore the store "
                                  "directory from a backup");
    }
    t->segment_last_ = t->segments_.empty() ? 0 : t->segments_.back().second;
    t->log_last_ = t->segment_last_;
    rep.segments = t->segments_.size();
    rep.archives = t->archives_.size();

    Journal::Recovery rec;
    s = t->journal_.open(rec);
    if (!s.is_ok()) return s;
    if (!rec.snapshot.empty()) {
        if (!(s = t->replay_snapshot(rec.snapshot)).is_ok()) return s;
        t->snapshot_bytes_ = rec.snapshot.size();
    }
    for (const Bytes& r : rec.records) {
        if (!(s = t->replay(r)).is_ok()) return s;
        ++rep.records;
    }
    if (report) *report = rep;
    out = std::move(t);
    return Status::ok();
}

std::string Tables::refusal(const TablesStep& step) const {
    if (step.op.empty()) return "a step names its operation (an id); this one names none";
    if (options_.fault != TablesOptions::Fault::ApplyTwice && ops_.count(step.op))
        return "operation " + step.op + " was applied already; its receipt is kept (receipt)";
    std::set<std::pair<std::string, std::string>> seen;
    for (const TableChange& c : step.changes) {
        if (c.table.empty() || c.key.empty()) return "a change names an empty table or key";
        if (!seen.insert({c.table, c.key}).second)
            return "the step changes " + c.table + "/" + c.key + " twice; one change per document in a step";
        if (c.kind == TableChange::Kind::Drop && get(c.table, c.key) == nullptr)
            return "the step drops " + c.table + "/" + c.key + ", which is not there";
        if (c.kind != TableChange::Kind::Put && c.kind != TableChange::Kind::Drop) return "a change of unknown kind";
    }
    std::uint64_t last = log_last_;
    for (const LogEntry& e : step.log) {
        if (e.seq <= last)
            return "log entry " + std::to_string(e.seq) + " is not above the log's last, " + std::to_string(last);
        last = e.seq;
    }
    return {};
}

void Tables::apply(const TablesStep& step) {
    if (step.forget_ops) ops_.clear();
    ops_[step.op] = step.receipt;
    for (const TableChange& c : step.changes) {
        if (c.kind == TableChange::Kind::Put) {
            tables_[c.table][c.key] = c.value;
        } else {
            auto t = tables_.find(c.table);
            t->second.erase(c.key);
            if (t->second.empty()) tables_.erase(t);
        }
    }
    for (const LogEntry& e : step.log) {
        // Open keeps only entries past the last segment's end: those up to it are in the segment already.
        if (e.seq > segment_last_ || options_.fault == TablesOptions::Fault::KeepOverlap) pending_.push_back(e);
        log_last_ = std::max(log_last_, e.seq);
    }
}

Status Tables::commit(const TablesStep& step) {
    if (failed_)
        return Status::failed("tables in " + dir_ + ": an earlier write failed, so what is on disk is unknown; "
                              "restart the server to reopen the store");
    std::string why = refusal(step);
    if (!why.empty()) return Status::refused(why);
    Writer frame;
    frame.str(step.op);
    frame.str(step.receipt);
    frame.u8(step.forget_ops ? 1 : 0);
    frame.u32(std::uint32_t(step.changes.size()));
    for (const TableChange& c : step.changes) {
        Writer f;
        f.u8(std::uint8_t(c.kind));
        f.str(c.table);
        f.str(c.key);
        f.str(c.value);
        frame.bytes(f.out());
    }
    frame.u32(std::uint32_t(step.log.size()));
    for (const LogEntry& e : step.log) {
        Writer f;
        f.u64(e.seq);
        f.str(e.text);
        frame.bytes(f.out());
    }
    Writer rec;
    rec.u8(kTablesFormat);
    rec.u8(kTablesReader);
    rec.bytes(frame.out());
    // Commit: the step's record appended and, outside a batch, synced; only then is the step applied here.
    Status s = journal_.append(rec.out());
    if (s.is_ok() && !batching_) s = journal_.sync();
    if (!s.is_ok()) {
        failed_ = true;
        return s;
    }
    apply(step);
    if (!batching_) return maybe_compact();
    return Status::ok();
}

Status Tables::flush() {
    batching_ = false;
    Status s = journal_.sync();
    if (!s.is_ok()) {
        failed_ = true;
        return s;
    }
    return maybe_compact();
}

Status Tables::maybe_compact() {
    if (journal_.log_bytes() <= std::max<std::uint64_t>(options_.compact_bytes, snapshot_bytes_)) return Status::ok();
    return compact();
}

Status Tables::write_log_segment() {
    if (pending_.empty()) return Status::ok();
    std::vector<std::pair<std::uint64_t, Bytes>> entries;
    for (const LogEntry& e : pending_) entries.emplace_back(e.seq, text_bytes(e.text));
    const std::uint64_t first = pending_.front().seq, last = pending_.back().seq;
    // WriteSegment: the entries whole and durable under a temporary name, then named, and the name made durable,
    // before any snapshot can drop their records. A segment is never seen part-written: a name stands for its whole.
    Status s = write_whole(log_segment_name(first, last), segment_bytes(entries));
    if (!s.is_ok()) {
        failed_ = true;
        return s;
    }
    segments_.emplace_back(first, last);
    segment_last_ = last;
    pending_.clear();
    return Status::ok();
}

Status Tables::write_whole(const std::string& name, std::span<const std::uint8_t> bytes) {
    if (options_.fault == TablesOptions::Fault::NamedFirst) {
        Status s = fs_.write_new(dir_ + "/" + name, bytes);
        return s.is_ok() ? fs_.sync_dir(dir_) : s;
    }
    const std::string tmp = dir_ + "/tables-tmp." + name;
    Status s = fs_.write_new(tmp, bytes);
    if (s.is_ok()) s = fs_.rename(tmp, dir_ + "/" + name);
    if (s.is_ok()) s = fs_.sync_dir(dir_);
    return s;
}

Status Tables::compact() {
    Status s;
    const bool first_snapshot = options_.fault == TablesOptions::Fault::SnapshotFirst;
    if (!first_snapshot && !(s = journal_.sync()).is_ok()) {
        failed_ = true;
        return s;
    }
    if (!first_snapshot && !(s = write_log_segment()).is_ok()) return s;
    // Snapshot: the state, then the log of records starts again (Journal::compact).
    Bytes snap = encode_snapshot();
    if (!(s = journal_.compact(snap)).is_ok()) {
        failed_ = true;
        return s;
    }
    snapshot_bytes_ = snap.size();
    if (first_snapshot && !(s = write_log_segment()).is_ok()) return s;
    return Status::ok();
}

Bytes Tables::encode_snapshot() const {
    Writer frame;
    frame.u64(log_last_);
    frame.u32(std::uint32_t(tables_.size()));
    for (const auto& [name, docs] : tables_) {
        frame.str(name);
        frame.u32(std::uint32_t(docs.size()));
        for (const auto& [key, value] : docs) {
            frame.str(key);
            frame.str(value);
        }
    }
    frame.u32(std::uint32_t(ops_.size()));
    for (const auto& [op, receipt] : ops_) {
        frame.str(op);
        frame.str(receipt);
    }
    Writer w;
    w.u8(kTablesFormat);
    w.u8(kTablesReader);
    w.bytes(frame.out());
    return w.out();
}

Status Tables::replay_snapshot(std::span<const std::uint8_t> snap) {
    Reader r(snap);
    r.u8();
    const std::uint8_t reader = r.u8();
    if (r.ok() && reader > kTablesReader)
        return Status::failed("tables in " + dir_ + ": the snapshot needs a reader of format " +
                              std::to_string(reader) + ", newer than this build's " + std::to_string(kTablesReader) +
                              "; run a build that knows it");
    const Bytes frame = r.bytes();
    Reader f(frame);
    const std::uint64_t last = f.u64();
    std::uint32_t nt = f.u32();
    for (std::uint32_t i = 0; i < nt && f.ok(); ++i) {
        std::string name = f.str();
        std::uint32_t nd = f.u32();
        Table& t = tables_[name];
        for (std::uint32_t j = 0; j < nd && f.ok(); ++j) {
            std::string key = f.str();
            t[key] = f.str();
        }
    }
    std::uint32_t no = f.u32();
    for (std::uint32_t i = 0; i < no && f.ok(); ++i) {
        std::string op = f.str();
        ops_[op] = f.str();
    }
    if (!r.ok() || !f.ok())
        return Status::failed("tables in " + dir_ + ": the snapshot is cut short; restore the store directory from a "
                              "backup");
    log_last_ = std::max(log_last_, last);
    // Entries the snapshot stands for that no segment holds are lost: the segment is durable before the snapshot is
    // written (WriteSegment before Snapshot), so this is a disk fault.
    if (last > segment_last_)
        return Status::failed("tables in " + dir_ + ": the snapshot stands for log entries to " + std::to_string(last) +
                              " but the log segments end at " + std::to_string(segment_last_) +
                              "; restore the store directory from a backup");
    return Status::ok();
}

Status Tables::replay(std::span<const std::uint8_t> rec) {
    Reader r(rec);
    r.u8();
    const std::uint8_t reader = r.u8();
    if (r.ok() && reader > kTablesReader)
        return Status::failed("tables in " + dir_ + ": a record needs a reader of format " + std::to_string(reader) +
                              ", newer than this build's " + std::to_string(kTablesReader) + "; run a build that "
                              "knows it");
    const Bytes frame = r.bytes();
    Reader f(frame);
    TablesStep step;
    step.op = f.str();
    step.receipt = f.str();
    step.forget_ops = f.u8() == 1;
    std::uint32_t nc = f.u32();
    for (std::uint32_t i = 0; i < nc && f.ok(); ++i) {
        const Bytes cf = f.bytes();
        Reader c(cf);
        TableChange ch;
        ch.kind = TableChange::Kind(c.u8());
        ch.table = c.str();
        ch.key = c.str();
        ch.value = c.str();
        if (!c.ok()) return Status::failed("tables in " + dir_ + ": a change is cut short in a whole record");
        if (ch.kind == TableChange::Kind::Put || ch.kind == TableChange::Kind::Drop) step.changes.push_back(ch);
    }
    std::uint32_t nl = f.u32();
    for (std::uint32_t i = 0; i < nl && f.ok(); ++i) {
        const Bytes lf = f.bytes();
        Reader l(lf);
        LogEntry e;
        e.seq = l.u64();
        e.text = l.str();
        if (!l.ok()) return Status::failed("tables in " + dir_ + ": a log entry is cut short in a whole record");
        step.log.push_back(e);
    }
    if (!r.ok() || !f.ok()) return Status::failed("tables in " + dir_ + ": a whole record is cut short");
    // Replay: the record was refused nothing when it was committed, so it is applied as it is.
    for (const TableChange& c : step.changes) {
        if (c.kind == TableChange::Kind::Drop && get(c.table, c.key) == nullptr)
            return Status::failed("tables in " + dir_ + ": a record drops " + c.table + "/" + c.key +
                                  ", which is not there; restore the store directory from a backup");
    }
    apply(step);
    return Status::ok();
}

const Table* Tables::table(const std::string& name) const {
    auto it = tables_.find(name);
    return it == tables_.end() ? nullptr : &it->second;
}

const std::string* Tables::get(const std::string& table, const std::string& key) const {
    const Table* t = this->table(table);
    if (!t) return nullptr;
    auto it = t->find(key);
    return it == t->end() ? nullptr : &it->second;
}

const std::string* Tables::receipt(const std::string& op) const {
    auto it = ops_.find(op);
    return it == ops_.end() ? nullptr : &it->second;
}

Status Tables::read_log(std::uint64_t from, const std::function<bool(const LogEntry&)>& visit) const {
    bool stop = false;
    for (const auto& [first, last] : segments_) {
        if (last < from) continue;
        Bytes b;
        const std::string name = log_segment_name(first, last);
        Status s = fs_.read_all(dir_ + "/" + name, b);
        if (!s.is_ok()) return s;
        s = read_segment(b, "log segment " + name, [&](std::uint64_t seq, std::span<const std::uint8_t> p) {
            if (seq < from) return true;
            LogEntry e{seq, std::string(p.begin(), p.end())};
            if (!visit(e)) {
                stop = true;
                return false;
            }
            return true;
        });
        if (!s.is_ok() || stop) return s;
    }
    for (const LogEntry& e : pending_) {
        if (e.seq >= from && !visit(e)) return Status::ok();
    }
    return Status::ok();
}

Status Tables::write_archive(const std::string& name, const std::vector<TableChange>& documents) {
    if (!plain_name(name)) return Status::refused("an archive's name is letters, digits, '-', '_' and '.'; " + name);
    if (std::find(archives_.begin(), archives_.end(), name) != archives_.end())
        return Status::refused("archive " + name + " is written already; archives are written once");
    std::vector<std::pair<std::uint64_t, Bytes>> entries;
    std::uint64_t seq = 0;
    for (const TableChange& d : documents) entries.emplace_back(++seq, document_frame(d));
    Status s = write_whole(kArchivePrefix + name, segment_bytes(entries));
    if (!s.is_ok()) return s;
    archives_.push_back(name);
    std::sort(archives_.begin(), archives_.end());
    return Status::ok();
}

Status Tables::read_archive(const std::string& name, const std::function<bool(const TableChange&)>& visit) const {
    if (std::find(archives_.begin(), archives_.end(), name) == archives_.end())
        return Status::not_found("no archive named " + name + " (the archives: tables-archive.* in the store)");
    Bytes b;
    Status s = fs_.read_all(dir_ + "/" + kArchivePrefix + name, b);
    if (!s.is_ok()) return s;
    bool bad = false;
    s = read_segment(b, "archive " + name, [&](std::uint64_t, std::span<const std::uint8_t> p) {
        Reader r(p);
        TableChange d;
        d.table = r.str();
        d.key = r.str();
        d.value = r.str();
        if (!r.ok()) {
            bad = true;
            return false;
        }
        return visit(d);
    });
    if (s.is_ok() && bad) return Status::failed("archive " + name + ": a document is cut short (a disk fault)");
    return s;
}

std::vector<std::string> Tables::archives() const { return archives_; }

Status Tables::SegmentWriter::put(std::uint64_t seq, std::span<const std::uint8_t> payload) {
    if (failed_ || fs_ == nullptr) return Status::failed("segment " + name_ + ": not open, or an earlier write failed");
    Bytes e = entry_bytes(seq, payload);
    buffer_.insert(buffer_.end(), e.begin(), e.end());
    if (count_ == 0) first_ = seq;
    last_ = seq;
    ++count_;
    return buffer_.size() >= (8u << 20) ? spill() : Status::ok();
}

Status Tables::SegmentWriter::spill() {
    if (buffer_.empty()) return Status::ok();
    Status s = fs_->append(tmp_, buffer_);
    buffer_.clear();
    if (!s.is_ok()) failed_ = true;
    return s;
}

Status Tables::SegmentWriter::add_document(const TableChange& d) {
    if (log_) return Status::refused("segment " + name_ + " is a log segment; it takes log entries");
    if (d.table.empty() || d.key.empty()) return Status::refused("an archived document names an empty table or key");
    return put(count_ + 1, document_frame(d));
}

Status Tables::SegmentWriter::add_entry(const LogEntry& e) {
    if (!log_) return Status::refused("segment " + name_ + " is an archive; it takes documents");
    if (e.seq <= (count_ == 0 ? floor_ : last_))
        return Status::refused("log entry " + std::to_string(e.seq) + " is not above the last, " +
                               std::to_string(count_ == 0 ? floor_ : last_));
    return put(e.seq, text_bytes(e.text));
}

Status Tables::begin_archive(const std::string& name, SegmentWriter& out) {
    if (!plain_name(name)) return Status::refused("an archive's name is letters, digits, '-', '_' and '.'; " + name);
    if (std::find(archives_.begin(), archives_.end(), name) != archives_.end())
        return Status::refused("archive " + name + " is written already; archives are written once");
    out = SegmentWriter{};
    out.fs_ = &fs_;
    out.name_ = name;
    out.tmp_ = dir_ + "/tables-tmp." + name;
    return fs_.create(out.tmp_);
}

Status Tables::begin_log_segment(SegmentWriter& out) {
    if (!pending_.empty())
        return Status::refused("log entries wait for a segment of their own; a log segment is written only right "
                               "after open or a compaction, when none do");
    out = SegmentWriter{};
    out.fs_ = &fs_;
    out.log_ = true;
    out.floor_ = log_last_;
    out.name_ = "log";
    out.tmp_ = dir_ + "/tables-tmp.log";
    return fs_.create(out.tmp_);
}

Status Tables::finish(SegmentWriter& w) {
    Status s = w.spill();
    if (!s.is_ok()) return s;
    std::string final_name;
    if (w.log_) {
        if (w.count_ == 0) {
            (void)fs_.remove(w.tmp_);
            return Status::ok();
        }
        if (!pending_.empty() || w.floor_ != log_last_)
            return Status::refused("the log moved while its segment was written; write it again");
        final_name = log_segment_name(w.first_, w.last_);
    } else {
        final_name = kArchivePrefix + w.name_;
    }
    // Synced under the temporary name, then named, then the name made durable: whole or not at all.
    if (!(s = fs_.sync(w.tmp_)).is_ok() || !(s = fs_.rename(w.tmp_, dir_ + "/" + final_name)).is_ok() ||
        !(s = fs_.sync_dir(dir_)).is_ok())
        return s;
    if (w.log_) {
        segments_.emplace_back(w.first_, w.last_);
        segment_last_ = w.last_;
        log_last_ = w.last_;
    } else {
        archives_.push_back(w.name_);
        std::sort(archives_.begin(), archives_.end());
    }
    w.fs_ = nullptr;
    return Status::ok();
}

} // namespace nexus::store
