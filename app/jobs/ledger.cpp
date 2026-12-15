#include "jobs/jobs.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <sstream>

namespace nexus::app::jobs {

namespace {

// One line of text an AI gave (v1 sync::oneLine): no control character (C0 or DEL), and not blank. Empty passes here;
// the caller says whether it may be empty.
bool single_line(const std::string& s) {
    bool blank = true;
    for (char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return false;
        if (c != ' ') blank = false;
    }
    return s.empty() || !blank;
}

// v1 sync::untilOf: a relative until is at most seven days ahead.
constexpr std::int64_t kMaxRelativeUntilSeconds = 7 * 24 * 3600;

bool parse_uint_slice(const std::string& s, std::size_t pos, std::size_t len, int& out) {
    if (pos + len > s.size()) return false;
    int val = 0;
    const char* begin = s.data() + pos;
    const char* end = begin + len;
    auto r = std::from_chars(begin, end, val);
    if (r.ec != std::errc{} || r.ptr != end) return false;
    out = val;
    return true;
}

std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? static_cast<unsigned>(-3) : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

int max_day_of_month(int y, int m) {
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return days[m - 1];
}

}  // namespace

Status parse_until_spec(const std::string& spec, std::int64_t now_unix, std::int64_t& out_unix) {
    out_unix = 0;
    if (spec.empty()) return Status{};
    if (spec[0] == '+') {
        if (spec.size() < 3) return Status{Code::invalid, 0, "until: invalid relative offset"};
        const char unit = spec.back();
        if (unit != 'm' && unit != 'h') return Status{Code::invalid, 0, "until: relative unit must be m or h"};
        std::int64_t n = 0;
        const char* begin = spec.data() + 1;
        const char* end = spec.data() + spec.size() - 1;
        auto r = std::from_chars(begin, end, n);
        if (r.ec != std::errc{} || r.ptr != end || n <= 0 || n > 1000000) {
            return Status{Code::invalid, 0, "until: invalid positive duration"};
        }
        const std::int64_t delta = n * (unit == 'h' ? 3600 : 60);
        if (now_unix > std::numeric_limits<std::int64_t>::max() - delta) {
            return Status{Code::invalid, 0, "until: timestamp overflow"};
        }
        out_unix = now_unix + delta;
        return Status{};
    }
    if (spec.size() == 20 && spec[4] == '-' && spec[7] == '-' && spec[10] == 'T' &&
        spec[13] == ':' && spec[16] == ':' && spec[19] == 'Z') {
        int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
        if (!parse_uint_slice(spec, 0, 4, yr) || !parse_uint_slice(spec, 5, 2, mo) ||
            !parse_uint_slice(spec, 8, 2, dy) || !parse_uint_slice(spec, 11, 2, hr) ||
            !parse_uint_slice(spec, 14, 2, mn) || !parse_uint_slice(spec, 17, 2, sc)) {
            return Status{Code::invalid, 0, "until: invalid UTC timestamp digits"};
        }
        if (yr < 1970 || mo < 1 || mo > 12 || dy < 1 || dy > max_day_of_month(yr, mo) ||
            hr < 0 || hr > 23 || mn < 0 || mn > 59 || sc < 0 || sc > 59) {
            return Status{Code::invalid, 0, "until: out-of-range calendar field"};
        }
        out_unix = days_from_civil(yr, static_cast<unsigned>(mo), static_cast<unsigned>(dy)) * 86400 +
                   static_cast<std::int64_t>(hr) * 3600 + static_cast<std::int64_t>(mn) * 60 + sc;
        return Status{};
    }
    return Status{Code::invalid, 0, "until: expected +<n>m, +<n>h, or YYYY-MM-DDTHH:MM:SSZ"};
}

Status MemoryOwnedStore::load(std::uint64_t& next_id, std::vector<OwnedEntry>& entries) {
    next_id = next_id_;
    entries = entries_;
    return Status{};
}

Status MemoryOwnedStore::save_meta(std::uint64_t next_id) {
    next_id_ = next_id;
    return Status{};
}

Status MemoryOwnedStore::upsert(const OwnedEntry& entry) {
    for (OwnedEntry& e : entries_) {
        if (e.owner == entry.owner && e.id == entry.id) {
            e = entry;
            return Status{};
        }
    }
    entries_.push_back(entry);
    return Status{};
}

Status MemoryOwnedStore::remove(const std::string& owner, const std::string& id) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const OwnedEntry& e) { return e.owner == owner && e.id == id; }),
                   entries_.end());
    return Status{};
}

OwnedLedger::OwnedLedger(Clock& clock, AuditLog& audit, OwnedStore* store)
    : clock_(clock), audit_(audit), store_(store != nullptr ? store : &fallback_store_) {}

Status OwnedLedger::load() { return store_->load(next_id_, entries_); }

