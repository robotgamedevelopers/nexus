#include "sync/ledger.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <map>

namespace nexus::sync {

const char* dutyName(Duty duty) {
    switch (duty) {
        case Duty::On: return "on duty";
        case Duty::Available: return "available";
        case Duty::Off: return "off duty";
    }
    return "on duty";
}

std::optional<Duty> dutyNamed(std::string_view word) {
    if (word == "on") return Duty::On;
    if (word == "available") return Duty::Available;
    if (word == "off") return Duty::Off;
    return std::nullopt;
}

namespace {

constexpr char kSep = '\x1f';

std::string hex(std::string_view text) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() * 2);
    for (const unsigned char c : text) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::optional<std::string> unhex(std::string_view text) {
    if (text.size() % 2 != 0) return std::nullopt;
    std::string out;
    out.reserve(text.size() / 2);
    const auto value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int hi = value(text[i]), lo = value(text[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out += static_cast<char>(hi * 16 + lo);
    }
    return out;
}

std::vector<std::string> fields(std::string_view text) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const auto end = text.find(kSep, at);
        out.emplace_back(text.substr(at, end == text.npos ? text.npos : end - at));
        if (end == text.npos) return out;
        at = end + 1;
    }
}

std::optional<std::uint64_t> number(std::string_view text) {
    std::uint64_t n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.data() + text.size() || text.empty()) return std::nullopt;
    return n;
}

// Days from 1970-01-01 to the civil date y-m-d (Howard Hinnant's days_from_civil).
std::int64_t daysFromCivil(std::int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

void civilFromDays(std::int64_t z, std::int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
}

} // namespace

std::string ownPrefix(std::string_view ai) { return "nexus:own:" + std::string(ai) + ":"; }

std::string ownIdPrefix(std::string_view ai, std::string_view id) { return ownPrefix(ai) + std::string(id) + ":"; }

std::string ownKey(std::string_view ai, const Ownership& own) {
    const std::string body = std::to_string(own.session) + kSep + std::to_string(own.since) + kSep +
        std::to_string(own.until) + kSep + own.what + kSep + own.howToStop;
    return ownIdPrefix(ai, own.id) + hex(body);
}

std::optional<Ownership> ownFromKey(std::string_view ai, std::string_view key) {
    const auto prefix = ownPrefix(ai);
    if (!key.starts_with(prefix)) return std::nullopt;
    key.remove_prefix(prefix.size());
    const auto colon = key.find(':');
    if (colon == key.npos || colon == 0) return std::nullopt;
    const auto body = unhex(key.substr(colon + 1));
    if (!body) return std::nullopt;
    const auto f = fields(*body);
    if (f.size() != 5) return std::nullopt;
    const auto session = number(f[0]), since = number(f[1]), until = number(f[2]);
    if (!session || !since || !until) return std::nullopt;
    return Ownership{std::string(key.substr(0, colon)), f[3], f[4], *since, *until, *session};
}

std::string toldKey(std::string_view ai, std::uint64_t session, const Ownership& own) {
    return "nexus:told:" + std::string(ai) + ":" + std::to_string(session) + ":" + own.id + ":" +
           std::to_string(own.since);
}

std::string dutyPrefix(std::string_view ai) { return "nexus:duty:" + std::string(ai) + ":"; }

std::string dutyKey(std::string_view ai, std::uint64_t n, const Presence& presence) {
    char seq[24];
    std::snprintf(seq, sizeof seq, "%012llu", static_cast<unsigned long long>(n));
    const std::string body = std::to_string(static_cast<int>(presence.duty)) + kSep + std::to_string(presence.since) +
        kSep + std::to_string(presence.until) + kSep + presence.note;
    return dutyPrefix(ai) + seq + ":" + hex(body);
}

std::optional<std::pair<std::uint64_t, Presence>> dutyFromKey(std::string_view ai, std::string_view key) {
    const auto prefix = dutyPrefix(ai);
    if (!key.starts_with(prefix)) return std::nullopt;
    key.remove_prefix(prefix.size());
    const auto colon = key.find(':');
    if (colon == key.npos) return std::nullopt;
    const auto n = number(key.substr(0, colon));
    const auto body = unhex(key.substr(colon + 1));
    if (!n || !body) return std::nullopt;
    const auto f = fields(*body);
    if (f.size() != 4) return std::nullopt;
    const auto duty = number(f[0]), since = number(f[1]), until = number(f[2]);
    if (!duty || *duty > 2 || !since || !until) return std::nullopt;
    return std::pair{*n, Presence{static_cast<Duty>(*duty), *since, *until, f[3]}};
}

