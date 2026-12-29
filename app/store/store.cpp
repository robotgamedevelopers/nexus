#include "store.h"
#include "snapshot_stream.h"

#include <algorithm>
#include <cstdio>
#include <limits>

namespace nexus::app::store {

namespace {

// A single kind may have many live and historical versions. Its reader floor
// must not depend on key order. Preserve the strictest requirement across puts
// and reconstruct it for snapshots from writers which only recorded the last put.
void include_version(SchemaVersion& kind, const SchemaVersion& record) {
    // Keep malformed metadata visible to SchemaManifest::check_readable.
    if (kind.min_reader_major == 0 || kind.min_reader_major > kind.major) return;
    if (record.min_reader_major == 0 || record.min_reader_major > record.major) {
        kind = record;
        return;
    }
    const auto floor = std::max(kind.min_reader_major, record.min_reader_major);
    if (record.major > kind.major || (record.major == kind.major && record.minor > kind.minor)) {
        kind = record;
    }
    kind.min_reader_major = floor;
}

// A snapshot's counts: 32 bits in SNA2, 64 in SNA3 (journal.h).
template <class W>
void put_count(W& w, std::size_t n, bool wide) {
    if (wide) {
        w.u64(static_cast<std::uint64_t>(n));
    } else {
        w.u32(static_cast<std::uint32_t>(n));
    }
}

template <class R>
std::uint64_t get_count(R& r, bool wide) {
    return wide ? r.u64() : static_cast<std::uint64_t>(r.u32());
}

Status validate_name(const char* what, const std::string& s, std::size_t max_bytes) {
    if (s.empty()) {
        return Status::refused(std::string(what) + " must not be empty");
    }
    if (s.size() > max_bytes) {
        return Status::refused(std::string(what) + " exceeds maximum length (" + std::to_string(max_bytes) + ")");
    }
    if (s.find('\0') != std::string::npos) {
        return Status::refused(std::string(what) + " must not contain NUL bytes");
    }
    return Status::ok();
}

} // namespace

bool WatchFilter::matches(const WatchEvent& e) const {
    if (!kind.empty() && e.kind != kind) {
        return false;
    }
    if (!key_prefix.empty() && e.key.compare(0, key_prefix.size(), key_prefix) != 0) {
        return false;
    }
    return true;
}

std::optional<Record> Transaction::get(std::string_view kind, std::string_view key) const {
    if (finished_) {
        return std::nullopt;
    }
    auto sit = staged_.find(RecordKeyView{kind, key});
    if (sit != staged_.end()) {
        if (sit->second.op == HistoryOp::Erase) {
            return std::nullopt;
        }
        return Record{std::string(kind), std::string(key), store_.seq() + 1, sit->second.schema, sit->second.value};
    }
    return store_.get(kind, key);
}

bool Transaction::get_into(std::string_view kind, std::string_view key, Record& out) const {
    if (finished_) {
        return false;
    }
    auto sit = staged_.find(RecordKeyView{kind, key});
    if (sit != staged_.end()) {
        if (sit->second.op == HistoryOp::Erase) {
            return false;
        }
        out.kind.assign(kind.data(), kind.size());
        out.key.assign(key.data(), key.size());
        out.version = store_.seq() + 1;
        out.schema = sit->second.schema;
        out.value.assign(sit->second.value.begin(), sit->second.value.end());
        return true;
    }
    return store_.get_into(kind, key, out);
}

bool Transaction::try_get_bytes(std::string_view kind, std::string_view key, Bytes& out_value,
                                std::uint64_t* out_version) const {
    if (finished_) {
        return false;
    }
    auto sit = staged_.find(RecordKeyView{kind, key});
    if (sit != staged_.end()) {
        if (sit->second.op == HistoryOp::Erase) {
            return false;
        }
        out_value.assign(sit->second.value.begin(), sit->second.value.end());
        if (out_version != nullptr) *out_version = store_.seq() + 1;
        return true;
    }
    return store_.try_get_bytes(kind, key, out_value, out_version);
}

std::vector<Record> Transaction::list(const std::string& kind, const std::string& key_prefix) const {
    std::vector<Record> base = store_.list(kind, key_prefix);
    if (finished_ || staged_.empty()) return base;

    // Both inputs are ordered by (kind, key). Skip unrelated mutations, then
    // overlay the contiguous matching range in one pass without a temporary map.
    auto it = staged_.lower_bound(RecordKeyView{kind, key_prefix});
    const auto matches = [&](const RecordKey& rk) {
        return rk.kind == kind && rk.key.compare(0, key_prefix.size(), key_prefix) == 0;
    };
    if (it == staged_.end() || !matches(it->first)) return base;

    std::vector<Record> out;
    out.reserve(base.size());
    auto committed = base.begin();
    const std::uint64_t next_seq = store_.seq() + 1;
    for (; it != staged_.end() && matches(it->first); ++it) {
        const auto& [rk, st] = *it;
        while (committed != base.end() && committed->key < rk.key) {
            out.push_back(std::move(*committed++));
        }
        if (committed != base.end() && committed->key == rk.key) ++committed;
        if (st.op != HistoryOp::Erase) {
            out.push_back(Record{rk.kind, rk.key, next_seq, st.schema, st.value});
        }
    }
    while (committed != base.end()) out.push_back(std::move(*committed++));
    return out;
}

Status Transaction::expect_version(const std::string& kind, const std::string& key, std::uint64_t expected_version) {
    if (finished_) {
        return Status::refused("transaction is already finished");
    }
    Status vk = validate_name("kind", kind, kMaxKindBytes);
    if (!vk.is_ok()) return vk;
    Status vkey = validate_name("key", key, kMaxKeyBytes);
    if (!vkey.is_ok()) return vkey;
    expectations_.push_back(Expectation{kind, key, expected_version});
    return Status::ok();
}

Status Transaction::put(const std::string& kind, const std::string& key, Bytes value, SchemaVersion schema) {
    if (finished_) {
        return Status::refused("transaction is already finished");
    }
    Status vk = validate_name("kind", kind, kMaxKindBytes);
    if (!vk.is_ok()) return vk;
    Status vkey = validate_name("key", key, kMaxKeyBytes);
    if (!vkey.is_ok()) return vkey;
    if (value.size() > kMaxValueBytes) {
        return Status::refused("value for " + kind + "/" + key + " exceeds kMaxValueBytes");
    }
    {
        std::lock_guard<std::mutex> g(store_.mu_);
        const auto it = store_.disk_kinds_.find(kind);
        Status ws = store_.opts_.manifest.check_writable(kind, schema, it == store_.disk_kinds_.end() ? nullptr : &it->second);
        if (!ws.is_ok()) {
            return ws;
        }
    }
    staged_[RecordKey{kind, key}] = StagedMutation{HistoryOp::Put, schema, std::move(value)};
    return Status::ok();
}

Status Transaction::put_if_version(const std::string& kind, const std::string& key, Bytes value,
                                   std::uint64_t expected_version, SchemaVersion schema) {
    Status ex = expect_version(kind, key, expected_version);
    if (!ex.is_ok()) return ex;
    return put(kind, key, std::move(value), schema);
}

Status Transaction::erase(const std::string& kind, const std::string& key) {
    if (finished_) {
        return Status::refused("transaction is already finished");
    }
    Status vk = validate_name("kind", kind, kMaxKindBytes);
    if (!vk.is_ok()) return vk;
    Status vkey = validate_name("key", key, kMaxKeyBytes);
    if (!vkey.is_ok()) return vkey;
    staged_[RecordKey{kind, key}] = StagedMutation{HistoryOp::Erase, {}, {}};
    return Status::ok();
}

Status Transaction::erase_if_version(const std::string& kind, const std::string& key, std::uint64_t expected_version) {
    Status ex = expect_version(kind, key, expected_version);
    if (!ex.is_ok()) return ex;
    return erase(kind, key);
}

void Transaction::rollback() {
    staged_.clear();
    expectations_.clear();
    finished_ = true;
}

Status Transaction::commit(std::uint64_t* committed_seq) {
    if (finished_) {
        return Status::refused("transaction already committed or rolled back");
    }

    std::uint64_t target_seq = 0;
    std::vector<WatchEvent> watch_events;
    std::vector<Store::Watcher> watchers_copy;
    bool need_compact = false;

    {
        std::lock_guard<std::mutex> g(store_.mu_);
        if (store_.closed_) {
            return Status::refused("store " + store_.dir_ + " is closed");
        }
        if (store_.failed_) {
            return Status::failed("store " + store_.dir_ + ": earlier write/sync failed; reopen store");
        }
        if (store_.opts_.read_only) {
            return Status::refused("store " + store_.dir_ + " is open read-only");
        }
        if (store_.lock_ != nullptr) {
            Status al = store_.lock_->alive();
            if (!al.is_ok()) {
                store_.failed_ = true;
                return al;
            }
        }

        // Verify all optimistic preconditions atomically before touching disk.
        for (const auto& exp : expectations_) {
            const auto it = store_.records_.find(RecordKeyView{exp.kind, exp.key});
            const std::uint64_t actual = (it == store_.records_.end()) ? 0 : it->second.version;
            if (actual != exp.expected_version) {
                return Status::conflict("version conflict on " + exp.kind + "/" + exp.key + ": expected " +
                                        std::to_string(exp.expected_version) + ", actual " + std::to_string(actual));
            }
        }

        if (staged_.empty()) {
            finished_ = true;
            if (committed_seq != nullptr) {
                *committed_seq = store_.seq_;
            }
            return Status::ok();
        }

        // Validate schema rules and encode all operations into ONE framed TXB2 batch payload.
        std::map<std::string, SchemaVersion> staged_kinds = store_.disk_kinds_;
        std::uint16_t batch_min_reader = store_.opts_.manifest.min_reader_major;
        Writer w;
        w.out().swap(store_.batch_writer_scratch_);
        w.out().clear();
        w.u32(static_cast<std::uint32_t>(staged_.size()));
        for (const auto& [rk, st] : staged_) {
            if (st.op == HistoryOp::Put) {
                const auto it = staged_kinds.find(rk.kind);
                Status ws = store_.opts_.manifest.check_writable(rk.kind, st.schema,
                                                                  it == staged_kinds.end() ? nullptr : &it->second);
                if (!ws.is_ok()) {
                    return ws;
                }
                staged_kinds[rk.kind] = st.schema;
                batch_min_reader = std::max(batch_min_reader, st.schema.min_reader_major);
                w.u8(static_cast<std::uint8_t>(HistoryOp::Put));
                w.str(rk.kind);
                w.str(rk.key);
                w.u16(st.schema.major);
                w.u16(st.schema.minor);
                w.u16(st.schema.min_reader_major);
                w.bytes(st.value);
            } else {
                w.u8(static_cast<std::uint8_t>(HistoryOp::Erase));
                w.str(rk.kind);
                w.str(rk.key);
            }
        }

        target_seq = store_.seq_ + 1;

        if (store_.opts_.fault_watch_before_sync && !store_.watchers_.empty()) {
            // Test-only negative fault: emit watches before durability!
            std::vector<WatchEvent> early;
            for (const auto& [rk, st] : staged_) {
                early.push_back(WatchEvent{target_seq, st.op, rk.kind, rk.key,
                                           st.op == HistoryOp::Put ? target_seq : 0, st.schema, st.value});
            }
            watchers_copy = store_.watchers_;
            store_.dispatch_watches(watchers_copy, target_seq, early);
        }

        Status jc = store_.journal_.commit_batch(target_seq, batch_min_reader,
                                                 static_cast<std::uint32_t>(staged_.size()), w.out());
        if (!jc.is_ok()) {
            store_.batch_writer_scratch_ = w.take();
            if (jc.code() == Status::Code::Failed || jc.code() == Status::Code::Uncertain) {
                store_.failed_ = true;
            }
            if (jc.code() == Status::Code::Uncertain) {
                store_.uncertain_ = true;
            }
            return jc;
        }

        // Batch is durable on disk! Apply atomically to in-memory state and bounded history.
        Status ap = store_.apply_batch_bytes(target_seq, w.out(), &watch_events);
        store_.batch_writer_scratch_ = w.take();
        if (!ap.is_ok()) {
            store_.failed_ = true;
            return ap;
        }

        finished_ = true;
        if (committed_seq != nullptr) {
            *committed_seq = target_seq;
        }

        if (!store_.opts_.fault_watch_before_sync) {
            watchers_copy = store_.watchers_;
        } else {
            watchers_copy.clear();
        }
        need_compact = store_.auto_compact_due_unlocked();
    }

    if (!watchers_copy.empty() && !watch_events.empty()) {
        store_.dispatch_watches(std::move(watchers_copy), target_seq, watch_events);
    }

    if (need_compact) {
        // Optional post-commit auto-compaction failure never invalidates an already-durable transaction commit.
        (void)store_.compact_internal(/*automatic=*/true);
    }
    return Status::ok();
}

Store::Store(Fs& fs, std::string dir, OpenOptions opts, std::unique_ptr<FileLock> lock)
    : fs_(fs),
      dir_(std::move(dir)),
      opts_(std::move(opts)),
      lock_(std::move(lock)),
      journal_(fs_, dir_, opts_.journal_fault) {}

Store::~Store() {
    (void)close();
}

Status Store::open(Fs& fs, std::string dir, OpenOptions opts, std::unique_ptr<Store>& out,
                   RecoveryReport* report) {
    out.reset();
    if (dir.empty()) {
        return Status::refused("store directory must not be empty");
    }
    if (opts.create_if_missing && !opts.read_only) {
        Status mk = fs.make_dir(dir);
        if (!mk.is_ok()) {
            return mk;
        }
        // A store that has nothing yet: its directory's own name is on the disk before anybody is told that it is open. The
        // journal syncs the names in it, and a power cut could still lose the directory they are in.
        std::vector<std::string> names;
        const auto cut = dir.find_last_of('/');
        if (cut != std::string::npos && cut != 0 && fs.list(dir, names).is_ok() &&
            std::none_of(names.begin(), names.end(), [](const std::string& n) { return n == "log" || n == "snapshot"; })) {
            Status sd = fs.sync_dir(dir.substr(0, cut));
            if (!sd.is_ok()) {
                return sd;
            }
        }
    }

    // 1. Single-writer OS lock acquired BEFORE reading or writing anything in the store.
    std::unique_ptr<FileLock> lock;
    if (!opts.fault_skip_lock) {
        const LockMode mode = opts.read_only ? LockMode::Shared : LockMode::Exclusive;
        Status ls = opts.adopt_lock_fd >= 0 ? fs.adopt_lock(dir, opts.adopt_lock_fd, lock)
                                            : fs.lock(dir, mode, lock);
        if (!ls.is_ok()) {
            return ls;
        }
    }

    std::unique_ptr<Store> s(new Store(fs, std::move(dir), std::move(opts), std::move(lock)));
    Journal::Recovery rec;
    Status jo = s->journal_.open(s->opts_.manifest.store_major, s->opts_.read_only, rec);
    // What a whole file holds and this build cannot read is the build's to answer for, not the data's.
    const auto by_build = [report](Status why) {
        if (report != nullptr) report->build_cannot_read = true;
        return why;
    };
    if (!jo.is_ok()) {
        return jo.code() == Status::Code::Refused ? by_build(jo) : jo;
    }

    if (rec.snapshot_file != nullptr && rec.snapshot_payload_bytes > 0) {
        // The payload a piece at a time: what is held is one piece and the field being read, not the snapshot.
        ReadFile& file = *rec.snapshot_file;
        std::uint64_t at = rec.snapshot_payload_offset;
        StreamReader r(
            [&file, &at](std::uint8_t* buf, std::size_t cap, std::size_t& got) {
                Status rs = file.read_at(at, buf, cap, got);
                if (rs.is_ok()) at += got;
                return rs;
            },
            rec.snapshot_payload_bytes);
        Status ds = s->read_snapshot_payload(r, rec.snapshot_wide);
        if (!ds.is_ok()) {
            return r.status().is_ok() ? by_build(ds) : r.status();
        }
        if (r.crc() != rec.snapshot_payload_crc) {
            return Journal::damaged_snapshot(s->dir_, "payload CRC mismatch");
        }
    }
    rec.snapshot_file.reset();
    s->seq_ = rec.snapshot_seq;
    Status mr = s->opts_.manifest.check_readable(rec.snapshot_min_reader_major, s->disk_kinds_);
    if (!mr.is_ok()) {
        return by_build(mr);
    }

    for (auto& b : rec.batches) {
        Status ab = s->apply_batch_bytes(b.seq, b.payload, nullptr);
        // Records and history own their values now. Keep the batch count for the report.
        Bytes{}.swap(b.payload);
        if (!ab.is_ok()) {
            return by_build(ab);
        }
        Status kr = s->opts_.manifest.check_readable(b.min_reader_major, s->disk_kinds_);
        if (!kr.is_ok()) {
            return by_build(kr);
        }
    }

    if (rec.restart_seq != 0) {
        s->seq_ = rec.restart_seq;
        s->journal_.restart_at(rec.restart_seq);
        Status past = s->compact();
        if (!past.is_ok()) return past;
    }
    Status protected_log = s->journal_.protect_recovered_log();
    if (!protected_log.is_ok()) return protected_log;

    if (report != nullptr) {
        report->snapshot_seq = rec.snapshot_seq;
        report->recovered_seq = s->seq_;
        report->replayed_batches = rec.batches.size();
        report->truncated_tail_bytes = rec.truncated_tail_bytes;
        report->recovered_from_covered_snapshot = rec.recovered_from_covered_snapshot;
        report->notice = rec.notice;
    }
    if (!rec.notice.empty()) {
        std::fprintf(stderr, "%s\n", rec.notice.c_str());
    }

    out = std::move(s);
    return Status::ok();
}

Status Store::first_snapshot() {
    {
        std::lock_guard<std::mutex> g(mu_);
        if (closed_ || opts_.read_only || seq_ == 0 || journal_.has_snapshot()) return Status::ok();
    }
    return compact();
}

Status Store::notice_told() {
    std::lock_guard<std::mutex> g(mu_);
    return closed_ || opts_.read_only ? Status::ok() : journal_.notice_told();
}

Status Store::close() {
    std::lock_guard<std::mutex> g(mu_);
    if (closed_) {
        return Status::ok();
    }
    closed_ = true;
    watchers_.clear();
    journal_.close();
    lock_.reset();
    return Status::ok();
}

std::unique_ptr<Transaction> Store::begin() {
    return std::unique_ptr<Transaction>(new Transaction(*this));
}

Status Store::transact(const std::function<Status(Transaction&)>& fn, std::uint64_t* committed_seq) {
    auto tx = begin();
    Status s = fn(*tx);
    if (!s.is_ok()) {
        tx->rollback();
        return s;
    }
    return tx->commit(committed_seq);
}

std::optional<Record> Store::get(std::string_view kind, std::string_view key) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = records_.find(RecordKeyView{kind, key});
    if (it == records_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool Store::get_into(std::string_view kind, std::string_view key, Record& out) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = records_.find(RecordKeyView{kind, key});
    if (it == records_.end()) {
        return false;
    }
    out.kind.assign(it->second.kind.data(), it->second.kind.size());
    out.key.assign(it->second.key.data(), it->second.key.size());
    out.version = it->second.version;
    out.schema = it->second.schema;
    out.value.assign(it->second.value.begin(), it->second.value.end());
    return true;
}

bool Store::try_get_bytes(std::string_view kind, std::string_view key, Bytes& out_value,
                          std::uint64_t* out_version) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = records_.find(RecordKeyView{kind, key});
    if (it == records_.end()) {
        return false;
    }
    out_value.assign(it->second.value.begin(), it->second.value.end());
    if (out_version != nullptr) *out_version = it->second.version;
    return true;
}

