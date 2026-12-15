#include "jobs/jobs.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <cerrno>
#include <charconv>
#include <limits>
#include <sstream>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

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


bool parse_strict_seq(const std::string& s, std::uint64_t& out) {
    if (s.empty()) return false;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
    }
    std::uint64_t v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return false;
    if (v == 0 || v >= std::numeric_limits<std::uint64_t>::max()) return false;
    out = v;
    return true;
}

bool parse_strict_i64(const std::string& s, std::int64_t& out) {
    if (s.empty()) return false;
    std::int64_t v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return false;
    out = v;
    return true;
}

bool read_regular_nofollow(const std::string& path, std::string& out) {
    out.clear();
#if !defined(_WIN32)
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return false;
    }
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n > 0) {
            out.append(buf, static_cast<std::size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            ::close(fd);
            out.clear();
            return false;
        }
    }
    ::close(fd);
    return true;
#else
    HANDLE h = ::CreateFileA(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        ::CloseHandle(h);
        return false;
    }
    char buf[4096];
    for (;;) {
        DWORD got = 0;
        if (!::ReadFile(h, buf, sizeof buf, &got, nullptr)) {
            ::CloseHandle(h);
            return false;
        }
        if (got == 0) break;
        out.append(buf, static_cast<std::size_t>(got));
    }
    ::CloseHandle(h);
    return true;
#endif
}

Status append_regular_nofollow(const std::string& path, const std::string& line) {
#if !defined(_WIN32)
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0) return Status{Code::os, errno, "audit: cannot open " + path};
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return Status{Code::invalid, 0, "audit: refusing non-regular file " + path};
    }
    std::size_t off = 0;
    while (off < line.size()) {
        const ssize_t n = ::write(fd, line.data() + off, line.size() - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            const int err = n < 0 ? errno : EIO;
            ::close(fd);
            return Status{Code::os, err, "audit: write failed on " + path};
        }
    }
    ::close(fd);
    return Status{};
#else
    HANDLE h = ::CreateFileA(
        path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return Status{Code::os, static_cast<int>(::GetLastError()), "audit: cannot open " + path};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        ::CloseHandle(h);
        return Status{Code::invalid, 0, "audit: refusing non-regular file " + path};
    }
    std::size_t off = 0;
    while (off < line.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(line.size() - off, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(h, line.data() + off, chunk, &written, nullptr) || written == 0) {
            const int err = static_cast<int>(::GetLastError());
            ::CloseHandle(h);
            return Status{Code::os, err, "audit: write failed on " + path};
        }
        off += written;
    }
    ::CloseHandle(h);
    return Status{};
#endif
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
    std::string raw;
    if (!read_regular_nofollow(path_, raw)) return;
    std::istringstream in(raw);
    std::string line;
    while (std::getline(in, line)) {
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
        if (!parse_strict_seq(cols[0], rec.seq) || !parse_strict_i64(cols[1], rec.timestamp)) {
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
    if (!cache_.empty() && record.seq <= cache_.back().seq) {
        return Status{Code::invalid, 0, "audit: non-monotonic sequence"};
    }
    std::ostringstream out;
    out << record.seq << '\t' << record.timestamp << '\t' << audit_kind_name(record.kind) << '\t'
        << sanitize_field(record.actor) << '\t' << sanitize_field(record.subject) << '\t'
        << sanitize_field(record.outcome) << '\t' << sanitize_field(record.detail) << '\n';
    Status ws = append_regular_nofollow(path_, out.str());
    if (!ws.ok()) return ws;
    cache_.push_back(record);
    return Status{};
}

std::vector<AuditRecord> FileAuditSink::all() const { return cache_; }

AuditLog::AuditLog(Clock& clock, AuditSink* sink)
    : clock_(clock), sink_(sink != nullptr ? sink : &fallback_sink_) {
    for (const AuditRecord& r : sink_->all()) {
        if (r.seq >= next_seq_ && r.seq < std::numeric_limits<std::uint64_t>::max()) {
            next_seq_ = r.seq + 1;
        }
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
