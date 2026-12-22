#include "jobs/jobs.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::jobs {
namespace {

constexpr std::int64_t kWeekSeconds = 7 * 24 * 60 * 60;
constexpr std::size_t kMaxLedgerMail = 20;
constexpr std::string_view kUntilRefusal =
    "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
constexpr std::string_view kWhatRefusal = "Say what you own in what: one line of at most 200 bytes.";
constexpr std::string_view kHowRefusal = "Give how_to_stop as one line of at most 400 bytes.";
constexpr std::string_view kWhatPair = "Give what with declare, and only with it.";
constexpr std::string_view kIdPair = "Give id with release, and only with it.";
constexpr std::string_view kSchema = "Invalid ledger call: see the tool's schema.";

OwnAnswer no(std::string text) { return OwnAnswer{false, std::move(text)}; }
OwnAnswer yes(std::string text) { return OwnAnswer{true, std::move(text)}; }

bool one_line(const std::string& text, std::size_t bytes) {
    if (text.empty() || text.size() > bytes) return false;
    bool blank = true;
    for (unsigned char c : text) {
        if (c < 0x20 || c == 0x7f) return false;
        if (c != ' ') blank = false;
    }
    return !blank;
}

void civil_from_days(std::int64_t z, int& y_out, unsigned& m_out, unsigned& d_out) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const int y = static_cast<int>(static_cast<std::int64_t>(yoe) + era * 400);
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    const unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
    const unsigned m = mp < 10u ? mp + 3u : mp - 9u;
    y_out = y + (m <= 2u ? 1 : 0);
    m_out = m;
    d_out = d;
}

std::string format_utc(std::int64_t unix_seconds) {
    if (unix_seconds < 0) return "a time not known";
    int y = 1970;
    unsigned m = 1;
    unsigned d = 1;
    civil_from_days(unix_seconds / 86400, y, m, d);
    const auto rem = static_cast<unsigned>(unix_seconds % 86400);
    char buf[40];
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02uT%02u:%02u:%02uZ", y, m, d, rem / 3600u,
                  (rem / 60u) % 60u, rem % 60u);
    return std::string(buf);
}

// Relative until is at most 7 days (exactly 7 days is kept). Absolute UTC must be after now.
// parse_until_spec stays permissive for the jobs clock tests; this is the tool's rule.
bool until_allowed(const std::string& spec, std::int64_t now) {
    if (spec.empty()) return true;
    if (spec.size() >= 3 && spec.front() == '+') {
        const char unit = spec.back();
        if (unit != 'm' && unit != 'h') return false;
        std::int64_t n = 0;
        const char* begin = spec.data() + 1;
        const char* end = spec.data() + spec.size() - 1;
        const auto r = std::from_chars(begin, end, n);
        if (r.ec != std::errc{} || r.ptr != end || n <= 0) return false;
        const std::int64_t scale = unit == 'h' ? 3600 : 60;
        if (n > std::numeric_limits<std::int64_t>::max() / scale) return false;
        return n * scale <= kWeekSeconds;
    }
    std::int64_t parsed = 0;
    const Status ps = parse_until_spec(spec, now, parsed);
    return ps.ok() && parsed > now;
}

bool split_release_id(const std::string& id, std::string& kind, std::uint64_t& n) {
    std::string rest;
    if (id.compare(0, 4, "own-") == 0) {
        kind = "own";
        rest = id.substr(4);
    } else if (id.compare(0, 11, "ended-work-") == 0) {
        kind = "ended-work";
        rest = id.substr(11);
    } else {
        return false;
    }
    if (rest.empty() || rest.front() < '1' || rest.front() > '9') return false;
    for (unsigned char c : rest) {
        if (c < '0' || c > '9') return false;
    }
    n = 0;
    const auto r = std::from_chars(rest.data(), rest.data() + rest.size(), n);
    return r.ec == std::errc{} && r.ptr == rest.data() + rest.size();
}

std::string key_of(const std::string& line) {
    const auto end = line.find("): ");
    return end == std::string::npos ? std::string() : line.substr(0, end + 3);
}

