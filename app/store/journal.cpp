#include "journal.h"

#include <algorithm>
#include <array>

namespace nexus::app::store {

namespace {

constexpr std::uint32_t kBatchMagic = 0x32425854u;     // "TXB2"
constexpr std::uint32_t kSnapshotMagic = 0x32414E53u;  // "SNA2"
constexpr std::uint32_t kSnapshot3Magic = 0x33414E53u; // "SNA3"
constexpr std::size_t kSnapshotPieceBytes = 1u << 20;   // what is held of a snapshot at once, reading or writing
constexpr std::uint32_t kFloorMagic = 0x31464C4Au;     // "JLF1"
constexpr std::size_t kFloorBytes = 24;

bool has_name(const std::vector<std::string>& names, const char* target) {
    return std::find(names.begin(), names.end(), target) != names.end();
}

struct ParsedHeader {
    std::uint32_t magic = 0;
    std::uint16_t format_major = 0;
    std::uint16_t min_reader_major = 0;
    std::uint64_t seq = 0;
    std::uint32_t aux = 0;
    std::uint32_t payload_bytes = 0;
    std::uint32_t payload_crc = 0;
    std::uint32_t header_crc = 0;
    bool header_ok = false;
};

ParsedHeader parse_header(const std::uint8_t* p, std::uint32_t expected_magic) {
    ParsedHeader h;
    h.magic = get_u32(p);
    h.format_major = get_u16(p + 4);
    h.min_reader_major = get_u16(p + 6);
    h.seq = get_u64(p + 8);
    h.aux = get_u32(p + 16);
    h.payload_bytes = get_u32(p + 20);
    h.payload_crc = get_u32(p + 24);
    h.header_crc = get_u32(p + 28);
    h.header_ok = (h.magic == expected_magic) &&
                  (h.format_major == Journal::kFormatMajor) &&
                  (h.min_reader_major >= 1) &&
                  (crc32c(ByteSpan(p, 28)) == h.header_crc);
    return h;
}

void encode_batch_into(std::uint64_t seq, std::uint16_t min_reader_major, std::uint32_t op_count,
                       ByteSpan payload, Bytes& out) {
    out.resize(Journal::kBatchHeaderBytes + payload.size());
    std::uint8_t* p = out.data();
    put_u32(p + 0, kBatchMagic);
    put_u16(p + 4, Journal::kFormatMajor);
    put_u16(p + 6, min_reader_major);
    put_u64(p + 8, seq);
    put_u32(p + 16, op_count);
    put_u32(p + 20, static_cast<std::uint32_t>(payload.size()));
    put_u32(p + 24, crc32c(payload));
    put_u32(p + 28, crc32c(ByteSpan(p, 28)));
    if (!payload.empty()) {
        std::copy(payload.begin(), payload.end(), out.begin() + Journal::kBatchHeaderBytes);
    }
}

// Fills buf from offset, or says how much the file had.
Status read_exact(ReadFile& file, std::uint64_t offset, std::uint8_t* buf, std::size_t n, std::size_t& got) {
    got = 0;
    while (got < n) {
        std::size_t piece = 0;
        Status rs = file.read_at(offset + got, buf + got, n - got, piece);
        if (!rs.is_ok()) return rs;
        if (piece == 0) break;
        got += piece;
    }
    return Status::ok();
}

// Scans past `from` to see whether any intact TXB2 batch with seq > min_seq follows a corrupt point,
// whether or not trailing garbage appears after it (never silently truncate valid committed frames).
void scan_whole_after(const Bytes& log, std::size_t from, std::uint64_t min_seq,
                      std::size_t& whole_count, std::uint64_t& max_seq) {
    whole_count = 0;
    max_seq = 0;
    for (std::size_t at = from; at <= log.size() && log.size() - at >= Journal::kBatchHeaderBytes; ++at) {
        const ParsedHeader h = parse_header(log.data() + at, kBatchMagic);
        if (!h.header_ok || h.seq <= min_seq) {
            continue;
        }
        if (h.payload_bytes > log.size() - at - Journal::kBatchHeaderBytes) {
            continue;
        }
        const ByteSpan body(log.data() + at + Journal::kBatchHeaderBytes, h.payload_bytes);
        if (crc32c(body) != h.payload_crc) {
            continue;
        }
        ++whole_count;
        max_seq = std::max(max_seq, h.seq);
        at += Journal::kBatchHeaderBytes + h.payload_bytes - 1;
    }
}

// Checks whether a partially damaged log from an interrupted compaction covers only records <= `snap_seq`
// and still ends cleanly with the intact `snap_seq` batch at EOF.
bool log_covered_by_snapshot(const Bytes& log, std::size_t from, std::uint64_t snap_seq) {
    if (snap_seq == 0) {
        return false;
    }
    std::uint64_t last_seen = 0;
    std::size_t last_end = 0;
    for (std::size_t at = from; log.size() - at >= Journal::kBatchHeaderBytes; ++at) {
        const ParsedHeader h = parse_header(log.data() + at, kBatchMagic);
        if (!h.header_ok || h.seq == 0 || h.seq > snap_seq) {
            continue;
        }
        if (h.payload_bytes > log.size() - at - Journal::kBatchHeaderBytes) {
            continue;
        }
        const ByteSpan body(log.data() + at + Journal::kBatchHeaderBytes, h.payload_bytes);
        if (crc32c(body) != h.payload_crc) {
            continue;
        }
        last_seen = h.seq;
        last_end = at + Journal::kBatchHeaderBytes + h.payload_bytes;
        at = last_end - 1;
    }
    return last_seen == snap_seq && last_end == log.size();
}


// A name no file in the directory has yet: aside-log-<offset>, then .1, .2, ...
std::string aside_log_name(const std::vector<std::string>& names, std::uint64_t offset) {
    const std::string base = "aside-log-" + std::to_string(offset);
    if (std::find(names.begin(), names.end(), base) == names.end()) {
        return base;
    }
    for (int i = 1;; ++i) {
        const std::string name = base + "." + std::to_string(i);
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            return name;
        }
    }
}

// TXB2 has no clock, and a batch payload has no time field. The span is sequence numbers.
std::string damage_notice(const std::string& dir, const std::string& aside_name, std::size_t whole_batches,
                          std::uint64_t cut_bytes, bool seq_known, std::uint64_t from_seq, std::uint64_t to_seq,
                          bool from_snapshot) {
    const std::string path = dir + "/" + aside_name;
    const std::string batches =
        std::to_string(whole_batches) + " whole batch" + (whole_batches == 1 ? "" : "es");
    const std::string bytes = std::to_string(cut_bytes) + " bytes";
    std::string since;
    if (seq_known && to_seq != 0) {
        since = "seq " + std::to_string(from_seq) + " to seq " + std::to_string(to_seq);
    } else if (to_seq != 0) {
        since = "a damaged batch to seq " + std::to_string(to_seq);
    } else if (seq_known) {
        since = "seq " + std::to_string(from_seq);
    } else {
        since = "a damaged batch";
    }
    if (from_snapshot) {
        return "nexus-server: store " + dir + ": DAMAGED: the log was damaged inside records its snapshot "
               "already holds; nothing was lost: the store opened from the snapshot (" +
               since + "), and the old log (" + batches + ", " + bytes + " cut) is kept in " + path;
    }
    return "nexus-server: store " + dir + ": DAMAGED: the log held " + batches + " (" + bytes +
           " cut) past a damaged one (" + since + "); the cut bytes are kept in " + path +
           ", and the store goes on from the batches before the damage";
}


// The last committed frame was saved, and it is not in use. Stronger than a torn tail, which has no sentence.
std::string committed_tail_notice(const std::string& dir, const std::string& aside_name, std::uint64_t cut_bytes,
                                  std::uint64_t seq) {
    const std::string path = dir + "/" + aside_name;
    return "nexus-server: store " + dir +
           ": DAMAGED: the last change saved was damaged and is not in use (1 whole batch, " +
           std::to_string(cut_bytes) + " bytes cut, seq " + std::to_string(seq) + " to seq " + std::to_string(seq) +
           "); it is kept in " + path + ", and the store goes on from the batches before that change";
}

} // namespace