std::vector<Record> Store::list(const std::string& kind, const std::string& key_prefix) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<Record> out;
    for (auto it = records_.lower_bound(RecordKeyView{kind, key_prefix}); it != records_.end(); ++it) {
        if (it->first.kind != kind) break;
        if (!key_prefix.empty() && it->first.key.compare(0, key_prefix.size(), key_prefix) != 0) break;
        out.push_back(it->second);
    }
    return out;
}

std::vector<std::string> Store::keys(const std::string& kind) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<std::string> out;
    for (auto it = records_.lower_bound(RecordKeyView{kind, {}}); it != records_.end() && it->first.kind == kind; ++it) {
        out.push_back(it->first.key);
    }
    return out;
}

std::vector<HistoryEntry> Store::history(const std::string& kind, const std::string& key,
                                         std::uint64_t after_tx_seq, std::size_t limit) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<HistoryEntry> out;
    if (limit == 0) return out;
    for (const auto& h : history_) {
        if (out.size() >= limit && h.tx_seq != out.back().tx_seq) break;
        if (h.tx_seq <= after_tx_seq) continue;
        if (!kind.empty() && h.kind != kind) continue;
        if (!key.empty() && h.key != key) continue;
        out.push_back(h);
    }
    return out;
}

Status Store::get_at(const std::string& kind, const std::string& key, std::uint64_t at_tx_seq,
                     std::optional<Record>& out) const {
    std::lock_guard<std::mutex> g(mu_);
    out.reset();
    if (at_tx_seq > seq_) {
        return Status::refused("requested sequence " + std::to_string(at_tx_seq) +
                               " is ahead of committed seq " + std::to_string(seq_));
    }
    if (at_tx_seq < history_floor_seq_) {
        return Status::not_found("history before seq " + std::to_string(history_floor_seq_) +
                                 " has been trimmed from the bounded history window");
    }
    const auto fit = floor_records_.find(RecordKeyView{kind, key});
    if (fit != floor_records_.end() && fit->second.version <= at_tx_seq) {
        out = fit->second;
    }
    for (const auto& h : history_) {
        if (h.tx_seq > at_tx_seq) break;
        if (h.kind != kind || h.key != key) continue;
        if (h.op == HistoryOp::Erase) {
            out.reset();
        } else {
            out = Record{kind, key, h.record_version, h.schema, h.value};
        }
    }
    return Status::ok();
}

