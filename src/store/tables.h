#pragma once
#include "store/fs.h"
#include "store/journal.h"
#include "store/status.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The server's tables: named tables of documents (a key and a JSON text each), changed only by steps, each step one
// record, all or none, and each step an operation applied at most once. They are the generic store under every
// subsystem whose rules are data (the sprint: docs/sprint.md). This file knows no table by name and reads no document:
// what a table means, and every rule about what may be written, is the Starlark that plans the steps
// (policy/rules/server/sprint/). models/store/Tables.tla is this file's contract; tests/store/tables_walk.cpp binds it.
//
// Three kinds of thing, all in the store's held directory (store.h: one writer, the store's lock):
//
//   state     the tables, in memory, over a journal of their own (journal.h, files named "tables.log",
//             "tables.snapshot"): every step is one record, synced before commit returns (or, in a batch, before
//             flush() returns); the whole state is the snapshot when the log passes compact_bytes, or the size of the
//             last snapshot when that is larger, so a large state is not rewritten for every few records.
//   the log   entries a step appends (an event per operation, for the sprint), each a number that only rises and a
//             JSON text. They ride in the step's record, so an entry and the changes it describes land together. They
//             are not kept in memory past the next compaction: before the snapshot is written, the entries the log of
//             records holds are written once to a segment file, "tables-log.<first>-<last>" (numbers in decimal),
//             durable before the snapshot that drops their records is. A crash between the two leaves the records and
//             the segment both; open then keeps from the records only entries past the last segment's end, so an
//             entry is read exactly once.
//   archives  immutable segment files, "tables-archive.<name>", written once whole (an import's history, an epoch
//             that ended) and never changed: documents a reader asks for by name, never in memory.
//
// Operations: a step names its operation (a non-empty id) and carries a receipt, the answer its caller is given. A step
// whose operation was applied before is refused, changing nothing, and receipt() answers what the first one was told,
// so a caller that lost the reply sends the same operation again and learns the outcome (exactly once). forget_ops in a
// step drops every operation remembered before it (the sprint does at the end of an epoch); the step's own is kept.
//
// A record: u8 format (1); u8 the oldest format a reader must know (1); then a frame (u32 length and bytes) holding
// str op, str receipt, u8 forget_ops, u32 changes (each a frame: u8 kind (1 put, 2 drop), str table, str key, str
// value), u32 log entries (each a frame: u64 seq, str text). The snapshot: u8 format (1), u8 reader (1), a frame
// holding u64 the last log seq, u32 tables (each str name, u32 documents, each str key, str value), u32 operations
// (each str op, str receipt). A segment: entries back to back, each u32 n, u32 crc, u64 seq and n bytes of payload
// (as a journal record: CRC-32C of n, seq and the payload); a log segment's payload is the entry's text, an archive's
// a frame of str table, str key, str value, numbered from 1. A reader skips what a later format appends to a frame.
namespace nexus::store {

constexpr std::uint8_t kTablesFormat = 1;
constexpr std::uint8_t kTablesReader = 1;
constexpr const char* kTablesPrefix = "tables.";
constexpr const char* kLogSegmentPrefix = "tables-log.";
constexpr const char* kArchivePrefix = "tables-archive.";

struct TableChange {
    enum class Kind : std::uint8_t { Put = 1, Drop = 2 };
    Kind kind = Kind::Put;
    std::string table;
    std::string key;
    std::string value;  // Put: the document's JSON text, replacing what was there
    bool operator==(const TableChange&) const = default;
};

struct LogEntry {
    std::uint64_t seq = 0;
    std::string text;
    bool operator==(const LogEntry&) const = default;
};

struct TablesStep {
    std::string op;
    std::string receipt;
    bool forget_ops = false;
    std::vector<TableChange> changes;
    std::vector<LogEntry> log;
};

struct TablesOptions {
    std::uint64_t compact_bytes = 4 << 20;
    // Test-only faults for the trace binding's reversed checks (tables_walk --fault ...), each rejected by TLC:
    //   ApplyTwice      commit does not refuse an operation already applied
    //   SnapshotFirst   compaction writes the snapshot before the log segment (entries lost to a crash between)
    //   KeepOverlap     open keeps record entries a segment already holds (an entry read twice)
    //   NamedFirst      a segment is written under its own name, so a crash can leave the name with part of it
    enum class Fault { None, ApplyTwice, SnapshotFirst, KeepOverlap, NamedFirst };
    Fault fault = Fault::None;
};

struct TablesReport {
    bool fresh = false;
    std::uint64_t records = 0;     // records replayed after the snapshot
    std::uint64_t segments = 0;    // log segments found
    std::uint64_t archives = 0;    // archives found
};

// The documents a table holds, by key, in key order.
using Table = std::map<std::string, std::string>;

class Tables {
public:
    // Opens (or makes) the tables in `dir`, which the caller holds: a Store open on `fs` for `dir` (store.h), so that
    // the store's one-writer lock covers these files too and every name here is reached through its descriptor.
    static Status open(Fs& fs, const std::string& dir, const TablesOptions& options, std::unique_ptr<Tables>& out,
                       TablesReport* report = nullptr);

