#pragma once

#include "codec.h"
#include "fs.h"
#include "status.h"

#include <atomic>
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
//             followed by `payload_bytes` payload bytes;
//             or, for a payload past kMaxPayloadBytes (or one whose counts pass 32 bits), SNA3:
//             [u32 magic "SNA3"][u16 fmt_major][u16 min_reader_major]
//             [u64 seq][u32 flags][u32 payload_crc][u64 payload_bytes][u32 reserved][u32 header_crc]
//             followed by `payload_bytes` payload bytes. Store writes an SNA3 payload with 64-bit counts. A snapshot
//             is written and read a piece at a time (Fs::write_new_streamed, Fs::open_read), never held whole; a
//             snapshot that fits SNA2 is still written as SNA2, so a build that knows only SNA2 reads it.
//   log.floor  24-byte committed byte floor: [u32 magic "JLF1"][u64 seq][u64 log_bytes][u32 crc].
//              A snapshot at or past seq supersedes this floor. Older writers ignore this sidecar.
//   snapshot.tmp, log.new, log.floor.tmp   temporaries cleaned on writable open.
class Journal {
public:
    static constexpr std::uint32_t kBatchHeaderBytes = 32;
    static constexpr std::uint32_t kSnapshotHeaderBytes = 32;
    static constexpr std::uint32_t kSnapshot3HeaderBytes = 40;
    static constexpr std::uint16_t kFormatMajor = 1;
    // A transaction batch's limit, and the largest snapshot payload written as SNA2.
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
        // The durable snapshot, its header and payload CRC already checked: its payload is the snapshot_payload_bytes
        // at snapshot_payload_offset of snapshot_file, an SNA3 one (snapshot_wide) with 64-bit counts.
        std::unique_ptr<ReadFile> snapshot_file;
        std::uint64_t snapshot_payload_offset = 0;
        std::uint64_t snapshot_payload_bytes = 0;
        std::uint32_t snapshot_payload_crc = 0;
        bool snapshot_wide = false;
        std::vector<Batch> batches;
        std::uint64_t truncated_tail_bytes = 0;
        bool recovered_from_covered_snapshot = false;
    };

    // A snapshot's header, SNA2 or SNA3 (above).
    struct SnapshotHeader {
        std::uint16_t min_reader_major = 0;
        std::uint64_t seq = 0;
        std::uint64_t payload_bytes = 0;
        std::uint32_t payload_crc = 0;
        std::uint32_t header_bytes = 0;  // kSnapshotHeaderBytes or kSnapshot3HeaderBytes
        bool sna3 = false;
        // "SNA" and a later format letter than this build knows: written by a newer build, never a damaged file.
        bool newer_format = false;
        char format_letter = 0;
    };
    static Bytes encode_snapshot_header(std::uint16_t min_reader_major, std::uint64_t seq, std::uint64_t payload_bytes,
                                        std::uint32_t payload_crc, bool sna3);
    // The header at the start of `head` (as much of the file as was read, up to kSnapshot3HeaderBytes). False: too
    // short (truncated set), or a wrong magic, major or CRC.
    static bool decode_snapshot_header(ByteSpan head, SnapshotHeader& out, bool& truncated);

    Journal(Fs& fs, std::string dir, Fault fault = Fault::None);

    Status open(std::uint16_t reader_major, bool read_only, Recovery& out);
    // Called after Store has validated and replayed all recovered records.
    Status protect_recovered_log();
    Status commit_batch(std::uint64_t seq, std::uint16_t min_reader_major, std::uint32_t op_count,
                        ByteSpan payload);
    Status compact(std::uint64_t seq, std::uint16_t min_reader_major, ByteSpan payload);
    // compact for a payload of any size, written a piece at a time: `produce` hands exactly payload_bytes bytes whose
    // CRC-32C is payload_crc to the sink (a first pass measured both), else nothing is published. SNA3 when `wide`
    // (the caller chose 64-bit counts) or past max_payload(); SNA2 otherwise.
    Status compact_streamed(std::uint64_t seq, std::uint16_t min_reader_major, std::uint64_t payload_bytes,
                            std::uint32_t payload_crc, bool wide, const PieceProducer& produce);
    std::uint64_t max_payload() const { return max_payload_; }
    void close() { log_.reset(); open_ = false; clear_compaction_mark(); }

    // Compaction off the owner's thread (compaction.cpp).
    // Marks the durable end of the log: the snapshot is built at its seq, and the log's bytes before it never change
    // while the mark stands.
    Status mark_compaction(std::uint64_t& marked_seq, std::uint64_t& marked_bytes);
    void clear_compaction_mark() { marked_ = false; mark_seq_ = 0; mark_bytes_ = 0; }
    bool compaction_marked() const { return marked_; }
    // The log's durable length, readable on any thread: the bytes before it are synced and stay as they are.
    std::shared_ptr<const std::atomic<std::uint64_t>> durable_bytes_cell() const { return durable_cell_; }
    // Any thread, no Journal: the snapshot and the batches in the log's first log_bytes bytes, checked as open checks
    // them, with the batches the snapshot already holds left out.
    static Status read_compaction_base(Fs& fs, const std::string& dir, std::uint16_t reader_major,
                                       std::uint64_t marked_bytes, Recovery& out);
    // Any thread, no Journal: writes the snapshot of the state at seq to snapshot.tmp, synced, a piece at a time
    // (SNA3 when sna3, else SNA2). `produce` hands exactly payload_bytes bytes whose CRC-32C is payload_crc, else
    // the file is removed and the write fails.
    static Status write_snapshot_tmp(Fs& fs, const std::string& dir, std::uint64_t seq,
                                     std::uint16_t min_reader_major, std::uint64_t payload_bytes,
                                     std::uint32_t payload_crc, bool sna3, const PieceProducer& produce);
    // Owner thread. The worker has made the snapshot at the marked seq durable and copied the log's bytes from the
    // mark up to `copied_until` into log.new, synced: the batches committed since are appended to it, and it becomes
    // the log. Every failure after the first directory change is sticky: the journal refuses writes until reopened.
    Status publish_compaction(std::uint64_t seq, std::uint64_t copied_until);

    void set_max_payload_for_test(std::uint64_t n) { max_payload_ = n; }
    std::uint64_t last_seq() const { return last_seq_; }
    std::uint64_t durable_seq() const { return durable_seq_; }
    std::uint64_t log_bytes() const { return log_bytes_; }
    bool failed() const { return failed_; }

private:
    std::string path(const char* name) const { return dir_ + "/" + name; }
    // dir's snapshot, its header, size and payload CRC checked a piece at a time, as open checks it; out then names
    // the file and where its payload is.
    static Status check_snapshot(Fs& fs, const std::string& dir, std::uint16_t reader_major, bool accept_bad_major,
                                 Recovery& out);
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

    void publish_durable_bytes() { durable_cell_->store(durable_bytes_, std::memory_order_release); }
    Status fail_sticky(Status cause);

    bool marked_ = false;
    std::uint64_t mark_seq_ = 0;
    std::uint64_t mark_bytes_ = 0;
    std::shared_ptr<std::atomic<std::uint64_t>> durable_cell_ = std::make_shared<std::atomic<std::uint64_t>>(0);
};

} // namespace nexus::app::store
