#pragma once

#include "codec.h"
#include "fs.h"
#include "status.h"

#include <cstdint>
#include <memory>
#include <optional>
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
//              A snapshot at or past seq supersedes this floor. Older writers ignore this sidecar. It is there from the
//              first commit on: beside no snapshot and an empty log it says that the store has lost both.
//   aside-log-<offset>   the bytes from that offset on of a log that was found damaged, kept when the log was cut there.
//   aside-note-<offset>  what was lost with them, in words, written before the log is cut. aside-told-<offset> once a
//                        person has been told (notice_told). ".1", ".2" when the name is taken.
//   aside.tmp, snapshot.tmp, log.new, log.floor.tmp   temporaries cleaned on writable open.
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
        // What this open and earlier ones kept aside of a damaged log and nobody was told of yet, one line each.
        std::string notice;
        // Not 0: saved changes were lost. The caller snapshots what it has under this number, which is past every number a
        // lost change had: no number means two changes, and who has seen a lost one is told by it (Store::poll_watches).
        std::uint64_t restart_seq = 0;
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
    // A snapshot that does not check is a disk fault. Open fails; the files stay where they are.
    static Status damaged_snapshot(const std::string& dir, const std::string& detail);

    Journal(Fs& fs, std::string dir, Fault fault = Fault::None);

    Status open(std::uint16_t reader_major, bool read_only, Recovery& out);
    // Called after Store has validated and replayed all recovered records.
    bool has_snapshot() const { return snapshot_bytes_ != 0; }
    // After a loss: numbers go on past `seq`, and the caller compacts at it before anything else is written.
    void restart_at(std::uint64_t seq);
    // The notice has reached the person, and that is stored: later opens say it no more.
    Status notice_told();
    // The snapshot is on the disk under its name, and was read: what the open found is cut off the log, and what is left of it
    // has its floor.
    Status protect_recovered_log();
    Status commit_batch(std::uint64_t seq, std::uint16_t min_reader_major, std::uint32_t op_count,
                        ByteSpan payload);
    Status compact(std::uint64_t seq, std::uint16_t min_reader_major, ByteSpan payload);
    // compact for a payload of any size, written a piece at a time: `produce` hands exactly payload_bytes bytes whose
    // CRC-32C is payload_crc to the sink (a first pass measured both), else nothing is published. SNA3 when `wide`
    // (the caller chose 64-bit counts) or past max_payload(); SNA2 otherwise.
    Status compact_streamed(std::uint64_t seq, std::uint16_t min_reader_major, std::uint64_t payload_bytes,
                            std::uint32_t payload_crc, bool wide, bool automatic,
                            const PieceProducer& produce);
    std::uint64_t max_payload() const { return max_payload_; }
    void close() { log_.reset(); open_ = false; }

    void set_max_payload_for_test(std::uint64_t n) { max_payload_ = n; }
    std::uint64_t last_seq() const { return last_seq_; }
    std::uint64_t durable_seq() const { return durable_seq_; }
    std::uint64_t log_bytes() const { return log_bytes_; }
    std::uint64_t snapshot_bytes() const { return snapshot_bytes_; }
    bool failed() const { return failed_; }

private:
    std::string path(const char* name) const { return dir_ + "/" + name; }
    Status fail_unsynced(Status cause);
    Status check_writable() const;
    Status check_log_size() const;
    Status renew_floor(std::uint64_t seq);
    Status empty_log();
    Status cut_log(std::uint64_t bytes);
    Status reopen_log(std::uint64_t bytes);
    Status end_saving(Status why);
    Status write_whole(const std::string& name, ByteSpan bytes);
    Status newer_build(const char* file) const;
    Status publish_floor(std::uint64_t seq, std::uint64_t bytes);
    Status keep_aside(const std::vector<std::string>& names, std::uint64_t offset, ByteSpan bytes, const std::string& what);
    Status read_notes(Recovery& out);
    bool floor_bad_ = false;            // log.floor is there and cannot be read
    std::vector<std::string> notes_;    // the note files behind Recovery::notice
    bool needs_floor_ = false;
    // What the open found to be cut off the log: all past so many bytes, and with 0 all of it, for the snapshot has every change
    // in it. Done by protect_recovered_log, and nothing is saved before it is.
    std::optional<std::uint64_t> cut_to_;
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
    std::uint64_t snapshot_bytes_ = 0;
    std::uint64_t durable_bytes_ = 0;
    std::uint64_t max_payload_ = kMaxPayloadBytes;
    Bytes batch_scratch_;
};

} // namespace nexus::app::store