Journal::Journal(Fs& fs, std::string dir, Fault fault)
    : fs_(fs), dir_(std::move(dir)), fault_(fault) {}

Bytes Journal::encode_snapshot_header(std::uint16_t min_reader_major, std::uint64_t seq, std::uint64_t payload_bytes,
                                      std::uint32_t payload_crc, bool sna3) {
    Bytes out(sna3 ? kSnapshot3HeaderBytes : kSnapshotHeaderBytes);
    std::uint8_t* p = out.data();
    put_u32(p + 0, sna3 ? kSnapshot3Magic : kSnapshotMagic);
    put_u16(p + 4, kFormatMajor);
    put_u16(p + 6, min_reader_major);
    put_u64(p + 8, seq);
    put_u32(p + 16, 0);
    if (sna3) {
        put_u32(p + 20, payload_crc);
        put_u64(p + 24, payload_bytes);
        put_u32(p + 32, 0);
        put_u32(p + 36, crc32c(ByteSpan(p, 36)));
    } else {
        put_u32(p + 20, static_cast<std::uint32_t>(payload_bytes));
        put_u32(p + 24, payload_crc);
        put_u32(p + 28, crc32c(ByteSpan(p, 28)));
    }
    return out;
}

bool Journal::decode_snapshot_header(ByteSpan head, SnapshotHeader& out, bool& truncated) {
    out = SnapshotHeader{};
    truncated = false;
    if (head.size() < kSnapshotHeaderBytes) {
        truncated = true;
        return false;
    }
    const std::uint8_t* p = head.data();
    if (p[0] == 'S' && p[1] == 'N' && p[2] == 'A' && p[3] > '3' && p[3] < 0x7F) {
        out.newer_format = true;
        out.format_letter = static_cast<char>(p[3]);
        return false;
    }
    if (get_u32(p) == kSnapshot3Magic) {
        if (head.size() < kSnapshot3HeaderBytes) {
            truncated = true;
            return false;
        }
        out.sna3 = true;
        out.header_bytes = kSnapshot3HeaderBytes;
        out.min_reader_major = get_u16(p + 6);
        out.seq = get_u64(p + 8);
        out.payload_crc = get_u32(p + 20);
        out.payload_bytes = get_u64(p + 24);
        return get_u16(p + 4) == kFormatMajor && out.min_reader_major >= 1 &&
               crc32c(ByteSpan(p, 36)) == get_u32(p + 36);
    }
    const ParsedHeader h2 = parse_header(p, kSnapshotMagic);
    out.header_bytes = kSnapshotHeaderBytes;
    out.min_reader_major = h2.min_reader_major;
    out.seq = h2.seq;
    out.payload_bytes = h2.payload_bytes;
    out.payload_crc = h2.payload_crc;
    return h2.header_ok;
}

