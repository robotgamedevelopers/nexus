#include "store.h"

#include <algorithm>

namespace nexus::app::store {

namespace {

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
    if (finished_) {
        return base;
    }
    std::map<std::string, Record> merged;
    for (auto& r : base) {
        merged.emplace(r.key, std::move(r));
    }
    const std::uint64_t next_seq = store_.seq() + 1;
    for (const auto& [rk, st] : staged_) {
        if (rk.kind != kind) continue;
        if (!key_prefix.empty() && rk.key.compare(0, key_prefix.size(), key_prefix) != 0) continue;
        if (st.op == HistoryOp::Erase) {
            merged.erase(rk.key);
        } else {
            merged[rk.key] = Record{rk.kind, rk.key, next_seq, st.schema, st.value};
        }
    }
    std::vector<Record> out;
    out.reserve(merged.size());
    for (auto& [k, r] : merged) {
        (void)k;
        out.push_back(std::move(r));
    }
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
            if (jc.code() == Status::Code::Failed) {
                store_.failed_ = true;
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

        if (!store_.opts_.fault_watch_before_sync && !store_.watchers_.empty() && !watch_events.empty()) {
            // Queue under mu_ right after seq_ = target_seq so watch batches always drain in
            // strict commit order (state.md M1).
            store_.pending_watch_batches_.push_back(Store::PendingWatchBatch{target_seq, std::move(watch_events)});
        }
        need_compact = store_.opts_.auto_compact_bytes > 0 &&
                       store_.journal_.log_bytes() >= store_.opts_.auto_compact_bytes;
    }

    if (!store_.opts_.fault_watch_before_sync) {
        store_.drain_watch_queue();
    }