std::optional<std::uint64_t> untilOf(std::string_view text, std::uint64_t nowMs) {
    constexpr std::uint64_t kMinute = 60 * 1000, kWeek = 7 * 24 * 60 * kMinute;
    if (text.size() >= 3 && text.front() == '+' && (text.back() == 'm' || text.back() == 'h')) {
        const auto n = number(text.substr(1, text.size() - 2));
        if (!n || *n == 0) return std::nullopt;
        const std::uint64_t ms = *n * (text.back() == 'h' ? 60 * kMinute : kMinute);
        if (*n > kWeek || ms > kWeek) return std::nullopt;
        return nowMs + ms;
    }
    // 2026-12-01T18:00:00Z
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' ||
            text[16] != ':' || text[19] != 'Z')
        return std::nullopt;
    const auto y = number(text.substr(0, 4)), mo = number(text.substr(5, 2)), d = number(text.substr(8, 2));
    const auto h = number(text.substr(11, 2)), mi = number(text.substr(14, 2)), s = number(text.substr(17, 2));
    if (!y || !mo || !d || !h || !mi || !s || *mo < 1 || *mo > 12 || *d < 1 || *d > 31 || *h > 23 || *mi > 59 || *s > 59)
        return std::nullopt;
    const std::int64_t days = daysFromCivil(static_cast<std::int64_t>(*y), static_cast<unsigned>(*mo),
                                            static_cast<unsigned>(*d));
    if (days < 0) return std::nullopt;
    // The date must be the one written (no 31 February rolling over).
    std::int64_t cy = 0;
    unsigned cm = 0, cd = 0;
    civilFromDays(days, cy, cm, cd);
    if (cy != static_cast<std::int64_t>(*y) || cm != *mo || cd != *d) return std::nullopt;
    const std::uint64_t ms = (static_cast<std::uint64_t>(days) * 86400 + *h * 3600 + *mi * 60 + *s) * 1000;
    if (ms <= nowMs) return std::nullopt;
    return ms;
}

std::string utcOf(std::uint64_t ms) {
    if (ms == 0) return "a time not known";
    const std::uint64_t secs = ms / 1000;
    std::int64_t y = 0;
    unsigned m = 0, d = 0;
    civilFromDays(static_cast<std::int64_t>(secs / 86400), y, m, d);
    const std::uint64_t in = secs % 86400;
    char text[32];
    std::snprintf(text, sizeof text, "%04lld-%02u-%02uT%02llu:%02llu:%02lluZ", static_cast<long long>(y), m, d,
                  static_cast<unsigned long long>(in / 3600), static_cast<unsigned long long>(in / 60 % 60),
                  static_cast<unsigned long long>(in % 60));
    return text;
}

bool oneLine(std::string_view text, std::size_t bytes) {
    if (text.empty() || text.size() > bytes) return false;
    bool blank = true;
    for (const unsigned char c : text) {
        if (c < 0x20 || c == 0x7f) return false;
        if (c != ' ') blank = false;
    }
    return !blank;
}

std::string presenceLine(const Presence& presence, std::uint64_t now) {
    std::string line = dutyName(presence.duty);
    if (presence.until != 0) line += (presence.until <= now ? " (said until " : " until ") + utcOf(presence.until) +
        (presence.until <= now ? ")" : "");
    if (!presence.note.empty()) line += " (\"" + presence.note + "\")";
    return line;
}

void supersedeEndedWork(std::vector<std::string>& lines, const std::vector<std::string>& later, bool mark) {
    const auto keyOf = [](const std::string& line) {
        const auto end = line.find("): ");
        return end == std::string::npos ? std::string() : line.substr(0, end + 3);
    };
    for (const auto& update : later) {
        std::string line = update + (mark ? std::string(kEndedWorkUpdate) : std::string());
        const std::string key = keyOf(update);
        const auto it = key.empty() ? lines.end()
            : std::find_if(lines.begin(), lines.end(), [&](const std::string& l) { return l.starts_with(key); });
        if (it != lines.end()) *it = std::move(line);
        else lines.push_back(std::move(line));
    }
}

bool inFlight(const LedgerView& view) {
    return !view.owned.empty() || view.ownedFolded != 0 || !view.sent.empty() || !view.waiting.empty() ||
           !view.working.empty() || view.personQueued != 0 || !view.endedWork.empty();
}