void supersede(std::vector<std::string>& lines, const std::vector<std::string>& later, bool mark) {
    for (const std::string& update : later) {
        std::string line = update;
        if (mark) line += std::string(kEndedWorkUpdateMark);
        const std::string key = key_of(update);
        auto it = lines.end();
        if (!key.empty()) {
            it = std::find_if(lines.begin(), lines.end(), [&](const std::string& existing) {
                return existing.compare(0, key.size(), key) == 0;
            });
        }
        if (it != lines.end()) *it = std::move(line);
        else lines.push_back(std::move(line));
    }
}

std::vector<std::string> marked_later(const std::vector<std::string>& later) {
    std::vector<std::string> lines;
    supersede(lines, later, true);
    return lines;
}

bool parse_session(const std::string& text, std::uint64_t& out) {
    if (text.empty()) return false;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), out);
    return r.ec == std::errc{} && r.ptr == text.data() + text.size();
}

std::string declaration_line(const OwnedEntry& e) {
    std::string line = e.id + ": " + e.what + " (declared " + format_utc(e.declared_unix);
    if (e.until_unix != 0) {
        line += e.past_until ? ", past its until time " : ", until ";
        line += format_utc(e.until_unix);
    }
    line += "). To stop: ";
    line += e.how_to_stop.empty() ? "not given" : e.how_to_stop;
    line += ". Its state now: unknown to nexus, which cannot see it; check it before starting it again";
    return line;
}

void append_mail_window(std::string& out, const char* few_title, bool sent,
                        const std::vector<OwnMail>& mail) {
    if (mail.empty()) return;
    out += "\n";
    if (sent) {
        const std::size_t named = std::min(kMaxLedgerMail, mail.size());
        if (named < mail.size()) {
            out += "You sent " + std::to_string(mail.size()) +
                   " messages not yet given to their recipients; ";
            out += named == 0 ? std::string("none named here")
                              : "the newest " + std::to_string(named) + " named here";
            out += ", every one in nexus_own list, each one's place by nexus_bus_status delivery with its id:";
        } else {
            out += few_title;
        }
        const std::size_t begin = mail.size() - named;
        for (std::size_t i = begin; i < mail.size(); ++i) {
            const OwnMail& m = mail[i];
            out += "\n- to " + m.who + ", sent " + m.sent + ", \"" + m.subject + "\"";
            if (!m.id.empty()) out += " (id " + m.id + ")";
            out += ": " + m.where;
        }
        return;
    }
    out += few_title;
    std::map<std::string, std::string> last_from;
    for (std::size_t i = 0; i < mail.size(); ++i) {
        if (i == kMaxLedgerMail) {
            out += "\n- and " + std::to_string(mail.size() - kMaxLedgerMail) + " more";
            break;
        }
        const OwnMail& m = mail[i];
        out += "\n- from " + m.who + ", sent " + m.sent + ", \"" + m.subject + "\"";
        const auto before = last_from.find(m.who);
        if (before != last_from.end()) out += " (follows " + m.who + "'s message of " + before->second + ")";
        if (!m.where.empty()) out += " [" + m.where + "]";
        last_from[m.who] = m.sent;
    }
}

