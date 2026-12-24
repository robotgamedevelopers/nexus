#pragma once

#include "codec.h"
#include "fs.h"
#include "journal.h"
#include "schema.h"
#include "status.h"

#include <atomic>
#include <condition_variable>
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
};

struct OpenOptions {
    SchemaManifest manifest;
    std::size_t max_history_entries = 10000;
    std::size_t max_history_bytes = 16u * 1024u * 1024u;
    std::uint64_t auto_compact_bytes = 4u * 1024u * 1024u;
    bool create_if_missing = true;
    bool read_only = false;
    int adopt_lock_fd = -1;

    // Test-only fault toggles (used by store_walk.cpp and negative tests; never enabled in production).
    Journal::Fault journal_fault = Journal::Fault::None;
    bool fault_skip_lock = false;
    bool fault_watch_before_sync = false;
};

class Store;
class Compaction;

// Takes a compaction a commit began because the log passed auto_compact_bytes, and runs Compaction::run off the
// store's owner thread; the owner later calls Store::finish_compaction (or abandon_compaction). Returns false when it
// cannot take the job: the commit then abandons it, and a later commit begins another.
using CompactionRunner = std::function<bool(std::shared_ptr<Compaction>)>;

// A compaction whose snapshot is built away from the store's owner thread (compaction.cpp says how and why).
//   Store::begin_compaction   owner thread, O(1): marks the durable end of the log at seq S.
//   Compaction::run           any thread: rebuilds the state at S from the snapshot and the log's first bytes alone
//                             (never the live Store), makes it the durable snapshot, and copies the log's batches
//                             after S, as far as they are durable, into log.new. The store keeps committing.
//   Store::finish_compaction  owner thread: appends the batches committed since the copy, and log.new becomes the log.
// A run that fails, is stopped or is abandoned leaves the store's records as they were.
class Compaction {
public:
    enum class Phase : std::uint8_t { Queued, Building, Built, Failed, Stopped };

    // At most once, on any thread. Stops early (Failed) when *cancel or the store's abandon asks.
    Status run(const std::atomic<bool>* cancel = nullptr);

    std::uint64_t seq() const { return seq_; }
    Phase phase() const;
    bool abandoned() const;
    Status result() const;
    std::uint64_t snapshot_bytes() const;
    // The build ended unpublished for a cause of its own (a damaged base, or an I/O failure), not because it
    // was asked to stop: the store waits for the log to grow by auto_compact_bytes before it tries again.
    bool backs_off() const;
    // A directory sync failed after the snapshot was renamed: what is on disk is unknown, and the store fails (sticky).
    bool sticky_failure() const;
    // The log length the worker copied to (log.new holds the log's bytes from the mark to here).
    std::uint64_t copied_until() const;

private:
    friend class Store;
    struct Private {};

public:
    Compaction(Private, Fs& fs, std::string dir, OpenOptions opts, std::uint64_t at_seq, std::uint64_t marked_bytes,
               std::uint64_t max_payload, std::shared_ptr<const std::atomic<std::uint64_t>> durable_bytes);

private:
    Status build(const std::atomic<bool>* cancel);
    bool stop_requested(const std::atomic<bool>* cancel) const;
    // Marks the job abandoned and asks a running build to stop; true when no build is running (the slot is free).
    bool abandon();
    void wait_until_not_building();

    Fs& fs_;
    const std::string dir_;
    const OpenOptions opts_;
    const std::uint64_t seq_;
    const std::uint64_t log_bytes_;
    const std::uint64_t max_payload_;
    const std::shared_ptr<const std::atomic<std::uint64_t>> durable_bytes_;

    mutable std::mutex mu_;
    std::condition_variable idle_cv_;
    Phase phase_ = Phase::Queued;
    bool abandoned_ = false;
    std::atomic<bool> stop_{false};
    Status result_ = Status::ok();
    std::uint64_t snapshot_bytes_ = 0;
    bool backs_off_ = false;
    bool sticky_ = false;
    std::uint64_t copied_until_ = 0;
};