Status Journal::check_writable() const {
    if (failed_) {
        return Status::failed("journal " + dir_ + ": an earlier write or sync failed; reopen store before writing");
    }
    if (!open_) {
        return Status::failed("journal " + dir_ + ": not open");
    }
    if (read_only_) {
        return Status::refused("journal " + dir_ + ": opened read-only");
    }
    return Status::ok();
}

Status Journal::check_log_size() const {
    std::uint64_t actual = 0;
    Status size = log_->size(actual);
    if (!size.is_ok()) return size;
    if (actual < durable_bytes_) {
        return Status::refused("journal " + dir_ + ": missing committed log bytes (expected " +
                               std::to_string(durable_bytes_) + ", got " + std::to_string(actual) +
                               "); restore the log and retry");
    }
    if (actual > durable_bytes_) {
        return Status::refused("journal " + dir_ + ": log grew while open; reopen store before writing");
    }
    return Status::ok();
}

Status Journal::fail_unsynced(Status cause) {
    failed_ = true;
    log_.reset();
    Status cut = fs_.truncate_and_sync(path("log"), durable_bytes_);
    if (!cut.is_ok()) {
        // The batch's bytes may still be in the log, and a reopen replays a whole batch it finds there.
        return Status::uncertain(cause.message() + "; additionally failed to trim un-synced tail (" +
                                 cut.message() + "); verify disk before restarting");
    }
    log_bytes_ = durable_bytes_;
    return cause;
}

Status Journal::damaged_snapshot(const std::string& dir, const std::string& detail) {
    // No earlier snapshot is kept under another name this journal writes (there is no snapshot.prev).
    return Status::failed("journal " + dir + ": the snapshot is damaged (" + detail +
                          "; this is the data, not the build); restore the store directory " + dir +
                          " from a backup");
}

Status Journal::keep_log_aside(const std::string& aside_name, ByteSpan bytes, const std::string& sentence,
                               Recovery& out) {
    const std::string at = dir_ + "/" + aside_name;
    Status wr = fs_.write_new(at, bytes);
    if (!wr.is_ok()) {
        return Status::failed("journal " + dir_ + ": the log is damaged and " + std::to_string(bytes.size()) +
                              " bytes could not be kept aside in " + at + " (" + wr.message() +
                              "), so the log was left as it is; free the disk, then start the server again");
    }
    Status sd = fs_.sync_dir(dir_);
    if (!sd.is_ok()) {
        return Status::failed("journal " + dir_ + ": the log is damaged and " + std::to_string(bytes.size()) +
                              " bytes could not be kept aside in " + at + " (" + sd.message() +
                              "), so the log was left as it is; free the disk, then start the server again");
    }
    out.notice = sentence;
    return Status::ok();
}

