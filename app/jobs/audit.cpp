#include "jobs/jobs.h"

#include <chrono>
#include <cerrno>
#include <cstring>
#include <fstream>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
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
    if (path_.empty() || path_.find('\0') != std::string::npos) {
        load_refused_ = true;
        load_error_ = "audit: invalid audit path";
        return;
    }
    std::string raw;
#if !defined(_WIN32)
    int fd = -1;
    do {
        fd = ::open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        const int e = errno;
        if (e == ENOENT) return;
        load_refused_ = true;
        load_error_ = "audit: cannot open " + path_ + ": " + std::strerror(e);
        return;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int e = errno;
        ::close(fd);
        load_refused_ = true;
        load_error_ = "audit: fstat failed on " + path_ + ": " + std::strerror(e);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        load_refused_ = true;
        load_error_ = "audit: not a regular file: " + path_;
        return;
    }
    if (st.st_uid != ::geteuid()) {
        ::close(fd);
        load_refused_ = true;
        load_error_ = "audit: file not owned by current user: " + path_;
        return;
    }
    char buf[8192];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            ::close(fd);
            load_refused_ = true;
            load_error_ = "audit: read failed on " + path_ + ": " + std::strerror(e);
            return;
        }
        if (n == 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
#else
    std::ifstream in(path_, std::ios::binary);
    if (!in) return;
    raw.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
#endif
    if (!raw.empty() && raw.back() != '\n') {
        had_incomplete_tail_ = true;
    }
    std::size_t line_start = 0;
    while (line_start < raw.size()) {
        const std::size_t nl = raw.find('\n', line_start);
        if (nl == std::string::npos) {
            // Incomplete trailing line (partial write before crash): skip it and separate on next append.
            break;
        }
        std::string line = raw.substr(line_start, nl - line_start);
        line_start = nl + 1;
        if (line.empty()) continue;
        if (line.back() == '\r') line.pop_back();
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
}

Status FileAuditSink::append(const AuditRecord& record) {
    if (load_refused_) {
        return Status{Code::invalid, 0, load_error_};
    }
    if (!cache_.empty() && record.seq <= cache_.back().seq) {
        return Status{Code::invalid, 0, "audit: non-monotonic sequence"};
    }
    std::string line;
    if (had_incomplete_tail_) line.push_back('\n');
    line += std::to_string(record.seq) + '\t' + std::to_string(record.timestamp) + '\t' +
            audit_kind_name(record.kind) + '\t' + sanitize_field(record.actor) + '\t' +
            sanitize_field(record.subject) + '\t' + sanitize_field(record.outcome) + '\t' +
            sanitize_field(record.detail) + '\n';
#if !defined(_WIN32)
    int fd = -1;
    do {
        fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        const int e = errno;
        return Status{e == ELOOP ? Code::invalid : Code::os, e,
                      "audit: cannot open " + path_ + ": " + std::strerror(e)};
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int e = errno;
        ::close(fd);
        return Status{Code::os, e, "audit: fstat failed on " + path_ + ": " + std::strerror(e)};
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != ::geteuid()) {
        ::close(fd);
        return Status{Code::invalid, 0, "audit: unsafe file " + path_};
    }
    if ((st.st_mode & 077) != 0) {
        int rc = 0;
        while ((rc = ::fchmod(fd, 0600)) != 0 && errno == EINTR) {}
        if (rc != 0) {
            const int e = errno;
            ::close(fd);
            return Status{Code::os, e, "audit: fchmod 0600 failed on " + path_ + ": " + std::strerror(e)};
        }
    }
    std::size_t done = 0;
    while (done < line.size()) {
        const ssize_t w = ::write(fd, line.data() + done, line.size() - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            ::close(fd);
            return Status{Code::os, e, "audit: write failed on " + path_ + ": " + std::strerror(e)};
        }
        if (w == 0) {
            ::close(fd);
            return Status{Code::os, 0, "audit: short write on " + path_};
        }
        done += static_cast<std::size_t>(w);
    }
    ::close(fd);
#else
    std::ofstream out(path_, std::ios::app | std::ios::binary);
    if (!out) return Status{Code::os, 0, "audit: cannot open " + path_};
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.flush();
    if (!out) return Status{Code::os, 0, "audit: write failed on " + path_};
#endif
    had_incomplete_tail_ = false;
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
