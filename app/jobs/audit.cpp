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

Status FileAuditSink::append(const AuditRecord& record) {
    if (!cache_.empty() && record.seq <= cache_.back().seq) {
        return Status{Code::invalid, 0, "audit: non-monotonic sequence"};
    }
    std::ofstream out(path_, std::ios::app | std::ios::binary);
    if (!out) return Status{Code::os, 0, "audit: cannot open " + path_};
    out << record.seq << '\t' << record.timestamp << '\t' << audit_kind_name(record.kind) << '\t'
        << sanitize_field(record.actor) << '\t' << sanitize_field(record.subject) << '\t'
        << sanitize_field(record.outcome) << '\t' << sanitize_field(record.detail) << '\n';
    out.flush();
    if (!out) return Status{Code::os, 0, "audit: write failed on " + path_};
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

Status AuditLog::record(AuditKind kind, const std::string& actor, const std::string& subject,
                        const std::string& outcome, const std::string& detail) {
    AuditRecord rec;
    rec.seq = next_seq_++;
    rec.timestamp = clock_.now_seconds();
    rec.kind = kind;
    rec.actor = actor;
    rec.subject = subject;
    rec.outcome = outcome;
    rec.detail = detail;
    return sink_->append(rec);
}

std::vector<AuditRecord> AuditLog::entries() const { return sink_->all(); }

}  // namespace nexus::app::jobs