Status Journal::open(std::uint16_t reader_major, bool read_only, Recovery& out) {
    out = Recovery{};
    log_.reset();
    open_ = false;
    read_only_ = read_only;
    failed_ = false;
    last_seq_ = durable_seq_ = log_bytes_ = durable_bytes_ = 0;

    std::vector<std::string> names;
    Status s = fs_.list(dir_, names);
    if (!s.is_ok()) {
        return s;
    }

    if (!read_only_) {
        bool removed_tmp = false;
        for (const char* tmp : {"snapshot.tmp", "log.new", "log.floor.tmp"}) {
            if (has_name(names, tmp)) {
                Status rm = fs_.remove(path(tmp));
                if (!rm.is_ok()) {
                    return rm;
                }
                removed_tmp = true;
            }
        }
        if (removed_tmp) {
            Status sd = fs_.sync_dir(dir_);
            if (!sd.is_ok()) {
                return sd;
            }
        }
    }

    // 1. Verify the durable snapshot if present: its header, its size, and its payload's CRC, a piece at a time. Store
    //    reads the payload from out.snapshot_file afterwards, again a piece at a time.
    if (has_name(names, "snapshot")) {
        std::unique_ptr<ReadFile> file;
        Status rs = fs_.open_read(path("snapshot"), file);
        if (!rs.is_ok()) {
            return rs;
        }
        const std::uint64_t file_bytes = file->size();
        std::array<std::uint8_t, kSnapshot3HeaderBytes> head{};
        std::size_t head_got = 0;
        Status rh = read_exact(*file, 0, head.data(), head.size(), head_got);
        if (!rh.is_ok()) {
            return rh;
        }
        SnapshotHeader sh;
        bool truncated = false;
        if (!decode_snapshot_header(ByteSpan(head.data(), head_got), sh, truncated)) {
            if (sh.newer_format) {
                return Status::refused("snapshot in " + dir_ + " was written by a newer build (format SNA" +
                                       std::string(1, sh.format_letter) +
                                       "); roll forward to a build that reads it, and do not restore an old backup");
            }
            if (truncated) {
                return damaged_snapshot(dir_, "header truncated at " + std::to_string(head_got) + " bytes");
            }
            return damaged_snapshot(dir_, "corrupt snapshot header or CRC mismatch");
        }
        if (sh.min_reader_major > reader_major && fault_ != Fault::AcceptBadMajor) {
            return Status::refused("snapshot in " + dir_ + " requires reader major " +
                                   std::to_string(sh.min_reader_major) + ", build supports major " +
                                   std::to_string(reader_major));
        }
        if (sh.payload_bytes > file_bytes || file_bytes - sh.payload_bytes != sh.header_bytes) {
            return damaged_snapshot(dir_, "corrupt snapshot size (expected " +
                                  std::to_string(sh.header_bytes + sh.payload_bytes) + " bytes, got " +
                                  std::to_string(file_bytes) + ")");
        }
        std::uint32_t crc = 0;
        {
            Bytes piece(static_cast<std::size_t>(std::min<std::uint64_t>(kSnapshotPieceBytes, sh.payload_bytes)));
            for (std::uint64_t at = 0; at < sh.payload_bytes;) {
                const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(piece.size(), sh.payload_bytes - at));
                std::size_t got = 0;
                Status rp = read_exact(*file, sh.header_bytes + at, piece.data(), want, got);
                if (!rp.is_ok()) {
                    return rp;
                }
                if (got != want) {
                    return damaged_snapshot(dir_, "corrupt snapshot size (expected " +
                                          std::to_string(sh.header_bytes + sh.payload_bytes) + " bytes, got " +
                                          std::to_string(sh.header_bytes + at + got) + ")");
                }
                crc = crc32c(ByteSpan(piece.data(), got), crc);
                at += got;
            }
        }
        if (crc != sh.payload_crc) {
            return damaged_snapshot(dir_, "payload CRC mismatch");
        }
        out.snapshot_seq = sh.seq;
        out.snapshot_min_reader_major = sh.min_reader_major;
        out.snapshot_payload_offset = sh.header_bytes;
        out.snapshot_payload_bytes = sh.payload_bytes;
        out.snapshot_payload_crc = sh.payload_crc;
        out.snapshot_wide = sh.sna3;
        out.snapshot_file = std::move(file);
    }

    // A durable snapshot replaces all history through its sequence, even if
    // compaction crashed before replacing the old log.
    std::uint64_t floor_seq = 0;
    std::uint64_t floor_bytes = 0;
    has_floor_ = has_name(names, "log.floor");
    if (has_floor_ && fault_ != Fault::IgnoreMidCorrupt) {
        Bytes floor;
        Status rf = fs_.read_whole(floor_path_, floor);
        if (!rf.is_ok()) return rf;
        if (floor.size() != kFloorBytes || get_u32(floor.data()) != kFloorMagic ||
            get_u32(floor.data() + 20) != crc32c(ByteSpan(floor.data(), 20)) ||
            get_u64(floor.data() + 4) == 0 || get_u64(floor.data() + 12) < kBatchHeaderBytes) {
            return Status::failed("journal " + dir_ + ": corrupt committed log floor; restore from backup");
        }
        if (get_u64(floor.data() + 4) > out.snapshot_seq) {
            floor_seq = get_u64(floor.data() + 4);
            floor_bytes = get_u64(floor.data() + 12);
        }
    }

    // 2. Scan and verify TXB2 transaction batches in `log`.
    Bytes log;
    if (has_name(names, "log")) {
        Status rl = fs_.read_whole(path("log"), log);
        if (!rl.is_ok()) {
            return rl;
        }
    }

    if (log.size() < floor_bytes) {
        return Status::failed("journal " + dir_ + ": missing committed log bytes (expected " +
                              std::to_string(floor_bytes) + ", got " + std::to_string(log.size()) +
                              "); restore from backup");
    }

    std::size_t pos = 0;
    bool verified_floor = floor_seq == 0;
    std::uint64_t expected_seq = 0;
    std::vector<Batch> parsed_batches;
    std::string break_reason;
    bool seq_gap_error = false;
    bool mid_payload_trailing_bytes = false;
    bool torn_tail_frame = false;
    std::size_t damaged_frame_end = 0;
    bool break_seq_known = false;
    std::uint64_t break_seq = 0;
    std::size_t scan_after_pos = 0;

    while (log.size() - pos >= kBatchHeaderBytes) {
        const ParsedHeader bh = parse_header(log.data() + pos, kBatchMagic);
        if (!bh.header_ok) {
            break_reason = "corrupt batch header/CRC";
            break;
        }
        if (bh.min_reader_major > reader_major && fault_ != Fault::AcceptBadMajor) {
            return Status::refused("journal batch seq " + std::to_string(bh.seq) + " in " + dir_ +
                                   " requires reader major " + std::to_string(bh.min_reader_major) +
                                   ", build supports major " + std::to_string(reader_major));
        }
        if (bh.seq == 0 || (expected_seq != 0 && bh.seq != expected_seq + 1)) {
            break_reason = "sequence gap (expected seq " +
                           std::to_string(expected_seq == 0 ? 1 : expected_seq + 1) +
                           ", got " + std::to_string(bh.seq) + ")";
            seq_gap_error = true;
            break_seq_known = true;
            break_seq = expected_seq == 0 ? 1 : expected_seq + 1;
            break;
        }
        if (bh.payload_bytes > log.size() - pos - kBatchHeaderBytes) {
            break_reason = "truncated batch payload";
            torn_tail_frame = true;
            break;
        }
        const ByteSpan body(log.data() + pos + kBatchHeaderBytes, bh.payload_bytes);
        if (crc32c(body) != bh.payload_crc) {
            break_reason = "corrupt batch payload CRC at seq " + std::to_string(bh.seq);
            break_seq_known = true;
            break_seq = bh.seq;
            const std::size_t frame_end = pos + kBatchHeaderBytes + bh.payload_bytes;
            damaged_frame_end = frame_end;
            if (frame_end < log.size()) {
                mid_payload_trailing_bytes = true;
                scan_after_pos = frame_end;
            } else {
                torn_tail_frame = true;
            }
            break;
        }
        expected_seq = bh.seq;
        Batch b;
        b.seq = bh.seq;
        b.format_major = bh.format_major;
        b.min_reader_major = bh.min_reader_major;
        b.op_count = bh.aux;
        b.payload.assign(body.begin(), body.end());
        parsed_batches.push_back(std::move(b));
        pos += kBatchHeaderBytes + bh.payload_bytes;
        if (pos == floor_bytes && bh.seq == floor_seq) verified_floor = true;
    }

    const std::size_t cut = pos;
    if (cut < log.size() || !verified_floor) {
        std::size_t whole_later = 0;
        std::uint64_t later_max = 0;
        if (!torn_tail_frame) {
            const std::size_t from = (scan_after_pos > cut) ? scan_after_pos : cut;
            scan_whole_after(log, from, expected_seq, whole_later, later_max);
        }
        // A whole batch after the break is damage inside what was written, not a torn tail at EOF.
        const bool hole = !torn_tail_frame &&
                          (whole_later > 0 || seq_gap_error || mid_payload_trailing_bytes);
        // The floor names bytes this open will not keep. Drop it before the truncate, or the next open
        // treats the kept prefix as a missing committed span.
        auto retire_floor_past = [&](std::uint64_t keep) -> Status {
            if (read_only_ || !has_floor_) return Status::ok();
            if (verified_floor && floor_bytes <= keep) return Status::ok();
            Status rm = fs_.remove(floor_path_);
            if (!rm.is_ok()) return rm;
            Status sd = fs_.sync_dir(dir_);
            if (!sd.is_ok()) return sd;
            has_floor_ = false;
            floor_seq = 0;
            floor_bytes = 0;
            return Status::ok();
        };

        // The last frame the floor names is present, and its payload CRC failed. The aside file is
        // durable before the floor or the log changes. Cutting the log first would leave it shorter than the floor.
        const bool committed_damaged_tail =
            !read_only_ && fault_ != Fault::IgnoreMidCorrupt && floor_bytes > 0 && !verified_floor &&
            damaged_frame_end > cut && damaged_frame_end == floor_bytes && !mid_payload_trailing_bytes &&
            !seq_gap_error && whole_later == 0 && break_seq_known;
        if (committed_damaged_tail) {
            const std::string name = aside_log_name(names, static_cast<std::uint64_t>(cut));
            const std::uint64_t cut_bytes = static_cast<std::uint64_t>(damaged_frame_end - cut);
            const std::string sentence = committed_tail_notice(dir_, name, cut_bytes, break_seq);
            Status saved =
                keep_log_aside(name, ByteSpan(log.data() + cut, static_cast<std::size_t>(cut_bytes)), sentence, out);
            if (!saved.is_ok()) return saved;
            Status retired = retire_floor_past(static_cast<std::uint64_t>(cut));
            if (!retired.is_ok()) return retired;
            if (fault_ != Fault::NoTruncate && has_name(names, "log")) {
                Status tr = fs_.truncate_and_sync(path("log"), cut);
                if (!tr.is_ok()) return tr;
            }
            log.resize(cut);
        } else if (!verified_floor && !(hole && fault_ != Fault::IgnoreMidCorrupt)) {
            // A floor we never reached is still a missing committed span, unless that span is the hole
            // kept aside below (the floor is retired before the log is cut).
            return Status::failed("journal " + dir_ + ": mid-log corruption or missing committed batch at byte offset " +
                                  std::to_string(cut) + " before validating committed seq " +
                                  std::to_string(floor_seq) + " (" + break_reason + "; " +
                                  std::to_string(whole_later) + " intact batch(es) found later up to seq " +
                                  std::to_string(later_max) + "); restore from backup");
        } else {

            // Interrupted compaction: the snapshot already holds every record, and the old log still ends on that seq.
            const bool covered = (out.snapshot_seq > 0) && (expected_seq < out.snapshot_seq) &&
                                 log_covered_by_snapshot(log, cut, out.snapshot_seq);
            if (covered && fault_ != Fault::IgnoreMidCorrupt) {
                if (!read_only_) {
                    const std::string name = aside_log_name(names, 0);
                    const std::string sentence =
                        damage_notice(dir_, name, whole_later, log.size(), break_seq_known, break_seq, out.snapshot_seq, true);
                    Status saved = keep_log_aside(name, ByteSpan(log.data(), log.size()), sentence, out);
                    if (!saved.is_ok()) return saved;
                    Status retired = retire_floor_past(0);
                    if (!retired.is_ok()) return retired;
                    Status wn = fs_.write_new(path("log.new"), {});
                    if (!wn.is_ok()) return wn;
                    Status rn = fs_.rename(path("log.new"), path("log"));
                    if (!rn.is_ok()) return rn;
                    Status sd = fs_.sync_dir(dir_);
                    if (!sd.is_ok()) return sd;
                }
                out.recovered_from_covered_snapshot = true;
                parsed_batches.clear();
                log.clear();
            } else {
                const bool short_of_snapshot = !parsed_batches.empty() && parsed_batches.back().seq < out.snapshot_seq;
                const bool mid_corrupt = hole || short_of_snapshot;
                if (mid_corrupt && fault_ != Fault::IgnoreMidCorrupt) {
                    // The intact prefix ends before the snapshot and this is not the covered-compaction log.
                    // Refuse without writing: a later good open must still see these bytes.
                    if (short_of_snapshot || !hole || read_only_) {
                        if (short_of_snapshot) {
                            return Status::failed("journal " + dir_ + ": log ends at seq " +
                                                  std::to_string(parsed_batches.back().seq) +
                                                  " before snapshot seq " + std::to_string(out.snapshot_seq) +
                                                  "; restore store from backup");
                        }
                        return Status::failed("journal " + dir_ + ": mid-log corruption at byte offset " +
                                              std::to_string(cut) + " (" + break_reason + "; " +
                                              std::to_string(whole_later) + " intact batch(es) found later up to seq " +
                                              std::to_string(later_max) +
                                              "). Refusing destructive open — restore from backup or inspect log before recovery");
                    }
                    const std::string name = aside_log_name(names, static_cast<std::uint64_t>(cut));
                    const std::uint64_t to_seq = later_max != 0 ? later_max : break_seq;
                    const std::string sentence = damage_notice(dir_, name, whole_later, log.size() - cut, break_seq_known,
                                                               break_seq, to_seq, false);
                    Status saved = keep_log_aside(name, ByteSpan(log.data() + cut, log.size() - cut), sentence, out);
                    if (!saved.is_ok()) return saved;
                    Status retired = retire_floor_past(static_cast<std::uint64_t>(cut));
                    if (!retired.is_ok()) return retired;
                    if (fault_ != Fault::NoTruncate && has_name(names, "log")) {
                        Status tr = fs_.truncate_and_sync(path("log"), cut);
                        if (!tr.is_ok()) return tr;
                    }
                    log.resize(cut);
                } else {
                    // Partial / torn tail at EOF (power loss during uncommitted write): truncate cleanly to `cut`.
                    out.truncated_tail_bytes = log.size() - cut;
                    if (!read_only_ && fault_ != Fault::NoTruncate) {
                        if (has_name(names, "log")) {
                            Status tr = fs_.truncate_and_sync(path("log"), cut);
                            if (!tr.is_ok()) {
                                return tr;
                            }
                        }
                    }
                    log.resize(cut);
                }
            }
        }
    }
    if (!parsed_batches.empty() && parsed_batches.back().seq < out.snapshot_seq && !out.recovered_from_covered_snapshot &&
        fault_ != Fault::IgnoreMidCorrupt) {
        return Status::failed("journal " + dir_ + ": log ends at seq " +
                              std::to_string(parsed_batches.back().seq) +
                              " before snapshot seq " + std::to_string(out.snapshot_seq) +
                              "; restore store from backup");
    }

    // Verify contiguity between snapshot and first kept batch after snapshot.
    std::uint64_t first_after_snap = 0;
    for (const auto& b : parsed_batches) {
        if (b.seq > out.snapshot_seq) {
            if (first_after_snap == 0) {
                first_after_snap = b.seq;
            }
            out.batches.push_back(b);
        }
    }
    if (first_after_snap != 0 && first_after_snap != out.snapshot_seq + 1) {
        return Status::failed("journal " + dir_ + ": missing committed batch(es) " +
                              std::to_string(out.snapshot_seq + 1) + ".." +
                              std::to_string(first_after_snap - 1) + " after snapshot seq " +
                              std::to_string(out.snapshot_seq) + "; restore store from backup");
    }

    last_seq_ = out.batches.empty() ? out.snapshot_seq : out.batches.back().seq;
    durable_seq_ = last_seq_;

    if (!read_only_) {
        std::uint64_t opened_size = 0;
        Status oa = fs_.open_append(path("log"), log_, &opened_size);
        if (!oa.is_ok()) {
            return oa;
        }
        Status sd = fs_.sync_dir(dir_);
        if (!sd.is_ok()) {
            return sd;
        }
        log_bytes_ = opened_size;
        durable_bytes_ = opened_size;
    } else {
        log_bytes_ = log.size();
        durable_bytes_ = log.size();
    }

    needs_floor_ = !read_only_ && fault_ == Fault::None && !out.batches.empty() &&
                   last_seq_ > floor_seq;
    open_ = true;
    return Status::ok();
}