Status Store::poll_watches(std::uint64_t after_tx_seq, std::vector<WatchEvent>& out,
                           const WatchFilter& filter) const {
    std::lock_guard<std::mutex> g(mu_);
    out.clear();
    // A folded transaction can still be read at the floor, but its events are gone.
    // Use the first retained transaction for replay, including after history refills.
    const auto oldest_cursor = history_.empty() ? seq_ : history_.front().tx_seq - 1;
    if (after_tx_seq < oldest_cursor) {
        return Status::not_found("watch history truncated through seq " + std::to_string(oldest_cursor) +
                                 "; resync from get()");
    }
    // Commits append a group of entries with the same tx_seq. Seek past
    // the entire acknowledged group instead of rescanning retained history.
    const auto first = std::upper_bound(history_.begin(), history_.end(), after_tx_seq,
        [](std::uint64_t seq, const HistoryEntry& h) { return seq < h.tx_seq; });
    // Every number has its entries. A next one that is not there was lost with the end of a log (Recovery::restart_seq): what
    // the asker has up to its own number is not what this store has.
    if (first == history_.end() ? after_tx_seq < seq_ : first->tx_seq != after_tx_seq + 1) {
        return Status::not_found("changes after seq " + std::to_string(after_tx_seq) + " are not in this store; resync from get()");
    }
    for (auto it = first; it != history_.end(); ++it) {
        const auto& h = *it;
        WatchEvent e{h.tx_seq, h.op, h.kind, h.key, h.record_version, h.schema, h.value};
        if (filter.matches(e)) {
            out.push_back(std::move(e));
        }
    }
    return Status::ok();
}