std::string render_list(const OwnedLedger& ledger, const EndedNoticeBoard& notices, const std::string& owner,
                        const OwnLedgerFacts& facts) {
    const auto owned = ledger.list(owner);
    const auto ended = notices.visible(owner);
    const bool messages_known = facts.messages == StoreKind::Known;
    const bool person_waiting = facts.person_queue_known && facts.person_queued != 0;
    bool in_flight = !owned.empty() || !ended.empty() || !facts.working.empty();
    if (messages_known && (!facts.waiting.empty() || !facts.sent.empty() || person_waiting)) in_flight = true;

    std::string out = "[nexus: your ledger]";
    if (facts.messages == StoreKind::Missing) {
        out += "\nMessages waiting for you, and messages you sent that are not yet given: no store of them yet.";
    } else if (messages_known && (!facts.waiting.empty() || person_waiting)) {
        append_mail_window(out, "Waiting for you, oldest first:", false, facts.waiting);
        if (facts.waiting.empty()) out += "\nWaiting for you, oldest first:";
        if (person_waiting) {
            out += "\n- the person: " + std::to_string(facts.person_queued);
            out += facts.person_queued == 1 ? " prompt queued" : " prompts queued";
        }
    }
    if (!facts.person_queue_known) out += "\nThe person's queued prompts: no store of them yet.";

    if (!ended.empty()) {
        out += "\nWhat became of your previous drivers' background work, not yet confirmed received:";
        for (const EndedNoticeView& notice : ended) {
            out += "\n- notice ended-work-" + std::to_string(notice.id) + ", conversation " +
                   std::to_string(notice.session) + ":";
            for (const std::string& line : notice.lines) out += "\n  - " + line;
        }
    }

    if (facts.conversations == StoreKind::Missing) {
        out += "\nYour conversations: no store of them yet.";
    }
    if (!facts.working.empty() || !owned.empty()) {
        out += "\nWhat you left running:";
        for (const std::string& line : facts.working) out += "\n- " + line;
        for (const OwnedEntry& e : owned) out += "\n- " + declaration_line(e);
    }
    if (facts.conversations == StoreKind::Known && !facts.others.empty()) {
        const std::size_t named = std::min(kMaxLedgerMail, facts.others.size());
        out += "\n";
        if (named < facts.others.size()) {
            out += "Your other conversations, not working now (" + std::to_string(facts.others.size()) +
                   "; the newest " + std::to_string(named) + " named here, up to " +
                   std::to_string(kMaxLedgerMail) + " in nexus_own list):";
        } else {
            out += "Your other conversations, not working now:";
        }
        for (std::size_t i = facts.others.size() - named; i < facts.others.size(); ++i)
            out += "\n- " + facts.others[i];
    }
    if (facts.conversations == StoreKind::Known && !facts.unknown_activity.empty()) {
        out += "\nYour other conversations (no store of whether each are at work):";
        const std::size_t named = std::min(kMaxLedgerMail, facts.unknown_activity.size());
        const std::size_t begin = facts.unknown_activity.size() - named;
        for (std::size_t i = begin; i < facts.unknown_activity.size(); ++i)
            out += "\n- " + facts.unknown_activity[i];
        if (named < facts.unknown_activity.size())
            out += "\n- and " + std::to_string(facts.unknown_activity.size() - named) + " more";
    }
    if (messages_known) append_mail_window(out, "You sent, not yet given to its recipient:", true, facts.sent);
    if (!in_flight) out += "\nNothing is in flight.";
    out += "\nYour presence: ";
    out += facts.presence_known ? facts.presence : "no store of it yet";
    out += ".";
    return out;
}

}  // namespace

Status MemoryEndedNoticeStore::load(std::vector<EndedNotice>& out) {
    out = notices_;
    return Status{};
}

Status MemoryEndedNoticeStore::save(const std::vector<EndedNotice>& notices) {
    notices_ = notices;
    return Status{};
}

EndedNoticeBoard::EndedNoticeBoard(EndedNoticeStore* store)
    : store_(store != nullptr ? store : &fallback_) {
    (void)load();
}

Status EndedNoticeBoard::load() { return store_->load(notices_); }

Status EndedNoticeBoard::persist() { return store_->save(notices_); }

Status EndedNoticeBoard::plant(const std::string& ai, const std::string& session, std::uint64_t notice,
                               const std::vector<std::string>& lines, const std::vector<std::string>& later,
                               std::uint64_t next_turn) {
    std::uint64_t session_n = 0;
    if (ai.empty() || notice == 0 || !parse_session(session, session_n)) {
        return Status{Code::invalid, 0, "ended-work notice: ai, session and notice are required"};
    }
    EndedNotice row;
    row.ai = ai;
    row.session = session_n;
    row.id = notice;
    row.next_id = next_turn;
    row.lines = lines;
    row.later = later;
    bool replaced = false;
    for (EndedNotice& existing : notices_) {
        if (existing.ai == ai && existing.session == session_n && existing.id == notice) {
            existing = row;
            replaced = true;
            break;
        }
    }
    if (!replaced) notices_.push_back(std::move(row));
    return persist();
}

std::vector<EndedNoticeView> EndedNoticeBoard::visible(const std::string& ai) const {
    std::vector<EndedNoticeView> out;
    for (const EndedNotice& notice : notices_) {
        if (notice.ai != ai) continue;
        EndedNoticeView view;
        view.session = notice.session;
        view.id = notice.id;
        view.lines = notice.lines;
        supersede(view.lines, notice.later, true);
        out.push_back(std::move(view));
    }
    std::sort(out.begin(), out.end(), [](const EndedNoticeView& a, const EndedNoticeView& b) {
        if (a.session != b.session) return a.session < b.session;
        return a.id < b.id;
    });
    return out;
}

