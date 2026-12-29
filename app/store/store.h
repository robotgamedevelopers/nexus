#pragma once

#include "codec.h"
#include "fs.h"
#include "journal.h"
#include "schema.h"
#include "status.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::store {

inline constexpr std::size_t kMaxKindBytes = 255;
inline constexpr std::size_t kMaxKeyBytes = 4096;
inline constexpr std::size_t kMaxValueBytes = 64u * 1024u * 1024u;

enum class HistoryOp : std::uint8_t { Put = 1, Erase = 2 };

struct RecordKey {
    std::string kind;
    std::string key;

    bool operator<(const RecordKey& o) const {
        return kind != o.kind ? kind < o.kind : key < o.key;
    }
    bool operator==(const RecordKey& o) const { return kind == o.kind && key == o.key; }
};

struct RecordKeyView {
    std::string_view kind;
    std::string_view key;
};

struct RecordKeyLess {
    using is_transparent = void;
    static std::pair<std::string_view, std::string_view> as_view(const RecordKey& k) noexcept {
        return {k.kind, k.key};
    }
    static std::pair<std::string_view, std::string_view> as_view(RecordKeyView k) noexcept {
        return {k.kind, k.key};
    }
    template <class A, class B>
    bool operator()(const A& a, const B& b) const noexcept {
        const auto va = as_view(a);
        const auto vb = as_view(b);
        return va.first != vb.first ? va.first < vb.first : va.second < vb.second;
    }
};

struct Record {
    std::string kind;
    std::string key;
    std::uint64_t version = 0;
    SchemaVersion schema;
    Bytes value;
};

struct HistoryEntry {
    std::uint64_t history_seq = 0;
    std::uint64_t tx_seq = 0;
    HistoryOp op = HistoryOp::Put;
    std::string kind;
    std::string key;
    std::uint64_t record_version = 0;
    SchemaVersion schema;
    Bytes value;
};

struct WatchEvent {
    std::uint64_t tx_seq = 0;
    HistoryOp op = HistoryOp::Put;
    std::string kind;
    std::string key;
    std::uint64_t version = 0;
    SchemaVersion schema;
    Bytes value;
};

struct WatchBatch {
    std::uint64_t tx_seq = 0;
    std::vector<WatchEvent> events;
};

struct WatchFilter {
    std::string kind;        // empty matches every kind
    std::string key_prefix;  // empty matches every key

    bool matches(const WatchEvent& e) const;
};

using WatcherId = std::uint64_t;
using WatchCallback = std::function<void(const WatchBatch&)>;

struct RecoveryReport {
    std::uint64_t snapshot_seq = 0;
    std::uint64_t recovered_seq = 0;
    std::uint64_t replayed_batches = 0;
    std::uint64_t truncated_tail_bytes = 0;
    bool recovered_from_covered_snapshot = false;
    // Set when an open fails because this build cannot read what is whole on the disk: a newer build's, or its own fault.
    bool build_cannot_read = false;
    // What was kept aside of a damaged log, one line each, until Store::notice_told. Empty when there is nothing to tell.
    std::string notice;
};

struct OpenOptions {
    static constexpr std::uint64_t kAutoCompactSnapshotCap = 256u * 1024u * 1024u;

    SchemaManifest manifest;
    std::size_t max_history_entries = 10000;
    std::size_t max_history_bytes = 16u * 1024u * 1024u;
    // Minimum journal size for automatic compaction. Zero disables it.
    std::uint64_t auto_compact_bytes = 4u * 1024u * 1024u;
    // Limit the snapshot contribution, while honoring any explicit larger minimum.
    std::uint64_t auto_compact_threshold(std::uint64_t snapshot_bytes) const noexcept {
        if (auto_compact_bytes == 0) return 0;
        const auto adaptive = snapshot_bytes < kAutoCompactSnapshotCap ? snapshot_bytes : kAutoCompactSnapshotCap;
        return adaptive > auto_compact_bytes ? adaptive : auto_compact_bytes;
    }
    bool create_if_missing = true;
    bool read_only = false;
    int adopt_lock_fd = -1;

    // Test-only fault toggles (used by store_walk.cpp and negative tests; never enabled in production).
    Journal::Fault journal_fault = Journal::Fault::None;
    bool fault_skip_lock = false;
    bool fault_watch_before_sync = false;
};

class Store;

// Atomic multi-record read/write transaction over `(kind, key)` entries.
// Stages optimistic version preconditions (`expect_version`, `put_if_version`, `erase_if_version`) and
// mutations (`put`, `erase`) and commits them as one CRC-32C journal batch before memory/watches update.
class Transaction {
public:
    ~Transaction() = default;
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    std::optional<Record> get(std::string_view kind, std::string_view key) const;
    bool get_into(std::string_view kind, std::string_view key, Record& out) const;
    bool try_get_bytes(std::string_view kind, std::string_view key, Bytes& out_value,
                       std::uint64_t* out_version = nullptr) const;
    std::vector<Record> list(const std::string& kind, const std::string& key_prefix = {}) const;

    Status expect_version(const std::string& kind, const std::string& key, std::uint64_t expected_version);
    Status put(const std::string& kind, const std::string& key, Bytes value, SchemaVersion schema = {});
    Status put_if_version(const std::string& kind, const std::string& key, Bytes value,
                          std::uint64_t expected_version, SchemaVersion schema = {});
    Status erase(const std::string& kind, const std::string& key);
    Status erase_if_version(const std::string& kind, const std::string& key, std::uint64_t expected_version);