WatcherId Store::watch(WatchFilter filter, WatchCallback cb) {
    std::lock_guard<std::mutex> g(mu_);
    const WatcherId id = next_watcher_id_++;
    watchers_.push_back(Watcher{id, std::move(filter), std::move(cb)});
    return id;
}

void Store::unwatch(WatcherId id) {
    std::lock_guard<std::mutex> g(mu_);
    watchers_.erase(
        std::remove_if(watchers_.begin(), watchers_.end(),
                       [id](const Watcher& w) { return w.id == id; }),
        watchers_.end());
}

bool Store::auto_compact_due_unlocked() const {
    const auto bytes = journal_.log_bytes();
    const auto threshold = opts_.auto_compact_threshold(journal_.snapshot_bytes());
    return threshold != 0 && bytes >= threshold && bytes >= refused_at_log_bytes_ &&
           bytes - refused_at_log_bytes_ >= opts_.auto_compact_bytes;
}

Status Store::compact() {
    return compact_internal(/*automatic=*/false);
}

Status Store::compact_internal(bool automatic) {
    std::lock_guard<std::mutex> g(mu_);
    // Another commit or a watcher may have already compacted the log.
    if (automatic && !auto_compact_due_unlocked()) return Status::ok();
    if (closed_) {
        return Status::refused("store " + dir_ + " is closed");
    }
    if (failed_) {
        return Status::failed("store " + dir_ + ": earlier write/sync failed");
    }
    if (opts_.read_only) {
        return Status::refused("store " + dir_ + " is read-only");
    }
    if (lock_ != nullptr) {
        Status al = lock_->alive();
        if (!al.is_ok()) {
            failed_ = true;
            return al;
        }
    }

    std::uint16_t min_reader = opts_.manifest.min_reader_major;
    for (const auto& [k, v] : disk_kinds_) {
        (void)k;
        min_reader = std::max(min_reader, v.min_reader_major);
    }
    // The snapshot is never held whole: a first pass measures its length and CRC (the header carries both), the second
    // hands it to the journal a piece at a time. SNA3, with 64-bit counts, only when SNA2 cannot hold it.
    constexpr std::size_t kNarrow = std::numeric_limits<std::uint32_t>::max();
    bool wide = disk_kinds_.size() > kNarrow || records_.size() > kNarrow || history_.size() > kNarrow ||
                floor_records_.size() > kNarrow;
    std::uint64_t payload_bytes = 0;
    std::uint32_t payload_crc = 0;
    auto measure = [&] {
        StreamWriter probe{PieceSink{}};
        write_snapshot_payload(probe, wide);
        (void)probe.finish();  // no sink: nothing to fail
        payload_bytes = probe.written();
        payload_crc = probe.crc();
    };
    measure();
    if (!wide && payload_bytes > journal_.max_payload()) {
        wide = true;
        measure();
    }
    Status cs = journal_.compact_streamed(seq_, min_reader, payload_bytes, payload_crc, wide, automatic,
                                          [this, wide](const PieceSink& sink) {
                                              StreamWriter w(sink);
                                              write_snapshot_payload(w, wide);
                                              return w.finish();
                                          });
    if (cs.is_ok()) {
        refused_at_log_bytes_ = 0;
    } else if (automatic) {
        // A failed snapshot write can leave the journal healthy. Space those retries too.
        refused_at_log_bytes_ = journal_.log_bytes();
    }
    if (!cs.is_ok() && journal_.failed()) {
        failed_ = true;
    }
    return cs;
}