Status Journal::protect_recovered_log() {
    if (!needs_floor_) return Status::ok();
    Status size = check_log_size();
    if (!size.is_ok()) return size;
    Status published = publish_floor(durable_seq_, durable_bytes_);
    // At open no commit is in flight: the recovered batches are already in memory, so this is a plain failure.
    if (published.code() == Status::Code::Uncertain) return Status::failed(published.message());
    return published;
}

Status Journal::publish_floor(std::uint64_t seq, std::uint64_t bytes) {
    // Flush both files before publishing the floor. If publication may
    // have succeeded, keep the synced log so either floor is safe on reopen.
    std::array<std::uint8_t, kFloorBytes> floor{};
    put_u32(floor.data(), kFloorMagic);
    put_u64(floor.data() + 4, seq);
    put_u64(floor.data() + 12, bytes);
    put_u32(floor.data() + 20, crc32c(ByteSpan(floor.data(), 20)));
    Status wf = fs_.sync_with_new_file(*log_, floor_tmp_path_, floor);
    if (!wf.is_ok()) return wf;
    Status rf = fs_.rename(floor_tmp_path_, floor_path_);
    if (!rf.is_ok()) return rf;
    Status sd = fs_.sync_dir(dir_);
    if (!sd.is_ok()) {
        failed_ = true;
        log_.reset();
        return Status::uncertain(sd.message() + "; commit outcome uncertain, reopen store before writing");
    }
    has_floor_ = true;
    needs_floor_ = false;
    return Status::ok();
}