    Status commit(std::uint64_t* committed_seq = nullptr);
    void rollback();

private:
    friend class Store;

    struct Expectation {
        std::string kind;
        std::string key;
        std::uint64_t expected_version = 0;
    };

    struct StagedMutation {
        HistoryOp op = HistoryOp::Put;
        SchemaVersion schema;
        Bytes value;
    };

    explicit Transaction(Store& store) : store_(store) {}

    Store& store_;
    std::vector<Expectation> expectations_;
    std::map<RecordKey, StagedMutation, RecordKeyLess> staged_;
    bool finished_ = false;
};

// Engine Layer A2 transactional key-kind store (replaces PostgreSQL & Redis).
class Store {
public:
    static Status open(Fs& fs, std::string dir, OpenOptions opts, std::unique_ptr<Store>& out,
                       RecoveryReport* report = nullptr);

    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    Status close();
    // A snapshot, when there is none yet. Until there is one, damage to the first change in the log leaves nothing to go on
    // from; the server takes it at the end of its first open.
    Status first_snapshot();
    // RecoveryReport::notice has reached the person, and that is stored: later opens say it no more.
    Status notice_told();

    std::unique_ptr<Transaction> begin();
    Status transact(const std::function<Status(Transaction&)>& fn, std::uint64_t* committed_seq = nullptr);

    std::optional<Record> get(std::string_view kind, std::string_view key) const;
    bool get_into(std::string_view kind, std::string_view key, Record& out) const;
    bool try_get_bytes(std::string_view kind, std::string_view key, Bytes& out_value,
                       std::uint64_t* out_version = nullptr) const;
    std::vector<Record> list(const std::string& kind, const std::string& key_prefix = {}) const;

    // The keys of a kind, in order, with no value copied.
    std::vector<std::string> keys(const std::string& kind) const;

    // Zero returns no entries. A positive limit counts matches, then includes all
    // remaining matches in the last transaction. Resume with the last tx_seq.
    std::vector<HistoryEntry> history(const std::string& kind = {}, const std::string& key = {},
                                      std::uint64_t after_tx_seq = 0, std::size_t limit = 1000) const;
    Status get_at(const std::string& kind, const std::string& key, std::uint64_t at_tx_seq,
                  std::optional<Record>& out) const;
    [[nodiscard]] Status poll_watches(std::uint64_t after_tx_seq, std::vector<WatchEvent>& out,
                                      const WatchFilter& filter = {}) const;

    WatcherId watch(WatchFilter filter, WatchCallback cb);
    void unwatch(WatcherId id);

    Status compact();

    std::uint64_t seq() const;
    std::uint64_t history_floor_seq() const;
    std::uint64_t next_history_seq() const;
    std::uint64_t log_bytes() const;
    // A copy taken under the lock: a commit on another thread changes the map itself.
    std::map<std::string, SchemaVersion> disk_kinds() const;
    bool failed() const;
    // True once a commit answered Uncertain: the store has failed and memory may lack a batch that is durable.
    // Only a reopen (Store::open on the same directory) learns the outcome; this handle never writes again.
    bool outcome_uncertain() const;
    int lock_descriptor() const;

    void set_max_payload_for_test(std::uint64_t bytes);
    void abandon_lock_for_test();

private:
    friend class Transaction;

    struct Watcher {
        WatcherId id = 0;
        WatchFilter filter;
        WatchCallback cb;
    };

    Store(Fs& fs, std::string dir, OpenOptions opts, std::unique_ptr<FileLock> lock);

    bool auto_compact_due_unlocked() const;
    Status compact_internal(bool automatic);
    Status apply_batch_bytes(std::uint64_t batch_seq, ByteSpan payload,
                             std::vector<WatchEvent>* out_events);
    // The snapshot payload, written to and read from a Writer/Reader or their streamed forms (snapshot_stream.h);
    // `wide`: 64-bit counts (SNA3).
    template <class R>
    Status read_snapshot_payload(R& r, bool wide);
    template <class W>
    void write_snapshot_payload(W& w, bool wide) const;
    void append_history_unlocked(HistoryEntry entry);
    void trim_history_unlocked();
    void dispatch_watches(std::vector<Watcher> watchers_copy, std::uint64_t tx_seq,
                          const std::vector<WatchEvent>& events);

    mutable std::mutex mu_;
    Fs& fs_;
    std::string dir_;
    OpenOptions opts_;
    std::unique_ptr<FileLock> lock_;
    Journal journal_;
    // A refused automatic snapshot can be expensive even to measure. Wait one configured
    // journal interval before retrying. A manual compact or a reopen can retry immediately.
    std::uint64_t refused_at_log_bytes_ = 0;

    bool closed_ = false;
    bool failed_ = false;
    bool uncertain_ = false;
    std::uint64_t seq_ = 0;
    std::uint64_t next_history_seq_ = 1;
    std::uint64_t history_floor_seq_ = 0;

    std::map<std::string, SchemaVersion> disk_kinds_;
    std::map<RecordKey, Record, RecordKeyLess> records_;
    std::map<RecordKey, Record, RecordKeyLess> floor_records_;
    std::deque<HistoryEntry> history_;
    std::size_t history_bytes_ = 0;
    Bytes batch_writer_scratch_;

    std::uint64_t next_watcher_id_ = 1;
    std::vector<Watcher> watchers_;
};

} // namespace nexus::app::store
