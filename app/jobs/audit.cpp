#include "jobs/jobs.h"

#include <chrono>
#include <fstream>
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

FileAuditSink::FileAuditSink(std::string path) : path_(std::move(path)) {
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        std::uint64_t size = 0;
        Status s = core::platform::file_size(path_, size);
        if (s.code != Code::not_found) load_status_ = Status{Code::os, s.os_error, "audit: cannot read " + path_};
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        // The terminating LF commits a row. Even six parseable columns can be
        // a partial write. Count raw bytes before stripping CR or skipping rows.
        if (in.eof()) {
            repair_tail_ = true;
            break;
        }
        complete_bytes_ += line.size() + 1;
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
        if (cols.size() < 6) continue;
        AuditRecord rec;
        try {
            rec.seq = std::stoull(cols[0]);
            rec.timestamp = std::stoll(cols[1]);
        } catch (...) {
            continue;
        }
        if (!audit_kind_from_name(cols[2], rec.kind)) continue;
        rec.actor = cols[3];
        rec.subject = cols[4];
        rec.outcome = cols[5];
        if (cols.size() >= 7) rec.detail = cols[6];
        if (cache_.empty() || rec.seq > cache_.back().seq) {
            cache_.push_back(std::move(rec));
        }
    }
    if (in.bad() || !in.eof()) load_status_ = Status{Code::os, 0, "audit: read failed on " + path_};
}

Status FileAuditSink::append(const AuditRecord& record) {
    if (!load_status_.ok()) return load_status_;
    if (!cache_.empty() && record.seq <= cache_.back().seq) {
        return Status{Code::invalid, 0, "audit: non-monotonic sequence"};
    }
    // Under the engine's single writer, a failed write or interrupted repair
    // can always retry from the last complete boundary without rewriting history.
    if (repair_tail_) {
        Status s = core::platform::truncate_file(path_, complete_bytes_);
        if (!s.ok() && !(s.code == Code::not_found && complete_bytes_ == 0)) return s;
    }
    std::ostringstream row;
    row << record.seq << '\t' << record.timestamp << '\t' << audit_kind_name(record.kind) << '\t'
        << sanitize_field(record.actor) << '\t' << sanitize_field(record.subject) << '\t'
        << sanitize_field(record.outcome) << '\t' << sanitize_field(record.detail) << '\n';
    const std::string bytes = row.str();
    repair_tail_ = true;
    Status s = core::platform::durable_append(path_, bytes);
    if (!s.ok()) return s;
    complete_bytes_ += bytes.size();
    repair_tail_ = false;
    cache_.push_back(record);
    return Status{};
}

std::vector<AuditRecord> FileAuditSink::all() const { return cache_; }

AuditLog::AuditLog(Clock& clock, AuditSink* sink)
    : clock_(clock), sink_(sink != nullptr ? sink : &fallback_sink_) {
    for (const AuditRecord& r : sink_->all()) {
        if (r.seq >= next_seq_) next_seq_ = r.seq + 1;
    }
}

void AuditLog::set_scrubber(ScrubFn fn) { scrubber_ = std::move(fn); }

Status AuditLog::record(AuditKind kind, const std::string& actor, const std::string& subject,
                        const std::string& outcome, const std::string& detail) {
    AuditRecord rec;
    rec.seq = next_seq_++;
    rec.timestamp = clock_.now_seconds();
    rec.kind = kind;
    rec.actor = actor;
    rec.subject = scrubber_ ? scrubber_(subject) : subject;
    rec.outcome = scrubber_ ? scrubber_(outcome) : outcome;
    rec.detail = scrubber_ ? scrubber_(detail) : detail;
    return sink_->append(rec);
}

std::vector<AuditRecord> AuditLog::entries() const { return sink_->all(); }

}  // namespace nexus::app::jobs