Status Store::apply_batch_bytes(std::uint64_t batch_seq, ByteSpan payload,
                                std::vector<WatchEvent>* out_events) {
    Reader r(payload);
    const std::uint32_t count = r.u32();
    if (!r.ok() || count == 0 || count > r.remaining()) {
        return Status::failed("journal batch seq " + std::to_string(batch_seq) + " has empty or corrupt op count");
    }
    struct DecodedOp {
        HistoryOp op = HistoryOp::Put;
        std::string kind;
        std::string key;
        SchemaVersion sv;
        Bytes val;
    };
    std::vector<DecodedOp> decoded;
    decoded.reserve(count);

    // Phase 1: Validate every operation and trailing frame bounds before mutating in-memory store state.
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint8_t raw_op = r.u8();
        DecodedOp dop;
        dop.kind = r.str();
        dop.key = r.str();
        if (!r.ok() || dop.kind.empty() || dop.key.empty()) {
            return Status::failed("journal batch seq " + std::to_string(batch_seq) + " op truncated or empty key");
        }
        if (raw_op == static_cast<std::uint8_t>(HistoryOp::Put)) {
            dop.op = HistoryOp::Put;
            dop.sv.major = r.u16();
            dop.sv.minor = r.u16();
            dop.sv.min_reader_major = r.u16();
            dop.val = r.bytes();
            if (!r.ok()) {
                return Status::failed("journal batch seq " + std::to_string(batch_seq) + " put payload truncated");
            }
        } else if (raw_op == static_cast<std::uint8_t>(HistoryOp::Erase)) {
            dop.op = HistoryOp::Erase;
        } else {
            return Status::failed("journal batch seq " + std::to_string(batch_seq) +
                                  " contains unknown op code " + std::to_string(raw_op));
        }
        decoded.push_back(std::move(dop));
    }
    if (!r.done()) {
        return Status::failed("journal batch seq " + std::to_string(batch_seq) + " has trailing unparsed bytes");
    }

    // Phase 2: Commit validated batch atomically in memory.
    for (auto& dop : decoded) {
        if (dop.op == HistoryOp::Put) {
            auto rit = records_.find(RecordKeyView{dop.kind, dop.key});
            if (rit != records_.end()) {
                rit->second.version = batch_seq;
                rit->second.schema = dop.sv;
                rit->second.value = dop.val;
            } else {
                records_.emplace(RecordKey{dop.kind, dop.key},
                                 Record{dop.kind, dop.key, batch_seq, dop.sv, dop.val});
            }
            include_version(disk_kinds_[dop.kind], dop.sv);
            append_history_unlocked(HistoryEntry{next_history_seq_++, batch_seq, HistoryOp::Put, dop.kind, dop.key,
                                            batch_seq, dop.sv, dop.val});
            if (out_events != nullptr) {
                out_events->push_back(WatchEvent{batch_seq, HistoryOp::Put, dop.kind, dop.key,
                                                 batch_seq, dop.sv, std::move(dop.val)});
            }
        } else {
            auto rit = records_.find(RecordKeyView{dop.kind, dop.key});
            if (rit != records_.end()) records_.erase(rit);
            append_history_unlocked(HistoryEntry{next_history_seq_++, batch_seq, HistoryOp::Erase, dop.kind, dop.key,
                                            0, {}, {}});
            if (out_events != nullptr) {
                out_events->push_back(WatchEvent{batch_seq, HistoryOp::Erase, dop.kind, dop.key, 0, {}, {}});
            }
        }
    }
    seq_ = batch_seq;
    trim_history_unlocked();
    return Status::ok();
}