const char* compaction_phase_name(Compaction::Phase phase);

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

    std::unique_ptr<Transaction> begin();
    Status transact(const std::function<Status(Transaction&)>& fn, std::uint64_t* committed_seq = nullptr);

    std::optional<Record> get(std::string_view kind, std::string_view key) const;
    bool get_into(std::string_view kind, std::string_view key, Record& out) const;
    bool try_get_bytes(std::string_view kind, std::string_view key, Bytes& out_value,
                       std::uint64_t* out_version = nullptr) const;
    std::vector<Record> list(const std::string& kind, const std::string& key_prefix = {}) const;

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

    // Compaction off the owner's thread (compaction.cpp). A commit that passes auto_compact_bytes hands its compaction
    // to the runner when one is set, and compacts in place (compact()) when none is.
    Status begin_compaction(std::shared_ptr<Compaction>& out);
    Status finish_compaction(const std::shared_ptr<Compaction>& job);
    void abandon_compaction(const std::shared_ptr<Compaction>& job);
    std::shared_ptr<Compaction> current_compaction() const;
    void set_compaction_runner(CompactionRunner runner);
    // The log length at which a commit next compacts automatically (0: never): auto_compact_bytes, or later after a
    // compaction that did not publish.
    std::uint64_t compaction_due_at() const;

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
    friend class Compaction;

    struct Watcher {
        WatcherId id = 0;
        WatchFilter filter;
        WatchCallback cb;
    };

    Store(Fs& fs, std::string dir, OpenOptions opts, std::unique_ptr<FileLock> lock);

    Status apply_batch_bytes(std::uint64_t batch_seq, ByteSpan payload,
                             std::vector<WatchEvent>* out_events);
    // The snapshot payload, written to and read from a Writer/Reader or their streamed forms (snapshot_stream.h);
    // `wide`: 64-bit counts (SNA3).
    template <class R>
    Status read_snapshot_payload(R& r, bool wide);
    template <class W>
    void write_snapshot_payload(W& w, bool wide) const;
    // A recovered snapshot's payload into this store, a piece at a time (open, and a compaction's private copy).
    Status load_snapshot(Journal::Recovery& rec);
    // The snapshot of this store's state: its reader major, whether it needs SNA3's 64-bit counts (only when SNA2
    // cannot hold it), its length and CRC (a first pass), and the producer that writes it (the second).
    struct SnapshotPlan {
        std::uint16_t min_reader = 0;
        bool wide = false;
        std::uint64_t payload_bytes = 0;
        std::uint32_t payload_crc = 0;
    };
    SnapshotPlan plan_snapshot(std::uint64_t max_payload) const;
    PieceProducer snapshot_producer(bool wide) const;
    void append_history_unlocked(HistoryEntry entry);
    void trim_history_unlocked();
    void dispatch_watches(std::vector<Watcher> watchers_copy, std::uint64_t tx_seq,
                          const std::vector<WatchEvent>& events);
    Status auto_compact();
    // Drops an abandoned job whose build has ended; false while a compaction still holds the slot.
    bool reclaim_compaction_unlocked();
    // Frees the compaction slot; a job whose build backs off moves the next automatic attempt out.
    void release_compaction_unlocked();
    // As v1.0.80 (src/store/store.cpp:866-881): after an automatic compaction that did not publish, the next one waits
    // until the log has grown by another auto_compact_bytes.
    void back_off_compaction_unlocked();

    mutable std::mutex mu_;
    Fs& fs_;
    std::string dir_;
    OpenOptions opts_;
    std::unique_ptr<FileLock> lock_;
    Journal journal_;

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

    std::shared_ptr<Compaction> compaction_;
    CompactionRunner compaction_runner_;
    std::uint64_t compact_at_ = 0;  // automatic compaction waits for the log to pass this as well (0: no back-off)
};

} // namespace nexus::app::store