EndedRelease EndedNoticeBoard::release(const std::string& ai, std::uint64_t notice) {
    std::vector<EndedNotice> matched;
    std::vector<EndedNotice> keep;
    matched.reserve(notices_.size());
    keep.reserve(notices_.size());
    for (const EndedNotice& row : notices_) {
        if (row.ai == ai && row.id == notice) matched.push_back(row);
        else keep.push_back(row);
    }
    if (matched.empty()) return {};
    std::sort(matched.begin(), matched.end(), [](const EndedNotice& a, const EndedNotice& b) {
        return a.session < b.session;
    });
    EndedRelease out;
    out.found = true;
    for (const EndedNotice& row : matched) {
        if (!out.text.empty()) out.text.push_back('\n');
        out.text += "Released ended-work-" + std::to_string(notice) + ", conversation " +
                    std::to_string(row.session) + ". What it said, now off your ledger:";
        for (const std::string& line : row.lines) out.text += "\n- " + line;
        if (!row.later.empty() && row.next_id != 0) {
            EndedNotice next;
            next.ai = row.ai;
            next.session = row.session;
            next.id = row.next_id;
            next.lines = marked_later(row.later);
            keep.push_back(std::move(next));
        }
    }
    notices_ = std::move(keep);
    const Status saved = persist();
    if (!saved.ok()) {
        out.found = false;
        out.text = saved.what;
    }
    return out;
}

OwnAnswer answer_own(OwnedLedger& ledger, EndedNoticeBoard& notices, const std::string& owner, const OwnCall& call,
                     const OwnLedgerFacts& facts) {
    if (call.bad_type || call.unknown_key) return no(std::string(kSchema));
    if (call.has_what && call.action != "declare") return no(std::string(kWhatPair));
    if (call.has_id && call.action != "release") return no(std::string(kIdPair));
    if (call.action == "declare" && !call.has_what) return no(std::string(kWhatPair));
    if (call.action == "release" && !call.has_id) return no(std::string(kIdPair));

    if (call.action == "list") return yes(render_list(ledger, notices, owner, facts));

    if (call.action == "declare") {
        if (!one_line(call.what, kMaxOwnedWhatBytes)) return no(std::string(kWhatRefusal));
        if (call.has_how && !one_line(call.how_to_stop, kMaxOwnedHowToStopBytes)) return no(std::string(kHowRefusal));
        const std::string until = call.has_until ? call.until : std::string();
        if (!until_allowed(until, ledger.now_seconds())) return no(std::string(kUntilRefusal));
        OwnedEntry entry;
        const Status st = ledger.declare(owner, call.what, until, call.has_how ? call.how_to_stop : std::string(), entry);
        if (st.code == Code::busy) {
            return no("You hold " + std::to_string(kMaxOwnedDeclarations) +
                      " declarations, the most there may be; release one first (nexus_own list shows them).");
        }
        if (!st.ok()) return no(st.what);
        std::string text = "Declared " + entry.id + ": " + entry.what +
                           ". It stays on your ledger, across restarts, until you release it (nexus_own release " +
                           entry.id + ")";
        if (entry.until_unix != 0) text += "; at " + format_utc(entry.until_unix) + " your next turn asks you about it";
        text += ".";
        return yes(std::move(text));
    }

    if (call.action == "release") {
        std::string kind;
        std::uint64_t n = 0;
        if (!split_release_id(call.id, kind, n)) return no(std::string(kSchema));
        if (kind == "ended-work") {
            const EndedRelease released = notices.release(owner, n);
            if (!released.found) {
                return no("No notice " + call.id + " of yours waits. nexus_own list shows what does.");
            }
            return yes(released.text);
        }
        const OwnedEntry* existing = ledger.find_any(owner, call.id);
        if (existing == nullptr) {
            return no("No declaration " + call.id + " of yours. nexus_own list shows what you hold.");
        }
        if (existing->released) return yes(call.id + " was released already.");
        const std::string what = existing->what;
        const Status st = ledger.release(owner, call.id);
        if (st.code == Code::exists) return yes(call.id + " was released already.");
        if (!st.ok()) return no(st.what);
        return yes("Released " + call.id + ": " + what + ".");
    }

    return no("The action is declare, release or list (nexus_own), or duty (nexus_duty).");
}

}  // namespace nexus::app::jobs