Status Journal::commit_batch(std::uint64_t seq, std::uint16_t min_reader_major, std::uint32_t op_count,
                             ByteSpan payload) {
    Status cw = check_writable();
    if (!cw.is_ok()) {
        return cw;
    }
    if (seq != last_seq_ + 1) {
        return Status::refused("journal commit_batch seq " + std::to_string(seq) +
                               " out of order (expected " + std::to_string(last_seq_ + 1) + ")");
    }
    if (payload.size() > max_payload_) {
        return Status::refused("journal transaction payload (" + std::to_string(payload.size()) +
                               " bytes) exceeds limit (" + std::to_string(max_payload_) + ")");
    }

    Status size = check_log_size();
    if (!size.is_ok()) return size;
    Status ready = fs_.ready_to_commit();
    if (!ready.is_ok()) return ready;

    encode_batch_into(seq, min_reader_major, op_count, payload, batch_scratch_);
    if (fault_ == Fault::SplitWrite) {
        // Test-only fault: write half and sync only if undamaged (models broken non-atomic multi-write).
        const std::size_t half = batch_scratch_.size() / 2;
        Status w1 = log_->append(ByteSpan(batch_scratch_.data(), half));
        if (!w1.is_ok()) return fail_unsynced(w1);
        Status w2 = log_->append(ByteSpan(batch_scratch_.data() + half, batch_scratch_.size() - half));
        if (!w2.is_ok()) return fail_unsynced(w2);
    } else {
        Status wr = log_->append(batch_scratch_);
        if (!wr.is_ok()) {
            return fail_unsynced(wr);
        }
    }

    if (fault_ != Fault::NoSync) {
        Status published = publish_floor(seq, log_bytes_ + batch_scratch_.size());
        if (!published.is_ok()) return failed_ ? published : fail_unsynced(published);
    }

    last_seq_ = seq;
    durable_seq_ = seq;
    log_bytes_ += batch_scratch_.size();
    durable_bytes_ = log_bytes_;
    return Status::ok();
}