template <class W>
void Store::write_snapshot_payload(W& w, bool wide) const {
    w.u16(opts_.manifest.store_major);
    w.u16(opts_.manifest.min_reader_major);
    w.u64(next_history_seq_);
    w.u64(history_floor_seq_);

    put_count(w, disk_kinds_.size(), wide);
    for (const auto& [kind, sv] : disk_kinds_) {
        w.str(kind);
        w.u16(sv.major);
        w.u16(sv.minor);
        w.u16(sv.min_reader_major);
    }

    put_count(w, records_.size(), wide);
    for (const auto& [rk, rec] : records_) {
        (void)rk;
        w.str(rec.kind);
        w.str(rec.key);
        w.u64(rec.version);
        w.u16(rec.schema.major);
        w.u16(rec.schema.minor);
        w.u16(rec.schema.min_reader_major);
        w.bytes(rec.value);
    }

    put_count(w, history_.size(), wide);
    for (const auto& h : history_) {
        w.u64(h.history_seq);
        w.u64(h.tx_seq);
        w.u8(static_cast<std::uint8_t>(h.op));
        w.str(h.kind);
        w.str(h.key);
        w.u64(h.record_version);
        w.u16(h.schema.major);
        w.u16(h.schema.minor);
        w.u16(h.schema.min_reader_major);
        w.bytes(h.value);
    }

    put_count(w, floor_records_.size(), wide);
    for (const auto& [rk, rec] : floor_records_) {
        (void)rk;
        w.str(rec.kind);
        w.str(rec.key);
        w.u64(rec.version);
        w.u16(rec.schema.major);
        w.u16(rec.schema.minor);
        w.u16(rec.schema.min_reader_major);
        w.bytes(rec.value);
    }
}