std::string renderLedger(const LedgerView& view, std::string_view head, std::size_t sentNamed,
                         std::size_t othersNamed) {
    // New requests first: what changed (short), then who is waiting for the AI, then what it left running, then what
    // it sent that is not yet given, which after a long outage can be a long and old list (docs/coming-back.md).
    std::string out(head);
    const auto part = [&](std::string_view title) { out += "\n"; out += title; };
    if (!view.changed.empty()) {
        part("What changed while you were away:");
        for (const auto& line : view.changed) out += "\n- " + line;
    }
    if (!view.unavailable.empty()) {
        part("Collaborator availability:");
        for (const auto& line : view.unavailable) out += "\n- " + line;
    }
    if (!view.waiting.empty() || view.personQueued != 0) {
        part("Waiting for you, oldest first:");
        std::map<std::string, std::string> lastFrom;   // each sender's previous waiting message's sent time
        for (std::size_t i = 0; i < view.waiting.size(); ++i) {
            const auto& m = view.waiting[i];
            if (i == kMaxLedgerMail) {
                out += "\n- and " + std::to_string(view.waiting.size() - kMaxLedgerMail) + " more";
                break;
            }
            out += "\n- from " + m.who + ", sent " + m.sent + ", \"" + m.subject + "\"";
            if (const auto before = lastFrom.find(m.who); before != lastFrom.end())
                out += " (follows " + m.who + "'s message of " + before->second + ")";
            if (!m.where.empty()) out += " [" + m.where + "]";
            lastFrom[m.who] = m.sent;
        }
        if (view.personQueued != 0)
            out += "\n- the person: " + std::to_string(view.personQueued) +
                   (view.personQueued == 1 ? " prompt queued" : " prompts queued");
    }
    if (!view.endedWork.empty()) {
        part("What became of your previous drivers' background work, not yet confirmed received:");
        for (const auto& line : view.endedWork) out += "\n" + line;
    }
    if (!view.working.empty() || !view.owned.empty() || view.ownedFolded != 0) {
        part("What you left running:");
        for (const auto& line : view.working) out += "\n- " + line;
        for (const auto& own : view.owned) {
            out += "\n- " + own.id + ": " + own.what + " (declared " + utcOf(own.since);
            if (own.until != 0)
                out += own.until <= view.now ? ", past its until time " + utcOf(own.until) : ", until " + utcOf(own.until);
            out += "). To stop: " + (own.howToStop.empty() ? std::string("not given") : own.howToStop) +
                   ". Its state now: unknown to nexus, which cannot see it; check it before starting it again";
        }
        if (view.ownedFolded != 0)
            out += "\n- and " + std::to_string(view.ownedFolded) +
                   " more you declared, named in an earlier summary and unchanged since; nexus_own list names every one";
    }
    if (!view.others.empty()) {
        const std::size_t named = std::min(othersNamed, view.others.size());
        part(named < view.others.size()
                 ? "Your other conversations, not working now (" + std::to_string(view.others.size()) +
                       "; the newest " + std::to_string(named) + " named here, up to " +
                       std::to_string(kMaxLedgerMail) + " in nexus_own list):"
                 : std::string("Your other conversations, not working now:"));
        for (std::size_t i = view.others.size() - named; i < view.others.size(); ++i) out += "\n- " + view.others[i];
    }
    if (!view.sent.empty()) {
        const std::size_t named = std::min(sentNamed, view.sent.size());
        part(named < view.sent.size()
                 ? "You sent " + std::to_string(view.sent.size()) + " messages not yet given to their recipients; " +
                       (named == 0 ? std::string("none named here")
                                   : "the newest " + std::to_string(named) + " named here") +
                       ", every one in nexus_own list, each one's place by nexus_bus_status delivery with its id:"
                 : std::string("You sent, not yet given to its recipient:"));
        for (std::size_t i = view.sent.size() - named; i < view.sent.size(); ++i) {
            const auto& m = view.sent[i];
            out += "\n- to " + m.who + ", sent " + m.sent + ", \"" + m.subject + "\"";
            if (!m.id.empty()) out += " (id " + m.id + ")";
            out += ": " + m.where;
        }
    }
    if (!inFlight(view)) out += "\nNothing is in flight.";
    out += "\nYour presence: " + presenceLine(view.presence, view.now) + ".";
    return out;
}

} // namespace nexus::sync