Status Journal::compact(std::uint64_t seq, std::uint16_t min_reader_major,
                        ByteSpan payload) {
    Status cw = check_writable();
    if (!cw.is_ok()) {
        return cw;
    }
    // A payload given whole is opaque here (its counts are the caller's): it is written as SNA2 or refused.
    if (payload.size() > max_payload_) {
        return Status::refused("snapshot payload (" + std::to_string(payload.size()) +
                               " bytes) exceeds limit (" + std::to_string(max_payload_) + ")");
    }
    return compact_streamed(seq, min_reader_major, payload.size(), crc32c(payload), false,
                            [payload](const PieceSink& sink) { return payload.empty() ? Status::ok() : sink(payload); });
}

Status Journal::compact_streamed(std::uint64_t seq, std::uint16_t min_reader_major, std::uint64_t payload_bytes,
                                 std::uint32_t payload_crc, bool wide, const PieceProducer& produce) {
    Status cw = check_writable();
    if (!cw.is_ok()) {
        return cw;
    }
    if (seq != durable_seq_) {
        return Status::refused("journal " + dir_ + ": snapshot must match the durable sequence");
    }
    Status size = check_log_size();
    if (!size.is_ok()) return size;
    Status ready = fs_.ready_to_commit();
    if (!ready.is_ok()) return ready;

    const bool sna3 = wide || payload_bytes > max_payload_;
    const Bytes header = encode_snapshot_header(min_reader_major, seq, payload_bytes, payload_crc, sna3);
    Status wn = fs_.write_new_streamed(path("snapshot.tmp"), [&](const PieceSink& sink) {
        Status wh = sink(header);
        if (!wh.is_ok()) return wh;
        std::uint64_t given = 0;
        std::uint32_t crc = 0;
        Status made = produce([&](ByteSpan piece) {
            given += piece.size();
            if (given > payload_bytes) {
                return Status::failed("journal " + dir_ + ": snapshot payload is longer than the " +
                                      std::to_string(payload_bytes) + " bytes measured");
            }
            crc = crc32c(piece, crc);
            return sink(piece);
        });
        if (!made.is_ok()) return made;
        if (given != payload_bytes || crc != payload_crc) {
            // The payload differs from the pass that measured it: never published.
            return Status::failed("journal " + dir_ + ": snapshot payload changed while written (" +
                                  std::to_string(given) + " of " + std::to_string(payload_bytes) + " bytes)");
        }
        return Status::ok();
    });
    if (!wn.is_ok()) {
        (void)fs_.remove(path("snapshot.tmp"));
        return wn;
    }
    Status rn = fs_.rename(path("snapshot.tmp"), path("snapshot"));
    if (!rn.is_ok()) {
        (void)fs_.remove(path("snapshot.tmp"));
        return rn;
    }
    Status sd1 = fs_.sync_dir(dir_);
    if (!sd1.is_ok()) {
        return sd1;
    }

    // Only the durable snapshot can supersede the old committed prefix.
    // The directory sync after log replacement also persists this unlink.
    if (has_floor_) {
        Status removed = fs_.remove(floor_path_);
        if (!removed.is_ok()) return removed;
        has_floor_ = false;
    }
    Status ln = fs_.write_new(path("log.new"), {});
    if (!ln.is_ok()) {
        (void)fs_.remove(path("log.new"));
        return ln;
    }
    log_.reset();
    Status rl = fs_.rename(path("log.new"), path("log"));
    if (!rl.is_ok()) {
        failed_ = true;
        return rl;
    }
    Status sd2 = fs_.sync_dir(dir_);
    if (!sd2.is_ok()) {
        failed_ = true;
        return sd2;
    }
    std::uint64_t opened_size = 0;
    Status oa = fs_.open_append(path("log"), log_, &opened_size);
    if (!oa.is_ok()) {
        failed_ = true;
        return oa;
    }
    log_bytes_ = opened_size;
    durable_bytes_ = opened_size;
    return Status::ok();
}

} // namespace nexus::app::store
