#include "journal.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>

namespace nexus::app::store {

namespace {

constexpr std::uint32_t kBatchMagic = 0x32425854u;     // "TXB2"
constexpr std::uint32_t kSnapshotMagic = 0x32414E53u;  // "SNA2"
constexpr std::uint32_t kSnapshot3Magic = 0x33414E53u; // "SNA3"
constexpr std::size_t kSnapshotPieceBytes = 1u << 20;   // what is held of a snapshot at once, reading or writing
constexpr std::uint32_t kFloorMagic = 0x31464C4Au;     // "JLF1"
constexpr std::size_t kFloorBytes = 24;
// Past this many numbers when it is not known how many were lost.
constexpr std::uint64_t kUnsureGap = std::uint64_t{1} << 20;
constexpr const char* kAsideNote = "aside-note-";   // not told to anybody yet
constexpr const char* kAsideTold = "aside-told-";
constexpr const char* kAsideTmp = "aside.tmp";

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

// Written by a later build in a form this one does not know, and not a damaged one of ours: with our own digit in its magic
// ('TXB2', 'JLF1') its checksum would be right if only that digit had been hit.
bool newer_magic(ByteSpan head, const char* ours, std::size_t summed) {
    if (head.size() < summed + 4 || !std::equal(ours, ours + 3, head.begin())) return false;
    const char digit = static_cast<char>(head[3]);
    if (digit <= ours[3] || digit >= 0x7F) return false;
    Bytes as_ours(head.begin(), head.begin() + static_cast<std::ptrdiff_t>(summed));
    as_ours[3] = static_cast<std::uint8_t>(ours[3]);
    return crc32c(as_ours) != get_u32(head.data() + summed);
}

// A whole header of ours that says a later build's format, or that a later one is needed to read it.
bool newer_header(const std::uint8_t* p, std::uint16_t reader_major) {
    return get_u32(p) == kBatchMagic && crc32c(ByteSpan(p, 28)) == get_u32(p + 28) &&
           (get_u16(p + 4) > Journal::kFormatMajor || get_u16(p + 6) > reader_major);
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
                      std::uint16_t reader_major, std::size_t& whole_count, std::uint64_t& max_seq, bool& newer) {
    whole_count = 0;
    max_seq = 0;
    newer = false;
    for (std::size_t at = from; at <= log.size() && log.size() - at >= Journal::kBatchHeaderBytes; ++at) {
        if (newer_header(log.data() + at, reader_major)) newer = true;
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

// The first of base, base.1, base.2, ... whose file is not there, or already holds `bytes` (there = true): an open that
// was cut short has kept them, and one tried again every few seconds must not fill the disk.
Status name_for(Fs& fs, const std::string& dir, const std::vector<std::string>& names, const std::string& base,
                ByteSpan bytes, std::string& name, bool& there) {
    there = false;
    for (int i = 0;; ++i) {
        name = i == 0 ? base : base + "." + std::to_string(i);
        if (!has_name(names, name.c_str())) return Status::ok();
        Bytes held;
        Status rs = fs.read_whole(dir + "/" + name, held);
        if (!rs.is_ok()) continue;
        if (held.size() == bytes.size() && std::equal(held.begin(), held.end(), bytes.begin())) {
            there = true;
            return Status::ok();
        }
    }
}

std::array<std::uint8_t, kFloorBytes> encode_floor(std::uint64_t seq, std::uint64_t bytes) {
    std::array<std::uint8_t, kFloorBytes> floor{};
    put_u32(floor.data(), kFloorMagic);
    put_u64(floor.data() + 4, seq);
    put_u64(floor.data() + 12, bytes);
    put_u32(floor.data() + 20, crc32c(ByteSpan(floor.data(), 20)));
    return floor;
}

std::string seq_range(std::uint64_t from, std::uint64_t to) {
    return to > from ? "seq " + std::to_string(from) + " to seq " + std::to_string(to) : "seq " + std::to_string(from);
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
    if (!open_ || cut_to_) {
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

Status Journal::newer_build(const char* file) const {
    return Status::refused("journal " + dir_ + ": " + path(file) + " was written by a newer build; nothing was changed: roll forward "
                           "to a build that reads it, and do not restore an old backup");
}

Status Journal::damaged_snapshot(const std::string& dir, const std::string& detail) {
    // No earlier snapshot is kept under another name this journal writes (there is no snapshot.prev).
    return Status::failed("journal " + dir + ": the snapshot is damaged (" + detail +
                          "; this is the data, not the build); restore the store directory " + dir +
                          " from a backup");
}

// The name is there only once the file is whole: a full disk or a power cut leaves no half copy under it, and what the disk
// had room for is given back, or each try would take what a person frees.
Status Journal::write_whole(const std::string& name, ByteSpan bytes) {
    Status done = fs_.write_new(path(kAsideTmp), bytes);
    if (done.is_ok()) done = fs_.rename(path(kAsideTmp), path(name.c_str()));
    if (!done.is_ok()) (void)fs_.remove(path(kAsideTmp));
    return done;
}

// Both files are whole and named on the disk before this returns: only then may the caller cut the log. The note is what
// the next open still says when this one ends before anybody was told (notice_told).
Status Journal::keep_aside(const std::vector<std::string>& names, std::uint64_t offset, ByteSpan bytes,
                           const std::string& what) {
    const auto left = [&](const Status& why) {
        return Status::failed("journal " + dir_ + ": the log is damaged and " + std::to_string(bytes.size()) +
                              " bytes of it could not be kept aside (" + why.message() +
                              "), so the log was left as it is; free the disk, then start the server again");
    };
    std::string sentence = "nexus-server: store " + dir_ + ": DAMAGED: " + what;
    std::string name;
    bool there = false;
    if (!bytes.empty()) {
        Status named = name_for(fs_, dir_, names, "aside-log-" + std::to_string(offset), bytes, name, there);
        if (named.is_ok() && !there) named = write_whole(name, bytes);
        if (!named.is_ok()) return left(named);
        sentence += "; " + std::to_string(bytes.size()) + " bytes are kept in " + path(name.c_str());
    }
    if (what.empty()) return bytes.empty() ? Status::ok() : fs_.sync_dir(dir_);
    const ByteSpan said(reinterpret_cast<const std::uint8_t*>(sentence.data()), sentence.size());
    Status noted = name_for(fs_, dir_, names, kAsideNote + std::to_string(offset), said, name, there);
    if (noted.is_ok() && !there) noted = write_whole(name, said);
    if (noted.is_ok()) noted = fs_.sync_dir(dir_);
    return noted.is_ok() ? noted : left(noted);
}

Status Journal::read_notes(Recovery& out) {
    std::vector<std::string> names;
    Status s = fs_.list(dir_, names);
    if (!s.is_ok()) return s;
    std::sort(names.begin(), names.end());
    for (const std::string& name : names) {
        if (name.rfind(kAsideNote, 0) != 0) continue;
        Bytes said;
        Status rs = fs_.read_whole(path(name.c_str()), said);
        // A note that cannot be read is still said: what it told of happened.
        std::string line = rs.is_ok() ? std::string(said.begin(), said.end())
                                      : "nexus-server: store " + dir_ + ": DAMAGED: see " + path(name.c_str());
        if (!line.empty()) out.notice += (out.notice.empty() ? "" : "\n") + line;
        notes_.push_back(name);
    }
    return Status::ok();
}

Status Journal::notice_told() {
    if (notes_.empty()) return Status::ok();
    std::vector<std::string> names;
    Status s = fs_.list(dir_, names);
    if (!s.is_ok()) return s;
    for (const std::string& note : notes_) {
        std::string told = kAsideTold + note.substr(std::string(kAsideNote).size());
        while (has_name(names, told.c_str())) told += "+";
        if (Status rn = fs_.rename(path(note.c_str()), path(told.c_str())); !rn.is_ok()) return rn;
        names.push_back(told);
    }
    notes_.clear();
    return fs_.sync_dir(dir_);
}

Status Journal::open(std::uint16_t reader_major, bool read_only, Recovery& out) {
    out = Recovery{};
    log_.reset();
    open_ = false;
    read_only_ = read_only;
    failed_ = false;
    notes_.clear();
    snapshot_bytes_ = 0;
    floor_bad_ = false;
    cut_to_.reset();
    last_seq_ = durable_seq_ = log_bytes_ = durable_bytes_ = 0;

    std::vector<std::string> names;
    Status s = fs_.list(dir_, names);
    if (!s.is_ok()) {
        return s;
    }

    if (!read_only_) {
        bool removed_tmp = false;
        for (const char* tmp : {"snapshot.tmp", "log.new", "log.floor.tmp", kAsideTmp}) {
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

    // A file the list leaves out is asked for by its name before the store is taken to have none: without its snapshot a
    // store would open as a new one, and the next snapshot would take the old one's place.
    for (const char* own : {"snapshot", "log", "log.floor"}) {
        if (has_name(names, own)) continue;
        std::unique_ptr<ReadFile> there;
        const Status asked = fs_.open_read(path(own), there);
        if (asked.is_ok()) names.emplace_back(own);
        else if (asked.code() != Status::Code::NotFound) return asked;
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
        snapshot_bytes_ = file_bytes;
    }

    // A durable snapshot replaces all history through its sequence, even if
    // compaction crashed before replacing the old log.
    std::uint64_t floor_seq = 0;
    std::uint64_t floor_bytes = 0;
    bool floor_unreadable = false;
    has_floor_ = has_name(names, "log.floor");
    if (has_floor_ && fault_ != Fault::IgnoreMidCorrupt) {
        Bytes floor;
        Status rf = fs_.read_whole(floor_path_, floor);
        if (!rf.is_ok()) return rf;
        if (newer_magic(floor, "JLF1", 20)) return newer_build("log.floor");
        if (floor.size() != kFloorBytes || get_u32(floor.data()) != kFloorMagic ||
            get_u32(floor.data() + 20) != crc32c(ByteSpan(floor.data(), 20)) ||
            get_u64(floor.data() + 4) == 0 || get_u64(floor.data() + 12) < kBatchHeaderBytes) {
            if (read_only_) return Status::failed("journal " + dir_ + ": corrupt committed log floor; restore from backup");
            floor_unreadable = true;
        } else if (get_u64(floor.data() + 4) > out.snapshot_seq) {
            floor_seq = get_u64(floor.data() + 4);
            floor_bytes = get_u64(floor.data() + 12);
        }
    }

    floor_bad_ = floor_unreadable;

    // 2. Scan and verify TXB2 transaction batches in `log`.
    Bytes log;
    if (has_name(names, "log")) {
        Status rl = fs_.read_whole(path("log"), log);
        if (!rl.is_ok()) {
            return rl;
        }
    }

    if (read_only_ && log.size() < floor_bytes) {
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
    std::uint64_t break_seq = 0;    // of the batch the scan stopped at, when its header is whole
    std::size_t scan_after_pos = 0;

    while (log.size() - pos >= kBatchHeaderBytes) {
        const std::uint8_t* at = log.data() + pos;
        if (newer_magic(ByteSpan(at, kBatchHeaderBytes), "TXB2", 28) || (newer_header(at, reader_major) && fault_ != Fault::AcceptBadMajor)) {
            return newer_build("log");
        }
        const ParsedHeader bh = parse_header(at, kBatchMagic);
        if (!bh.header_ok) {
            break_reason = "corrupt batch header/CRC";
            break;
        }
        break_seq = bh.seq;
        if (bh.seq == 0 || (expected_seq != 0 && bh.seq != expected_seq + 1)) {
            break_reason = "sequence gap (expected seq " +
                           std::to_string(expected_seq == 0 ? 1 : expected_seq + 1) +
                           ", got " + std::to_string(bh.seq) + ")";
            seq_gap_error = true;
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
            const std::size_t frame_end = pos + kBatchHeaderBytes + bh.payload_bytes;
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
    const std::uint64_t kept_seq = expected_seq;    // the last batch of the whole prefix; 0 when there is none
    std::size_t whole_later = 0;
    std::uint64_t later_max = 0;
    if (cut < log.size() && !torn_tail_frame) {
        bool newer = false;
        scan_whole_after(log, std::max(scan_after_pos, cut), expected_seq, reader_major, whole_later, later_max, newer);
        if (newer && fault_ != Fault::AcceptBadMajor) return newer_build("log");
    }
    // A whole batch after the break is damage inside what was written, not a torn tail at EOF.
    const bool hole = cut < log.size() && !torn_tail_frame && (whole_later > 0 || seq_gap_error || mid_payload_trailing_bytes);
    const std::uint64_t first_kept = parsed_batches.empty() ? 0 : parsed_batches.front().seq;
    // The prefix does not reach the snapshot, or begins after what follows it: it is no continuation of the snapshot.
    const bool apart = first_kept != 0 && (kept_seq < out.snapshot_seq || first_kept > out.snapshot_seq + 1);
    // A store that has saved anything has a floor. With none, and nothing to read in the log, this is a very first write that was
    // cut short, which its header or its size tells, or a store whose floor went too: with no header to read, what is there is
    // kept, and it is said.
    // A header that was read and tells of a later change is no first write: changes came before it, and they are not there.
    const bool unread = !has_floor_ && out.snapshot_seq == 0 && kept_seq == 0 && log.size() >= kBatchHeaderBytes &&
                        break_seq != 1 && !hole;
    const bool no_floor = unread && break_seq == 0;
    const bool damaged = !verified_floor || floor_unreadable || hole || apart || unread;
    if (damaged && fault_ != Fault::IgnoreMidCorrupt) {
        if (read_only_) {
            return Status::failed("journal " + dir_ + ": mid-log corruption or missing committed batch at byte offset " +
                                  std::to_string(cut) + " before validating committed seq " + std::to_string(floor_seq) +
                                  " (" + break_reason + "; " + std::to_string(whole_later) +
                                  " intact batch(es) found later up to seq " + std::to_string(later_max) +
                                  "). Refusing destructive open; a server that opens the store keeps the damaged part aside");
        }
        const std::size_t keep = apart ? 0 : cut;
        const std::uint64_t goes_on = std::max(out.snapshot_seq, apart ? 0 : kept_seq);
        // An empty store is never made of a full one: with nothing before the damage a person decides, and nothing is written.
        if (goes_on == 0 && !no_floor) {
            return Status::failed("journal " + dir_ + ": nothing in " + path("log") + " can be read from its first change on, and " +
                                  path("snapshot") + " is not there; nothing was changed (this is the data, not the build); "
                                  "restore the store directory " + dir_ + " from a backup, or move it away to start with an empty one");
        }
        // The highest number a saved change is known to have had. A header that was read tells of its own.
        const std::uint64_t highest = std::max({goes_on, kept_seq, later_max, break_seq, floor_seq});
        const ByteSpan cut_off(log.data() + keep, log.size() - keep);
        // The floor counts the bytes otherwise, though its change is there: a log put back by hand, say, and what was saved
        // after it was copied is gone.
        // A change in the log that the snapshot has too: the log was never emptied after that snapshot, and so nothing was saved
        // after it. Then a floor that cannot be read leaves nothing open.
        const auto older = [&](std::uint64_t seq) { return seq != 0 && seq <= out.snapshot_seq; };
        const bool before_snapshot = highest <= out.snapshot_seq && (older(first_kept) || older(later_max) || older(break_seq));
        const bool unsure = (floor_unreadable && !before_snapshot) || no_floor || (highest == goes_on && !verified_floor);
        if (highest > goes_on || unsure) {
            const std::uint64_t number = highest + (unsure ? kUnsureGap : 1);
            const std::string after = goes_on == 0 ? ", and the store begins empty, at seq " + std::to_string(number)
                                                   : ", and the store goes on from seq " + std::to_string(goes_on) +
                                                         ", numbered from " + std::to_string(number);
            std::string what = "saved changes " + seq_range(goes_on + 1, highest) + " could not be read and are not in use" + after +
                               (cut_off.empty() ? "; the log is shorter than what was saved, so nothing is left of them" : "");
            if (no_floor) what = "nothing in the log can be read, and nothing tells whether it was saved" + after;
            else if (highest <= goes_on) what = "the end of the log could not be checked, so changes saved last may be missing" + after;
            else if (unsure) what += "; changes saved after them may be missing too";
            // Aside and noted first. Then the store takes a snapshot past every number that was lost (Recovery::restart_seq),
            // and only that lets the log go: a stop before it finds the damage again, and one after it needs none of the log.
            Status saved = keep_aside(names, keep, cut_off, what);
            if (!saved.is_ok()) return saved;
            out.restart_seq = number;
        } else {
            // All of it is in the snapshot: kept, and nobody needs to be told.
            Status saved = keep_aside(names, keep, cut_off, {});
            if (!saved.is_ok()) return saved;
            std::fprintf(stderr, "nexus-server: store %s: the log was damaged inside changes its snapshot already holds; nothing was lost\n",
                         dir_.c_str());
            out.recovered_from_covered_snapshot = true;
            // The snapshot has the good part too, unless that goes on past it.
            if (fault_ != Fault::NoTruncate) cut_to_ = kept_seq > out.snapshot_seq && !apart ? keep : 0;
        }
        if (apart) parsed_batches.clear();
    } else if (kept_seq != 0 && kept_seq <= out.snapshot_seq && !read_only_ && fault_ == Fault::None) {
        // Whole, and all of it in the snapshot: the power went before a snapshot emptied it. It goes before anything is saved, or
        // what is saved next would stand behind it, and damage to what nobody needs would take that along.
        out.truncated_tail_bytes = log.size() - cut;
        cut_to_ = 0;
        parsed_batches.clear();
    } else if (cut < log.size()) {
        // Torn tail at EOF (power loss during a write nobody was told of): it goes, cleanly at `cut`.
        out.truncated_tail_bytes = log.size() - cut;
        if (!read_only_ && fault_ != Fault::NoTruncate) cut_to_ = cut;
        else log.resize(cut);
    }

    // Verify contiguity between snapshot and first kept batch after snapshot.
    std::uint64_t first_after_snap = 0;
    for (auto& b : parsed_batches) {
        if (b.seq > out.snapshot_seq) {
            if (first_after_snap == 0) {
                first_after_snap = b.seq;
            }
            // Transfer the verified payload. Copying here would hold a third journal's worth of bytes.
            out.batches.push_back(std::move(b));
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

    if (!read_only_) {
        Status noted = read_notes(out);
        if (!noted.is_ok()) return noted;
    }
    needs_floor_ = !read_only_ && fault_ == Fault::None && !out.batches.empty() &&
                   last_seq_ > floor_seq && out.restart_seq == 0;
    open_ = true;
    return Status::ok();
}

Status Journal::protect_recovered_log() {
    if (cut_to_) {
        // Only here: `open` has synced the directory, and with it the snapshot's name, and Store has read what the snapshot holds.
        const std::uint64_t keep = *cut_to_;
        Status size = check_log_size();
        if (!size.is_ok()) return size;
        if (floor_bad_ && keep == 0) {
            const Status renewed = renew_floor(durable_seq_);
            if (!renewed.is_ok()) return renewed;
        }
        const Status cut = keep == 0 ? empty_log() : cut_log(keep);
        if (!cut.is_ok()) return cut;
        cut_to_.reset();
    }
    if (!needs_floor_) return Status::ok();
    Status size = check_log_size();
    if (!size.is_ok()) return size;
    Status published = publish_floor(durable_seq_, durable_bytes_);
    // At open no commit is in flight: the recovered batches are already in memory, so this is a plain failure.
    if (published.code() == Status::Code::Uncertain) return Status::failed(published.message());
    return published;
}

void Journal::restart_at(std::uint64_t seq) { last_seq_ = durable_seq_ = seq; }

Status Journal::publish_floor(std::uint64_t seq, std::uint64_t bytes) {
    // Flush both files before publishing the floor. If publication may
    // have succeeded, keep the synced log so either floor is safe on reopen.
    const auto floor = encode_floor(seq, bytes);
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
    Status room = log_->check_disk_headroom(kBatchHeaderBytes + payload.size(), kFloorBytes);
    if (!room.is_ok()) {
        // Some store callers stage changes in memory before asking us to commit.
        // Stop serving so they cannot act on a change that never reached the journal.
        failed_ = true;
        const auto why = room.message() + " You must reopen the store before accepting more writes.";
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return Status::failed(why);
    }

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
    return compact_streamed(seq, min_reader_major, payload.size(), crc32c(payload), false, /*automatic=*/false,
                            [payload](const PieceSink& sink) { return payload.empty() ? Status::ok() : sink(payload); });
}

Status Journal::compact_streamed(std::uint64_t seq, std::uint16_t min_reader_major, std::uint64_t payload_bytes,
                                 std::uint32_t payload_crc, bool wide, bool automatic,
                                 const PieceProducer& produce) {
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
    if (payload_bytes > std::numeric_limits<std::uint64_t>::max() - header.size()) {
        return Status::refused("snapshot size exceeds the journal's byte range");
    }
    // Free blocks can understate usable space (for example, purgeable APFS data).
    // Only an optional rotation may be skipped on that estimate. Recovery and
    // explicit snapshots must try the write and report its actual result.
    if (automatic) {
        Status room = log_->check_disk_headroom(header.size() + payload_bytes, floor_bad_ ? kFloorBytes : 1);
        if (!room.is_ok()) return room;
    }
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
    // The snapshot has its name, and from here on nothing may be saved behind what it has: whatever fails ends the saving, and
    // the next open finds which snapshot the disk has, and what to do with the log.
    const Status named = fs_.sync_dir(dir_);
    if (!named.is_ok()) return end_saving(named);

    snapshot_bytes_ = header.size() + payload_bytes;
    if (floor_bad_) {
        const Status renewed = renew_floor(seq);
        if (!renewed.is_ok()) return renewed;
    }
    // The floor stays: the snapshot supersedes it, and should the snapshot ever be gone, it is what tells this store, whose
    // log is empty now, from a new one.
    return empty_log();
}

// A floor that could not be read says nothing. The new one is on the disk before the log goes: with the bad one back beside an
// empty log the damage would be found, and told, again.
Status Journal::renew_floor(std::uint64_t seq) {
    Status made = fs_.write_new(floor_tmp_path_, encode_floor(seq, kBatchHeaderBytes));
    if (made.is_ok()) made = fs_.rename(floor_tmp_path_, floor_path_);
    if (made.is_ok()) made = fs_.sync_dir(dir_);
    else (void)fs_.remove(floor_tmp_path_);
    if (!made.is_ok()) return end_saving(made);
    has_floor_ = true;
    floor_bad_ = false;
    return Status::ok();
}

// The snapshot that has all of the log is on the disk under its name. A new, empty one takes the log's place; or, where none can
// be made or be given the name, the log is cut in its own file, which needs no room. A log that stays all the same ends the
// saving: nothing may stand behind what the snapshot has.
Status Journal::empty_log() {
    const Status made = fs_.write_new(path("log.new"), {});
    if (made.is_ok()) {
        log_.reset();
        if (fs_.rename(path("log.new"), path("log")).is_ok()) {
            const Status named = fs_.sync_dir(dir_);
            return named.is_ok() ? reopen_log(0) : end_saving(named);
        }
    }
    (void)fs_.remove(path("log.new"));
    return cut_log(0);
}

// Cuts the log in its own file. After a failure nobody knows what the disk has of it.
Status Journal::cut_log(std::uint64_t bytes) {
    log_.reset();
    const Status cut = fs_.truncate_and_sync(path("log"), bytes);
    return cut.is_ok() ? reopen_log(bytes) : end_saving(cut);
}

Status Journal::reopen_log(std::uint64_t bytes) {
    std::uint64_t is = 0;
    const Status opened = fs_.open_append(path("log"), log_, &is);
    if (!opened.is_ok()) return end_saving(opened);
    if (is != bytes) {
        return end_saving(Status::failed("journal " + dir_ + ": the log has " + std::to_string(is) + " bytes and not the " +
                                         std::to_string(bytes) + " it was cut to; reopen the store"));
    }
    log_bytes_ = durable_bytes_ = is;
    return Status::ok();
}

// Nothing more is saved until the store is opened again.
Status Journal::end_saving(Status why) {
    failed_ = true;
    log_.reset();
    return why;
}

} // namespace nexus::app::store
