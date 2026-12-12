#include "jobs/jobs.h"

#include <chrono>
#include <charconv>
#include <limits>
#include <sstream>

namespace nexus::app::jobs {

namespace {

class SystemClock : public Clock {
public:
    std::int64_t now_seconds() override {
        using namespace std::chrono;
        return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    }
};

std::string sanitize_field(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\n' || c == '\r' || c == '\t') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

}  // namespace

Clock& system_clock() {
    static SystemClock clock;
    return clock;
}

const char* audit_kind_name(AuditKind kind) {
    switch (kind) {
        case AuditKind::job_spawn: return "job_spawn";
        case AuditKind::job_exit: return "job_exit";
        case AuditKind::job_cancel: return "job_cancel";
        case AuditKind::job_adopt: return "job_adopt";
        case AuditKind::timer_post: return "timer_post";
        case AuditKind::timer_fire: return "timer_fire";
        case AuditKind::timer_cancel: return "timer_cancel";
        case AuditKind::own_declare: return "own_declare";
        case AuditKind::own_release: return "own_release";
        case AuditKind::reserve_acquire: return "reserve_acquire";
        case AuditKind::reserve_renew: return "reserve_renew";
        case AuditKind::reserve_release: return "reserve_release";
        case AuditKind::reserve_busy: return "reserve_busy";
        case AuditKind::reserve_set: return "reserve_set";
        case AuditKind::housekeep_step: return "housekeep_step";
        case AuditKind::capability_refused: return "capability_refused";
        case AuditKind::ended_notice: return "ended_notice";
        case AuditKind::engine_restart: return "engine_restart";
    }
    return "unknown";
}

std::uint64_t AuditSink::highest_sequence() const {
    std::uint64_t high = 0;
    for (const AuditRecord& row : all()) {
        if (row.seq > high && row.seq < std::numeric_limits<std::uint64_t>::max()) high = row.seq;
    }
    return high;
}

Status MemoryAuditSink::append(const AuditRecord& record) {
    if (!records_.empty() && record.seq <= records_.back().seq) {
        return Status{Code::invalid, 0, "audit: non-monotonic sequence"};
    }
    records_.push_back(record);
    return Status{};
}

bool audit_kind_from_name(const std::string& name, AuditKind& out) {
    static constexpr AuditKind kAll[] = {
        AuditKind::job_spawn, AuditKind::job_exit, AuditKind::job_cancel, AuditKind::job_adopt,
        AuditKind::timer_post, AuditKind::timer_fire, AuditKind::timer_cancel,
        AuditKind::own_declare, AuditKind::own_release,
        AuditKind::reserve_acquire, AuditKind::reserve_renew, AuditKind::reserve_release,
        AuditKind::reserve_busy, AuditKind::reserve_set,
        AuditKind::housekeep_step, AuditKind::capability_refused,
        AuditKind::ended_notice, AuditKind::engine_restart,
    };
    for (AuditKind k : kAll) {
        if (name == audit_kind_name(k)) {
            out = k;
            return true;
        }
    }
    return false;
}

FileAuditSink::FileAuditSink(std::string path, Writer writer) : path_(std::move(path)), writer_(writer) {
    std::string raw;
    Status s = core::platform::read_owned_file(path_, raw);
    if (!s.ok()) {
        if (s.code != Code::not_found) load_status_ = s;
        return;
    }
    std::istringstream in(std::move(raw));
    std::string line;
    std::size_t skipped = 0;
    std::size_t tail_bytes = 0;
    while (std::getline(in, line)) {
        // The terminating LF commits a row. Even six parseable columns can be
        // a partial write. Count raw bytes before stripping CR or skipping rows.
        if (in.eof()) {
            tail_bytes = line.size();
            repair_tail_ = true;
            break;
        }
        complete_bytes_ += line.size() + 1;
        ++skipped;
        if (line.empty()) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> cols;
        std::size_t pos = 0;
        while (cols.size() < 6) {
            const std::size_t tab = line.find('\t', pos);
            if (tab == std::string::npos) break;
            cols.push_back(line.substr(pos, tab - pos));
            pos = tab + 1;
        }
        cols.push_back(line.substr(pos));
        AuditRecord rec;
        const auto seq = std::from_chars(cols[0].data(), cols[0].data() + cols[0].size(), rec.seq);
        if (seq.ec != std::errc{} || seq.ptr != cols[0].data() + cols[0].size() ||
            rec.seq == 0 || rec.seq == std::numeric_limits<std::uint64_t>::max()) continue;
        // Reserve a numeric sequence before validating the rest of the row.
        // Its bytes stay in the file even when its fields cannot be replayed.
        if (rec.seq > highest_sequence_) highest_sequence_ = rec.seq;
        if (cols.size() < 6 || line.find('\0') != std::string::npos) continue;
        const auto ts = std::from_chars(cols[1].data(), cols[1].data() + cols[1].size(), rec.timestamp);
        if (ts.ec != std::errc{} || ts.ptr != cols[1].data() + cols[1].size()) continue;
        if (!audit_kind_from_name(cols[2], rec.kind)) continue;
        rec.actor = cols[3];
        rec.subject = cols[4];
        rec.outcome = cols[5];
        if (cols.size() >= 7) rec.detail = cols[6];
        if (cache_.empty() || rec.seq > cache_.back().seq) {
            cache_.push_back(std::move(rec));
            --skipped;
        }
    }
    if (in.bad() || !in.eof()) {
        load_status_ = Status{Code::os, 0, "audit: read failed on " + path_};
    } else if (skipped || tail_bytes) {
        load_status_.what = "audit recovery: " + std::to_string(skipped) + " skipped complete rows, " +
                            std::to_string(tail_bytes) + " incomplete bytes awaiting repair";
    }
}

Status FileAuditSink::append(const AuditRecord& record) {
    if (!load_status_.ok()) return load_status_;
    if (!write_failure_.ok()) return write_failure_;
    if (record.seq <= highest_sequence_ || record.seq == std::numeric_limits<std::uint64_t>::max()) {
        return Status{Code::invalid, 0, "audit: invalid or non-monotonic sequence"};
    }
    const std::string bytes = std::to_string(record.seq) + '\t' + std::to_string(record.timestamp) + '\t' +
                              audit_kind_name(record.kind) + '\t' + sanitize_field(record.actor) + '\t' +
                              sanitize_field(record.subject) + '\t' + sanitize_field(record.outcome) + '\t' +
                              sanitize_field(record.detail) + '\n';
    using core::platform::AppendProgress;
    AppendProgress progress = AppendProgress::unchanged;
    Status s = writer_(path_, bytes, complete_bytes_, repair_tail_, progress);
    // Failed writes may have transferred bytes even when the OS did not
    // report progress. Inspect and repair the suffix on the next attempt.
    if (!s.ok() && progress != AppendProgress::complete) repair_tail_ = true;
    if (progress == AppendProgress::complete) {
        // A failed flush leaves durability uncertain, but a complete row is
        // visible to a fresh reader. Never truncate it or reuse its sequence.
        complete_bytes_ += bytes.size();
        repair_tail_ = false;
        cache_.push_back(record);
        highest_sequence_ = record.seq;
        if (!s.ok()) {
            // A later sync on a fresh descriptor can miss a previous writeback
            // error. Require a new sink to replay the file before continuing.
            write_failure_ = s;
            write_failure_.what += " (audit append suspended until reopen)";
        }
    }
    return s;
}

std::vector<AuditRecord> FileAuditSink::all() const { return cache_; }

AuditLog::AuditLog(Clock& clock, AuditSink* sink)
    : clock_(clock), sink_(sink != nullptr ? sink : &fallback_sink_) {
    next_seq_ = sink_->highest_sequence() + 1;
}

void AuditLog::set_scrubber(ScrubFn fn) { scrubber_ = std::move(fn); }

Status AuditLog::record(AuditKind kind, const std::string& actor, const std::string& subject,
                        const std::string& outcome, const std::string& detail) {
    AuditRecord rec;
    if (next_seq_ == std::numeric_limits<std::uint64_t>::max()) {
        return Status{Code::invalid, 0, "audit: sequence exhausted"};
    }
    rec.seq = next_seq_;
    rec.timestamp = clock_.now_seconds();
    rec.kind = kind;
    rec.actor = actor;
    rec.subject = scrubber_ ? scrubber_(subject) : subject;
    rec.outcome = scrubber_ ? scrubber_(outcome) : outcome;
    rec.detail = scrubber_ ? scrubber_(detail) : detail;
    Status s = sink_->append(rec);
    if (s.ok()) {
        ++next_seq_;
    } else {
        // An append can fail either before or after publishing the full row.
        const std::uint64_t high = sink_->highest_sequence();
        if (high >= next_seq_) next_seq_ = high + 1;
    }
    return s;
}

std::vector<AuditRecord> AuditLog::entries() const { return sink_->all(); }

}  // namespace nexus::app::jobs