    if (need_compact) {
        // Optional post-commit auto-compaction failure never invalidates an already-durable transaction commit.
        (void)store_.compact();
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
    if (!jo.is_ok()) {
        return jo;
    }

    if (!rec.snapshot_payload.empty()) {
        Status ds = s->decode_snapshot(rec.snapshot_payload);
        if (!ds.is_ok()) {
            return ds;
        }
    }
    s->seq_ = rec.snapshot_seq;
    Status mr = s->opts_.manifest.check_readable(rec.snapshot_min_reader_major, s->disk_kinds_);
    if (!mr.is_ok()) {
        return mr;
    }

    for (const auto& b : rec.batches) {
        Status ab = s->apply_batch_bytes(b.seq, b.payload, nullptr);
        if (!ab.is_ok()) {
            return ab;
        }
        Status kr = s->opts_.manifest.check_readable(b.min_reader_major, s->disk_kinds_);
        if (!kr.is_ok()) {
            return kr;
        }
    }

    if (report != nullptr) {
        report->snapshot_seq = rec.snapshot_seq;
        report->recovered_seq = s->seq_;
        report->replayed_batches = rec.batches.size();
        report->truncated_tail_bytes = rec.truncated_tail_bytes;
        report->recovered_from_covered_snapshot = rec.recovered_from_covered_snapshot;
    }

    out = std::move(s);
    return Status::ok();
}

Status Store::close() {
    std::unique_lock<std::mutex> lk(mu_);
    if (closed_) {
        return Status::ok();
    }
    closed_ = true;
    watchers_.clear();
    pending_watch_batches_.clear();
    while (watch_draining_ && watch_drainer_thread_ != std::this_thread::get_id()) {
        watch_cv_.wait(lk);
    }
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

std::vector<HistoryEntry> Store::history(const std::string& kind, const std::string& key,
                                         std::uint64_t after_tx_seq, std::size_t limit) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<HistoryEntry> out;
    for (const auto& h : history_) {
        if (h.tx_seq <= after_tx_seq) continue;
        if (!kind.empty() && h.kind != kind) continue;
        if (!key.empty() && h.key != key) continue;
        out.push_back(h);
        if (out.size() >= limit) break;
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
    const bool truncated =
        (history_floor_seq_ > 0) &&
        (history_.empty() ? (after_tx_seq < seq_) : (after_tx_seq + 1 < history_floor_seq_));
    if (truncated) {
        return Status::not_found("history truncated before seq " + std::to_string(history_floor_seq_) +
                                 "; resync from get()");
    }
    for (const auto& h : history_) {
        if (h.tx_seq <= after_tx_seq) continue;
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
    std::unique_lock<std::mutex> lk(mu_);
    watchers_.erase(
        std::remove_if(watchers_.begin(), watchers_.end(),
                       [id](const Watcher& w) { return w.id == id; }),
        watchers_.end());
    // Wait for any in-flight callback for this watcher on another thread to finish before
    // returning so callers can safely destroy callback-captured state immediately after unwatch()
    // (state.md M1). Re-entrant unwatch() from inside the watcher's own callback returns immediately.
    while (active_callback_watcher_ == id && watch_drainer_thread_ != std::this_thread::get_id()) {
        watch_cv_.wait(lk);
    }
}

Status Store::compact() {
    std::lock_guard<std::mutex> g(mu_);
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

    const Bytes snap = encode_snapshot();
    std::uint16_t min_reader = opts_.manifest.min_reader_major;
    for (const auto& [k, v] : disk_kinds_) {
        (void)k;
        min_reader = std::max(min_reader, v.min_reader_major);
    }
    Status cs = journal_.compact(seq_, min_reader, snap);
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
            disk_kinds_[dop.kind] = dop.sv;
            history_.push_back(HistoryEntry{next_history_seq_++, batch_seq, HistoryOp::Put, dop.kind, dop.key,
                                            batch_seq, dop.sv, dop.val});
            if (out_events != nullptr) {
                out_events->push_back(WatchEvent{batch_seq, HistoryOp::Put, dop.kind, dop.key,
                                                 batch_seq, dop.sv, std::move(dop.val)});
            }
        } else {
            auto rit = records_.find(RecordKeyView{dop.kind, dop.key});
            if (rit != records_.end()) records_.erase(rit);
            history_.push_back(HistoryEntry{next_history_seq_++, batch_seq, HistoryOp::Erase, dop.kind, dop.key,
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

Bytes Store::encode_snapshot() const {
    Writer w;
    w.u16(opts_.manifest.store_major);
    w.u16(opts_.manifest.min_reader_major);
    w.u64(next_history_seq_);
    w.u64(history_floor_seq_);

    w.u32(static_cast<std::uint32_t>(disk_kinds_.size()));
    for (const auto& [kind, sv] : disk_kinds_) {
        w.str(kind);
        w.u16(sv.major);
        w.u16(sv.minor);
        w.u16(sv.min_reader_major);
    }

    w.u32(static_cast<std::uint32_t>(records_.size()));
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

    w.u32(static_cast<std::uint32_t>(history_.size()));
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

    w.u32(static_cast<std::uint32_t>(floor_records_.size()));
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
    return w.take();
}

Status Store::decode_snapshot(ByteSpan payload) {
    Reader r(payload);
    (void)r.u16();
    (void)r.u16();
    next_history_seq_ = r.u64();
    history_floor_seq_ = r.u64();

    const std::uint32_t kind_count = r.u32();
    if (!r.ok() || kind_count > r.remaining()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    for (std::uint32_t i = 0; i < kind_count && r.ok(); ++i) {
        const std::string kind = r.str();
        SchemaVersion sv;
        sv.major = r.u16();
        sv.minor = r.u16();
        sv.min_reader_major = r.u16();
        disk_kinds_[kind] = sv;
    }

    const std::uint32_t rec_count = r.u32();
    if (!r.ok() || rec_count > r.remaining()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    for (std::uint32_t i = 0; i < rec_count && r.ok(); ++i) {
        Record rec;
        rec.kind = r.str();
        rec.key = r.str();
        rec.version = r.u64();
        rec.schema.major = r.u16();
        rec.schema.minor = r.u16();
        rec.schema.min_reader_major = r.u16();
        rec.value = r.bytes();
        records_.emplace(RecordKey{rec.kind, rec.key}, std::move(rec));
    }

    const std::uint32_t hist_count = r.u32();
    if (!r.ok() || hist_count > r.remaining()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    for (std::uint32_t i = 0; i < hist_count && r.ok(); ++i) {
        HistoryEntry h;
        h.history_seq = r.u64();
        h.tx_seq = r.u64();
        const std::uint8_t raw_op = r.u8();
        if (!r.ok() || (raw_op != static_cast<std::uint8_t>(HistoryOp::Put) &&
                        raw_op != static_cast<std::uint8_t>(HistoryOp::Erase))) {
            return Status::failed("corrupt snapshot body in " + dir_);
        }
        h.op = static_cast<HistoryOp>(raw_op);
        h.kind = r.str();
        h.key = r.str();
        h.record_version = r.u64();
        h.schema.major = r.u16();
        h.schema.minor = r.u16();
        h.schema.min_reader_major = r.u16();
        h.value = r.bytes();
        history_.push_back(std::move(h));
    }

    if (!r.ok()) {
        return Status::failed("corrupt snapshot body in " + dir_);
    }
    floor_records_.clear();
    if (!r.done()) {
        const std::uint32_t floor_count = r.u32();
        if (!r.ok() || floor_count > r.remaining()) {
            return Status::failed("corrupt snapshot body in " + dir_);
        }
        for (std::uint32_t i = 0; i < floor_count && r.ok(); ++i) {
            Record frec;
            frec.kind = r.str();
            frec.key = r.str();
            frec.version = r.u64();
            frec.schema.major = r.u16();
            frec.schema.minor = r.u16();
            frec.schema.min_reader_major = r.u16();
            frec.value = r.bytes();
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

void Store::trim_history_unlocked() {
    auto fold_into_floor = [&](const HistoryEntry& h) {
        if (h.op == HistoryOp::Erase) {
            auto fit = floor_records_.find(RecordKeyView{h.kind, h.key});
            if (fit != floor_records_.end()) floor_records_.erase(fit);
        } else {
            floor_records_[RecordKey{h.kind, h.key}] =
                Record{h.kind, h.key, h.record_version, h.schema, h.value};
        }
    };
    if (opts_.max_history_entries == 0 || opts_.max_history_bytes == 0) {
        for (const auto& h : history_) fold_into_floor(h);
        history_floor_seq_ = seq_;
        history_.clear();
        return;
    }
    std::size_t cut = (history_.size() > opts_.max_history_entries)
                          ? (history_.size() - opts_.max_history_entries)
                          : 0;
    auto entry_bytes = [](const HistoryEntry& h) -> std::size_t {
        return h.kind.size() + h.key.size() + h.value.size();
    };
    std::size_t kept_bytes = 0;
    for (std::size_t i = cut; i < history_.size(); ++i) {
        kept_bytes += entry_bytes(history_[i]);
    }
    while (cut < history_.size() && kept_bytes > opts_.max_history_bytes) {
        kept_bytes -= entry_bytes(history_[cut]);
        ++cut;
    }
    if (cut == 0) {
        return;
    }
    // Whole-transaction drop rule: advance `cut` past any remaining mutations from `split_tx` (including records
    // that would individually fit inside the budget) so `floor_records_` and `history_floor_seq_` always align
    // cleanly to whole committed transactions. Clamp `history_floor_seq_` to `<= seq_` so even when every entry
    // is folded into `floor_records_`, `get_at(seq_)` still answers cleanly from `floor_records_`.
    const std::uint64_t split_tx = history_[cut - 1].tx_seq;
    while (cut < history_.size() && history_[cut].tx_seq == split_tx) {
        ++cut;
    }
    for (std::size_t i = 0; i < cut; ++i) fold_into_floor(history_[i]);
    const std::uint64_t folded_tx = history_[cut - 1].tx_seq;
    history_floor_seq_ = (cut < history_.size()) ? (folded_tx + 1) : std::min(folded_tx, seq_);
    history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(cut));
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

void Store::drain_watch_queue() {
    std::unique_lock<std::mutex> lk(mu_);
    if (watch_draining_ && watch_drainer_thread_ == std::this_thread::get_id()) {
        return;
    }
    while (watch_draining_) {
        watch_cv_.wait(lk);
    }
    if (pending_watch_batches_.empty()) {
        return;
    }
    watch_draining_ = true;
    watch_drainer_thread_ = std::this_thread::get_id();
    struct DrainGuard {
        Store* self;
        std::unique_lock<std::mutex>* lock;
        ~DrainGuard() {
            if (!lock->owns_lock()) {
                lock->lock();
            }
            self->active_callback_watcher_ = 0;
            self->watch_draining_ = false;
            self->watch_drainer_thread_ = std::thread::id{};
            self->watch_cv_.notify_all();
        }
    } drain_guard{this, &lk};

    while (!pending_watch_batches_.empty()) {
        PendingWatchBatch pending = std::move(pending_watch_batches_.front());
        pending_watch_batches_.pop_front();

        std::vector<WatcherId> ids;
        ids.reserve(watchers_.size());
        for (const auto& w : watchers_) {
            ids.push_back(w.id);
        }

        for (WatcherId wid : ids) {
            WatchCallback cb;
            WatchBatch batch;
            batch.tx_seq = pending.tx_seq;
            bool found = false;
            for (const auto& w : watchers_) {
                if (w.id == wid) {
                    found = true;
                    for (const auto& e : pending.events) {
                        if (w.filter.matches(e)) {
                            batch.events.push_back(e);
                        }
                    }
                    if (!batch.events.empty()) {
                        cb = w.cb;
                    }
                    break;
                }
            }
            if (!found || !cb) {
                continue;
            }
            active_callback_watcher_ = wid;
            lk.unlock();
            cb(batch);
            lk.lock();
            active_callback_watcher_ = 0;
            watch_cv_.notify_all();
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

const std::map<std::string, SchemaVersion>& Store::disk_kinds() const {
    return disk_kinds_;
}

bool Store::failed() const {
    std::lock_guard<std::mutex> g(mu_);
    return failed_ || journal_.failed();
}

int Store::lock_descriptor() const {
    std::lock_guard<std::mutex> g(mu_);
    return lock_ != nullptr ? lock_->descriptor() : -1;
}

std::size_t Store::watcher_count() const {
    std::lock_guard<std::mutex> g(mu_);
    return watchers_.size();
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