Status OwnedLedger::declare(const std::string& owner, const std::string& what, const std::string& until_spec,
                            const std::string& how_to_stop, OwnedEntry& out) {
    if (owner.empty() || what.empty() || what.size() > kMaxOwnedWhatBytes || !single_line(what)) {
        return Status{Code::invalid, 0, "nexus_own declare: invalid what (1 line, 1..200 bytes)"};
    }
    if (how_to_stop.size() > kMaxOwnedHowToStopBytes || !single_line(how_to_stop)) {
        return Status{Code::invalid, 0, "nexus_own declare: invalid how_to_stop (1 line, <=400 bytes)"};
    }
    std::size_t count = 0;
    std::uint64_t highest = 0;
    for (const OwnedEntry& e : entries_) {
        if (e.owner != owner) continue;
        if (!e.released) ++count;
        if (e.id.rfind("own-", 0) == 0) {
            std::uint64_t n = 0;
            const char* b = e.id.data() + 4;
            const char* end = e.id.data() + e.id.size();
            if (std::from_chars(b, end, n).ptr == end) highest = std::max(highest, n);
        }
    }
    if (count >= kMaxOwnedDeclarations) {
        return Status{Code::busy, 0, "nexus_own declare: maximum 32 active declarations reached"};
    }
    const std::int64_t now = clock_.now_seconds();
    std::int64_t until_unix = 0;
    Status ps = parse_until_spec(until_spec, now, until_unix);
    if (!ps.ok()) return ps;
    // v1 (sync::untilOf): an until is after now, and a relative one at most seven days ahead.
    if (!until_spec.empty() && until_unix <= now) return Status{Code::invalid, 0, "until: not after now"};
    if (!until_spec.empty() && until_spec[0] == '+' && until_unix - now > kMaxRelativeUntilSeconds) {
        return Status{Code::invalid, 0, "until: more than 7 days ahead"};
    }

    // Each owner numbers its own from own-1, counting what it released (v1 Hub::ledgerAsk): never given twice.
    const std::string id = "own-" + std::to_string(highest + 1);
    Status ss;

    OwnedEntry entry;
    entry.id = id;
    entry.owner = owner;
    entry.what = what;
    entry.declared_unix = now;
    entry.until_unix = until_unix;
    entry.how_to_stop = how_to_stop;
    entry.past_until = (until_unix > 0 && now >= until_unix);
    if (!(ss = store_->upsert(entry)).ok()) return ss;
    entries_.push_back(entry);
    out = entry;
    return audit_.record(AuditKind::own_declare, owner, id, "ok", what);
}

Status OwnedLedger::release(const std::string& owner, const std::string& id) {
    for (OwnedEntry& e : entries_) {
        if (e.owner == owner && e.id == id) {
            if (e.released) return Status{Code::exists, 0, "nexus_own release: " + id + " was released already"};
            OwnedEntry next = e;
            next.released = true;
            Status ss = store_->upsert(next);
            if (!ss.ok()) return ss;
            e = next;
            return audit_.record(AuditKind::own_release, owner, id, "ok");
        }
    }
    return Status{Code::not_found, 0, "nexus_own release: unknown declaration " + id};
}

std::vector<OwnedEntry> OwnedLedger::list(const std::string& owner) const {
    const std::int64_t now = clock_.now_seconds();
    std::vector<OwnedEntry> out;
    for (OwnedEntry e : entries_) {
        if (e.owner == owner && !e.released) {
            e.past_until = (e.until_unix > 0 && now >= e.until_unix);
            out.push_back(std::move(e));
        }
    }
    return out;
}

Status OwnedLedger::note_ssh_job_started(const std::string& owner, const std::string& host, const std::string& job_id,
                                         const std::string& command_preview, OwnedEntry& out) {
    if (host.empty() || job_id.empty()) {
        return Status{Code::invalid, 0, "ssh job hook: host and job_id are required"};
    }
    for (const OwnedEntry& existing : entries_) {
        if (existing.owner == owner && !existing.released && existing.ssh_host == host && existing.ssh_job == job_id) {
            out = existing;
            out.past_until = (out.until_unix > 0 && clock_.now_seconds() >= out.until_unix);
            return Status{};
        }
    }
    std::string what = "nexus_ssh job " + job_id + " on " + host + ": " + command_preview;
    for (char& c : what) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) c = ' ';
    }
    if (what.size() > kMaxOwnedWhatBytes) what.resize(kMaxOwnedWhatBytes);
    std::string stop = "nexus_ssh action wait, host " + host + ", job " + job_id;
    if (stop.size() > kMaxOwnedHowToStopBytes) stop.resize(kMaxOwnedHowToStopBytes);
    Status s = declare(owner, what, "", stop, out);
    if (!s.ok()) return s;
    for (OwnedEntry& e : entries_) {
        if (e.owner == owner && e.id == out.id) {
            e.ssh_host = host;
            e.ssh_job = job_id;
            out = e;
            Status us = store_->upsert(e);
            if (!us.ok()) return us;
            break;
        }
    }
    return Status{};
}

Status OwnedLedger::note_ssh_job_finished(const std::string& owner, const std::string& host, const std::string& job_id) {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].owner == owner && !entries_[i].released && entries_[i].ssh_host == host &&
            entries_[i].ssh_job == job_id) {
            return release(owner, entries_[i].id);
        }
    }
    return Status{};
}

std::string OwnedLedger::format_summary_section(const std::string& owner) const {
    const auto items = list(owner);
    if (items.empty()) return {};
    std::ostringstream oss;
    oss << "Declared in flight (" << items.size() << "):\n";
    for (const OwnedEntry& e : items) {
        oss << "- " << e.id << ": " << e.what << " [unknown to nexus]";
        if (e.past_until) oss << " (past its until time)";
        if (!e.how_to_stop.empty()) oss << " | stop: " << e.how_to_stop;
        oss << "\n";
    }
    return oss.str();
}

}  // namespace nexus::app::jobs
