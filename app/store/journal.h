#pragma once

#include "codec.h"
#include "fs.h"
#include "status.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::store {

// Crash-safe framed transaction-batch journal (`log`) + atomic state snapshot (`snapshot`) in one directory.
//
// Disk format (little-endian):
//   log       back-to-back TXB2 transaction batch records:
//             [u32 magic "TXB2"][u16 fmt_major][u16 min_reader_major]
//             [u64 seq][u32 op_count][u32 payload_bytes][u32 payload_crc][u32 header_crc]
//             followed by `payload_bytes` payload bytes.
//   snapshot  single SNA2 state + bounded history snapshot:
//             [u32 magic "SNA2"][u16 fmt_major][u16 min_reader_major]
//             [u64 seq][u32 flags][u32 payload_bytes][u32 payload_crc][u32 header_crc]
//             followed by `payload_bytes` payload bytes.
//   log.floor  24-byte committed byte floor: [u32 magic "JLF1"][u64 seq][u64 log_bytes][u32 crc].
//              A snapshot at or past seq supersedes this floor. Older writers ignore this sidecar.
//   snapshot.tmp, log.new, log.floor.tmp   temporaries cleaned on writable open.
class Journal {
public:
    static constexpr std::uint32_t kBatchHeaderBytes = 32;
    static constexpr std::uint32_t kSnapshotHeaderBytes = 32;
    static constexpr std::uint16_t kFormatMajor = 1;
    static constexpr std::uint64_t kMaxPayloadBytes = 0x7FFFFFFFu;

    // Test-only fault injections for AppStoreTrace negative witnesses.
    enum class Fault {
        None,
        NoSync,
        NoTruncate,
        SplitWrite,
        IgnoreMidCorrupt,
        AcceptBadMajor,
        DropCompactionTail,  // publish_compaction writes an empty log, as an in-line compaction's swap does
    };

    struct Batch {
        std::uint64_t seq = 0;
        std::uint16_t format_major = kFormatMajor;
        std::uint16_t min_reader_major = 1;
        std::uint32_t op_count = 0;
        Bytes payload;
    };

    struct Recovery {
        std::uint64_t snapshot_seq = 0;
        std::uint16_t snapshot_min_reader_major = 1;
        Bytes snapshot_payload;
        std::vector<Batch> batches;
        std::uint64_t truncated_tail_bytes = 0;
        bool recovered_from_covered_snapshot = false;
    };

    Journal(Fs& fs, std::string dir, Fault fault = Fault::None);

    Status open(std::uint16_t reader_major, bool read_only, Recovery& out);
    // Called after Store has validated and replayed all recovered records.
    Status protect_recovered_log();
    Status commit_batch(std::uint64_t seq, std::uint16_t min_reader_major, std::uint32_t op_count,
                        ByteSpan payload);
    Status compact(std::uint64_t seq, std::uint16_t min_reader_major, ByteSpan payload);
    void close() { log_.reset(); open_ = false; clear_compaction_mark(); }

    // Compaction off the owner's thread (compaction.cpp).
    // Marks the durable end of the log; every batch committed after it is also kept in memory as the tail.
    Status mark_compaction(std::uint64_t& marked_seq, std::uint64_t& marked_bytes);
    void clear_compaction_mark() { marked_ = false; mark_seq_ = 0; tail_.clear(); }
    bool compaction_marked() const { return marked_; }
    std::uint64_t max_payload() const { return max_payload_; }
    // Any thread, no Journal: the snapshot and the batches in the log's first log_bytes bytes, checked as open checks
    // them, with the batches the snapshot already holds left out.
    static Status read_compaction_base(Fs& fs, const std::string& dir, std::uint16_t reader_major,
                                       std::uint64_t marked_bytes, Recovery& out);
    // Any thread, no Journal: writes the snapshot of the state at seq to snapshot.tmp, synced.
    static Status write_snapshot_tmp(Fs& fs, const std::string& dir, std::uint64_t seq,
                                     std::uint16_t min_reader_major, ByteSpan payload);
    // Owner thread: snapshot.tmp (the state at the marked seq) becomes the snapshot, and the tail the new log.
    Status publish_compaction(std::uint64_t seq);

    void set_max_payload_for_test(std::uint64_t n) { max_payload_ = n; }
    std::uint64_t last_seq() const { return last_seq_; }
    std::uint64_t durable_seq() const { return durable_seq_; }
    std::uint64_t log_bytes() const { return log_bytes_; }
    bool failed() const { return failed_; }

private:
    std::string path(const char* name) const { return dir_ + "/" + name; }
    Status fail_unsynced(Status cause);
    Status check_writable() const;
    Status check_log_size() const;
    Status publish_floor(std::uint64_t seq, std::uint64_t bytes);
    bool needs_floor_ = false;
    bool has_floor_ = false;

    Fs& fs_;
    std::string dir_;
    // Reuse both names on every commit, including paths beyond small-string storage.
    std::string floor_path_ = path("log.floor");
    std::string floor_tmp_path_ = path("log.floor.tmp");
    Fault fault_ = Fault::None;
    std::unique_ptr<AppendFile> log_;
    bool open_ = false;
    bool read_only_ = false;
    bool failed_ = false;
    std::uint64_t last_seq_ = 0;
    std::uint64_t durable_seq_ = 0;
    std::uint64_t log_bytes_ = 0;
    std::uint64_t durable_bytes_ = 0;
    std::uint64_t max_payload_ = kMaxPayloadBytes;
    Bytes batch_scratch_;

    bool marked_ = false;
    std::uint64_t mark_seq_ = 0;
    Bytes tail_;
};

} // namespace nexus::app::store