template <class R>
Status Store::read_snapshot_payload(R& r, bool wide) {
    (void)r.u16();
    (void)r.u16();
    next_history_seq_ = r.u64();
    history_floor_seq_ = r.u64();

    const std::uint64_t kind_count = get_count(r, wide);
    if (!r.ok() || kind_count > r.remaining()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    for (std::uint64_t i = 0; i < kind_count && r.ok(); ++i) {
        const std::string kind = r.str_at_most(kMaxKindBytes);
        SchemaVersion sv;
        sv.major = r.u16();
        sv.minor = r.u16();
        sv.min_reader_major = r.u16();
        disk_kinds_[kind] = sv;
    }

    const std::uint64_t rec_count = get_count(r, wide);
    if (!r.ok() || rec_count > r.remaining()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    for (std::uint64_t i = 0; i < rec_count && r.ok(); ++i) {
        Record rec;
        rec.kind = r.str_at_most(kMaxKindBytes);
        rec.key = r.str_at_most(kMaxKeyBytes);
        rec.version = r.u64();
        rec.schema.major = r.u16();
        rec.schema.minor = r.u16();
        rec.schema.min_reader_major = r.u16();
        rec.value = r.bytes_at_most(kMaxValueBytes);
        include_version(disk_kinds_[rec.kind], rec.schema);
        records_.emplace(RecordKey{rec.kind, rec.key}, std::move(rec));
    }

    const std::uint64_t hist_count = get_count(r, wide);
    if (!r.ok() || hist_count > r.remaining()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    for (std::uint64_t i = 0; i < hist_count && r.ok(); ++i) {
        HistoryEntry h;
        h.history_seq = r.u64();
        h.tx_seq = r.u64();
        if (!history_.empty() && h.tx_seq < history_.back().tx_seq) {
            return Status::failed("out-of-order snapshot history in " + dir_);
        }
        const std::uint8_t raw_op = r.u8();
        if (!r.ok() || (raw_op != static_cast<std::uint8_t>(HistoryOp::Put) &&
                        raw_op != static_cast<std::uint8_t>(HistoryOp::Erase))) {
            return Status::failed("corrupt snapshot body in " + dir_);
        }
        h.op = static_cast<HistoryOp>(raw_op);
        h.kind = r.str_at_most(kMaxKindBytes);
        h.key = r.str_at_most(kMaxKeyBytes);
        h.record_version = r.u64();
        h.schema.major = r.u16();
        h.schema.minor = r.u16();
        h.schema.min_reader_major = r.u16();
        h.value = r.bytes_at_most(kMaxValueBytes);
        if (h.op == HistoryOp::Put) include_version(disk_kinds_[h.kind], h.schema);
        append_history_unlocked(std::move(h));
    }

    if (!r.ok()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    floor_records_.clear();
    if (!r.done()) {
        const std::uint64_t floor_count = get_count(r, wide);
        if (!r.ok() || floor_count > r.remaining()) {
            return Status::failed("corrupt snapshot body in " + dir_);
        }
        for (std::uint64_t i = 0; i < floor_count && r.ok(); ++i) {
            Record frec;
            frec.kind = r.str_at_most(kMaxKindBytes);
            frec.key = r.str_at_most(kMaxKeyBytes);
            frec.version = r.u64();
            frec.schema.major = r.u16();
            frec.schema.minor = r.u16();
            frec.schema.min_reader_major = r.u16();
            frec.value = r.bytes_at_most(kMaxValueBytes);
            include_version(disk_kinds_[frec.kind], frec.schema);
            floor_records_.emplace(RecordKey{frec.kind, frec.key}, std::move(frec));
        }
        if (!r.ok() || !r.done()) {
            return Status::failed("corrupt snapshot body in " + dir_);
        }
    } else {
        for (const auto& [rk, rec] : records_) {
            bool in_hist = false;
            for (const auto& h : history_) {
                if (h.kind == rec.kind && h.key == rec.key) { in_hist = true; break; }
            }
            if (!in_hist || rec.version < history_floor_seq_) {
                floor_records_[rk] = rec;
            }
        }
    }
    return Status::ok();
}

static std::size_t history_payload_bytes(const HistoryEntry& h) {
    return h.kind.size() + h.key.size() + h.value.size();
}

void Store::append_history_unlocked(HistoryEntry entry) {
    history_.push_back(std::move(entry));
    history_bytes_ += history_payload_bytes(history_.back());
}

void Store::trim_history_unlocked() {
    // Each entry pays for its own removal. Never scan or shift the retained suffix.
    const bool disabled = opts_.max_history_entries == 0 || opts_.max_history_bytes == 0;
    while (!history_.empty() && (disabled || history_.size() > opts_.max_history_entries ||
                                 history_bytes_ > opts_.max_history_bytes)) {
        // Fold the entire transaction even if only its first entry is over budget.
        const auto folded_tx = history_.front().tx_seq;
        do {
            auto& h = history_.front();
            history_bytes_ -= history_payload_bytes(h);
            if (h.op == HistoryOp::Erase) {
                auto fit = floor_records_.find(RecordKeyView{h.kind, h.key});
                if (fit != floor_records_.end()) floor_records_.erase(fit);
            } else {
                floor_records_[RecordKey{h.kind, h.key}] =
                    Record{h.kind, h.key, h.record_version, h.schema, std::move(h.value)};
            }
            history_.pop_front();
        } while (!history_.empty() && history_.front().tx_seq == folded_tx);
        history_floor_seq_ = history_.empty() ? std::min(folded_tx, seq_) : folded_tx + 1;
    }
    if (disabled) history_floor_seq_ = seq_;
}

void Store::dispatch_watches(std::vector<Watcher> watchers_copy, std::uint64_t tx_seq,
                             const std::vector<WatchEvent>& events) {
    for (const auto& w : watchers_copy) {
        WatchBatch batch;
        batch.tx_seq = tx_seq;
        for (const auto& e : events) {
            if (w.filter.matches(e)) {
                batch.events.push_back(e);
            }
        }
        if (!batch.events.empty() && w.cb) {
            w.cb(batch);
        }
    }
}

std::uint64_t Store::seq() const {
    std::lock_guard<std::mutex> g(mu_);
    return seq_;
}

std::uint64_t Store::history_floor_seq() const {
    std::lock_guard<std::mutex> g(mu_);
    return history_floor_seq_;
}

std::uint64_t Store::next_history_seq() const {
    std::lock_guard<std::mutex> g(mu_);
    return next_history_seq_;
}

std::uint64_t Store::log_bytes() const {
    std::lock_guard<std::mutex> g(mu_);
    return journal_.log_bytes();
}

std::map<std::string, SchemaVersion> Store::disk_kinds() const {
    std::lock_guard<std::mutex> g(mu_);
    return disk_kinds_;
}

bool Store::outcome_uncertain() const {
    std::lock_guard<std::mutex> g(mu_);
    return uncertain_;
}

bool Store::failed() const {
    std::lock_guard<std::mutex> g(mu_);
    return failed_ || journal_.failed();
}

int Store::lock_descriptor() const {
    std::lock_guard<std::mutex> g(mu_);
    return lock_ != nullptr ? lock_->descriptor() : -1;
}

void Store::set_max_payload_for_test(std::uint64_t bytes) {
    std::lock_guard<std::mutex> g(mu_);
    journal_.set_max_payload_for_test(bytes);
}

void Store::abandon_lock_for_test() {
    std::lock_guard<std::mutex> g(mu_);
    if (lock_ != nullptr) {
        lock_->abandon_for_test();
        lock_.reset();
    }
}

} // namespace nexus::app::store