    // One step, all or none. Refused, changing nothing: an empty op; an op applied before (receipt() has its
    // answer); two changes to one document; a drop of a document that is not there; an empty table or key; a log entry
    // whose seq is not above the last one. Failed: as Store::commit, and every later step refused until reopened.
    Status commit(const TablesStep& step);

    void begin_batch() { batching_ = true; }
    Status flush();

    const Table* table(const std::string& name) const;
    const std::string* get(const std::string& table, const std::string& key) const;
    const std::map<std::string, Table>& tables() const { return tables_; }
    // The receipt the operation's step was given, or nothing for an operation not applied (or forgotten).
    const std::string* receipt(const std::string& op) const;
    std::size_t ops() const { return ops_.size(); }
    std::uint64_t log_last() const { return log_last_; }
    std::uint64_t steps() const { return journal_.last_seq(); }
    bool failed() const { return failed_; }

    // Every log entry from `from` on, in order: the segments, then the entries since the last compaction. The visitor
    // returns false to stop. Failed when a segment is damaged (they are written whole and synced: a disk fault).
    Status read_log(std::uint64_t from, const std::function<bool(const LogEntry&)>& visit) const;

    // An archive: written once, whole and durable when this returns (Fs::write_new, then the directory synced);
    // Refused when `name` is taken or not a plain name. Each document is (table, key, value).
    Status write_archive(const std::string& name, const std::vector<TableChange>& documents);

    // A segment written a piece at a time, for what does not fit in memory at once (an import): under a temporary
    // name ("tables-tmp.<name>", removed by open), in chunks, then synced, renamed to its name and the directory
    // synced, so that it appears whole or not at all. An archive's entries are documents; a log segment's are log
    // entries, which must rise and be above log_last(), and which may be written only while no entry waits for a
    // segment (right after open, or a compaction).
    class SegmentWriter {
    public:
        Status add_document(const TableChange& document);
        Status add_entry(const LogEntry& entry);
        std::uint64_t entries() const { return count_; }

    private:
        friend class Tables;
        Status put(std::uint64_t seq, std::span<const std::uint8_t> payload);
        Status spill();
        Fs* fs_ = nullptr;
        std::string tmp_, name_;
        bool log_ = false;
        Bytes buffer_;
        std::uint64_t count_ = 0, first_ = 0, last_ = 0, floor_ = 0;
        bool failed_ = false;
    };
    Status begin_archive(const std::string& name, SegmentWriter& out);
    Status begin_log_segment(SegmentWriter& out);
    Status finish(SegmentWriter& writer);
    Status read_archive(const std::string& name, const std::function<bool(const TableChange&)>& visit) const;
    std::vector<std::string> archives() const;

    // The bytes a log segment or an archive would hold, and their reading back: for the import's dry run and the
    // tests. Read fails on any entry that is not whole.
    static Bytes segment_bytes(const std::vector<std::pair<std::uint64_t, Bytes>>& entries);
    static Status read_segment(const Bytes& b, const std::string& what,
                               const std::function<bool(std::uint64_t, std::span<const std::uint8_t>)>& visit);

private:
    Tables(Fs& fs, std::string dir, const TablesOptions& options);
    std::string refusal(const TablesStep& step) const;
    void apply(const TablesStep& step);
    Status replay(std::span<const std::uint8_t> rec);
    Status replay_snapshot(std::span<const std::uint8_t> snap);
    Bytes encode_snapshot() const;
    Status compact();
    Status write_log_segment();
    Status write_whole(const std::string& name, std::span<const std::uint8_t> bytes);
    Status maybe_compact();

    Fs& fs_;
    std::string dir_;
    TablesOptions options_;
    Journal journal_;
    bool failed_ = false;
    bool batching_ = false;
    std::map<std::string, Table> tables_;
    std::map<std::string, std::string> ops_;
    std::uint64_t log_last_ = 0;              // the highest seq of any entry, in a segment or a record
    std::uint64_t segment_last_ = 0;          // the highest seq in a segment (0: none)
    std::vector<std::pair<std::uint64_t, std::uint64_t>> segments_;   // (first, last) of each, ascending
    std::vector<LogEntry> pending_;           // entries in the records since the last snapshot, past segment_last_
    std::vector<std::string> archives_;
    std::uint64_t snapshot_bytes_ = 0;
};

// The names of a log segment and an archive.
std::string log_segment_name(std::uint64_t first, std::uint64_t last);
bool parse_log_segment_name(const std::string& name, std::uint64_t& first, std::uint64_t& last);

} // namespace nexus::store
