#include "sync/notes.h"
#include "sync/bus_envelope.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <iterator>
#include <limits>

#include "sync/codec.h"

namespace nexus::sync {

namespace {

// Days from 1970-01-01 to the civil date (Howard Hinnant's days_from_civil).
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

bool digits(const std::string& s, std::size_t at, std::size_t n, unsigned& out) {
    if (at + n > s.size()) return false;
    out = 0;
    for (std::size_t i = at; i < at + n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        out = out * 10 + static_cast<unsigned>(s[i] - '0');
    }
    return true;
}

std::string firstLine(const std::string& text) {
    std::string line = text.substr(0, text.find('\n'));
    if (characters(line) > 100) {
        std::size_t count = 0, i = 0;
        for (; i < line.size(); ++i)
            if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80 && ++count > 97) break;
        line = line.substr(0, i) + "...";
    }
    return line;
}

bool plainName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." && name.find('/') == name.npos && name.size() <= 255 &&
           name.find('\0') == name.npos;
}

std::string numbered(Notes& notes, const char* prefix) {
    return prefix + (notes.epoch.empty() ? std::string() : notes.epoch + "-") + std::to_string(notes.next++);
}

// ---- The stored form: "nexus-notes <version>\n", then fields, each <length>:<bytes>, records starting with a kind
// field. Version 1: next, epoch, wake, wake-session and note. Version 2 adds wake-every (a timer's period and first
// time), and is written only while a timer is pending: a store with none stays version 1, which every build reads, so a
// rollback to a build from before timers loses nothing unless a timer was set since (docs/notes.md, "Timers").

void field(std::string& out, const std::string& v) {
    out += std::to_string(v.size());
    out += ':';
    out += v;
}
void field(std::string& out, std::uint64_t v) { field(out, std::to_string(v)); }

struct Fields {
    const std::string& s;
    std::size_t at;
    bool ok = true;
    bool done() const { return at >= s.size(); }
    std::string str() {
        const auto colon = s.find(':', at);
        if (!ok || colon == s.npos || colon == at) {
            ok = false;
            return {};
        }
        std::size_t n = 0;
        const auto r = std::from_chars(s.data() + at, s.data() + colon, n);
        if (r.ec != std::errc{} || r.ptr != s.data() + colon || n > s.size() - colon - 1) {
            ok = false;
            return {};
        }
        std::string v = s.substr(colon + 1, n);
        at = colon + 1 + n;
        return v;
    }
    std::uint64_t num() {
        const std::string v = str();
        std::uint64_t n = 0;
        if (!ok || v.empty()) {
            ok = false;
            return 0;
        }
        const auto r = std::from_chars(v.data(), v.data() + v.size(), n);
        if (r.ec != std::errc{} || r.ptr != v.data() + v.size()) ok = false;
        return n;
    }
};

constexpr const char* kHeader = "nexus-notes 1\n";
constexpr const char* kHeader2 = "nexus-notes 2\n";

} // namespace

std::string utcTime(std::uint64_t unixMs) {
    if (unixMs == 0) return {};
    const std::int64_t secs = static_cast<std::int64_t>(unixMs / 1000);
    std::int64_t y;
    unsigned m, d;
    civilFromDays(secs / 86400, y, m, d);
    const std::int64_t rem = secs % 86400;
    char text[40];
    std::snprintf(text, sizeof text, "%04lld-%02u-%02uT%02lld:%02lld:%02lldZ", static_cast<long long>(y), m, d,
                  static_cast<long long>(rem / 3600), static_cast<long long>(rem / 60 % 60),
                  static_cast<long long>(rem % 60));
    return text;
}

std::string utcMinute(std::uint64_t unixMs) {
    const std::string t = utcTime(unixMs);   // "YYYY-MM-DDTHH:MM:SSZ"
    return t.empty() ? t : t.substr(0, 10) + " " + t.substr(11, 5) + " UTC";
}

std::optional<std::uint64_t> parseUtc(const std::string& s) {
    unsigned y, mo, d, h, mi, sec = 0;
    if (!digits(s, 0, 4, y) || s.size() < 17 || s[4] != '-' || !digits(s, 5, 2, mo) || s[7] != '-' ||
            !digits(s, 8, 2, d) || (s[10] != 'T' && s[10] != ' ') || !digits(s, 11, 2, h) || s[13] != ':' ||
            !digits(s, 14, 2, mi))
        return std::nullopt;
    std::size_t at = 16;
    if (at < s.size() && s[at] == ':') {
        if (!digits(s, at + 1, 2, sec)) return std::nullopt;
        at += 3;
    }
    if (at + 1 != s.size() || s[at] != 'Z') return std::nullopt;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || h > 23 || mi > 59 || sec > 59) return std::nullopt;
    static constexpr unsigned kDays[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (d > kDays[mo - 1] || (mo == 2 && d == 29 && !leap)) return std::nullopt;
    const std::int64_t days = daysFromCivil(y, mo, d);
    return static_cast<std::uint64_t>((days * 86400 + h * 3600 + mi * 60 + sec) * 1000);
}

std::optional<std::uint64_t> parseDuration(const std::string& s) {
    if (s.empty()) return std::nullopt;
    std::uint64_t total = 0;
    std::size_t at = 0;
    while (at < s.size()) {
        std::uint64_t n = 0;
        const auto r = std::from_chars(s.data() + at, s.data() + s.size(), n);
        if (r.ec != std::errc{} || r.ptr == s.data() + at || r.ptr == s.data() + s.size() || n > 1'000'000)
            return std::nullopt;
        at = static_cast<std::size_t>(r.ptr - s.data());
        const char unit = s[at++];
        const std::uint64_t scale = unit == 's' ? 1000 : unit == 'm' ? 60'000 : unit == 'h' ? 3'600'000 :
                                    unit == 'd' ? 86'400'000 : 0;
        if (scale == 0) return std::nullopt;
        const std::uint64_t term = n * scale;
        if (term > std::numeric_limits<std::uint64_t>::max() - total) return std::nullopt;
        total += term;
    }
    if (total == 0) return std::nullopt;
    return total;
}

std::string durationText(std::uint64_t ms) {
    std::string out;
    for (const auto& [unit, scale] : {std::pair{'d', 86'400'000ull}, {'h', 3'600'000ull}, {'m', 60'000ull}, {'s', 1000ull}}) {
        if (ms >= scale) {
            out += std::to_string(ms / scale) + unit;
            ms %= scale;
        }
    }
    return out.empty() ? std::string("0s") : out;
}

std::size_t characters(const std::string& text) {
    std::size_t n = 0;
    for (const char c : text) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    return n;
}

std::optional<std::uint64_t> wakeTime(const std::string& at, const std::string& in, std::uint64_t now,
                                      std::string* why) {
    const auto refuse = [&](const std::string& w) -> std::optional<std::uint64_t> {
        if (why) *why = w;
        return std::nullopt;
    };
    if (!at.empty() && !in.empty()) return refuse("Give `at` or `in`, not both.");
    std::uint64_t due = 0;
    if (!at.empty()) {
        const auto t = parseUtc(at);
        if (!t) return refuse("Give `at` as a UTC time, such as 2026-12-02T16:45Z (the Z is required: times are UTC).");
        if (*t <= now) return refuse("That time, " + utcTime(*t) + ", has passed; it is " + utcTime(now) + " now.");
        due = *t;
    } else {
        const auto d = parseDuration(in);
        if (!d) return refuse("Give `in` as a duration, such as 40m, 2h, 1h30m or 3d.");
        due = now + *d;
    }
    if (due > now + kMaxWakeAheadMs)
        return refuse("A wake can be set at most 30 days ahead, so before " + utcTime(now + kMaxWakeAheadMs) + ".");
    return due;
}

std::optional<WakeTime> wakeSchedule(const std::string& at, const std::string& in, const std::string& every,
                                     const std::string& key, std::uint64_t now, std::string* why) {
    const auto refuse = [&](const std::string& w) -> std::optional<WakeTime> {
        if (why) *why = w;
        return std::nullopt;
    };
    if (every.empty()) {
        const auto due = wakeTime(at, in, now, why);
        if (!due) return std::nullopt;
        return WakeTime{*due, 0};
    }
    const auto period = parseDuration(every);
    if (!period) return refuse("Give `every` as a duration, such as 30m, 6h, 1d or 7d.");
    if (*period < kMinEveryMs || *period > kMaxEveryMs)
        return refuse("A timer repeats every 5m at the least and every 30d at the most; " + every + " is " +
                      (*period < kMinEveryMs ? "shorter" : "longer") + ".");
    if (key.empty())
        return refuse("A timer needs a key (a slug, such as daily-review), so that setting it again replaces it rather "
                      "than stacking a second one.");
    if (at.empty() && in.empty()) return WakeTime{now + *period, *period};   // kMaxEveryMs is within 30 days
    const auto due = wakeTime(at, in, now, why);
    if (!due) return std::nullopt;
    return WakeTime{*due, *period};
}

std::uint64_t nextDue(std::uint64_t start, std::uint64_t every, std::uint64_t now) {
    if (every == 0 || now < start) return start;
    return start + ((now - start) / every + 1) * every;
}

bool wakeKey(const std::string& key) {
    return !key.empty() && key.size() <= 64 && key[0] != '-' &&
           key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos;
}

std::string postWake(Notes& notes, const std::string& author, const std::string& to, const std::string& subject,
                     const std::string& body, std::uint64_t due, std::uint64_t now, bool toIsAI, std::string* why,
                     const std::string& key, std::string* replaced, std::uint64_t session, std::uint64_t every) {
    const auto refuse = [&](const std::string& w) {
        if (why) *why = w;
        return std::string();
    };
    if (to != author && !toIsAI)
        return refuse("A timed message goes to yourself or to one AI of this nexus; " + to + " is not one.");
    if (!codec::tableText(subject) || !codec::tableText(body)) return refuse("A timed message's text is UTF-8.");
    if (characters(subject) + characters(body) > kMaxNoteChars)
        return refuse("A timed message is at most " + std::to_string(kMaxNoteChars) + " characters, subject and text.");
    if (due <= now || due > now + kMaxWakeAheadMs) return refuse("A wake is due after now and within 30 days.");
    if (!key.empty() && !wakeKey(key))
        return refuse("A wake's key is a slug: a-z, 0-9 and -, at most 64 characters, not starting with -.");
    if (every != 0 && key.empty())
        return refuse("A timer needs a key (a slug, such as daily-review), so that setting it again replaces it rather "
                      "than stacking a second one.");
    if (every != 0 && (every < kMinEveryMs || every > kMaxEveryMs))
        return refuse("A timer repeats every 5m at the least and every 30d at the most.");
    // A key names one wake of its author's; of a wake an AI sets for itself, one per session it comes back to, so that
    // two sessions of one AI keep their timers apart (AGENTS.md "Sessions").
    const std::uint64_t comesTo = to == author ? session : 0;
    const auto same = std::find_if(notes.wakes.begin(), notes.wakes.end(), [&](const Wake& w) {
        return !key.empty() && w.author == author && w.key == key && w.session == comesTo;
    });
    const auto open = std::count_if(notes.wakes.begin(), notes.wakes.end(),
                                    [&](const Wake& w) { return w.author == author; }) - (same != notes.wakes.end());
    if (static_cast<std::size_t>(open) >= kMaxPendingWakesPerAuthor)
        return refuse("You have " + std::to_string(kMaxPendingWakesPerAuthor) + " timed messages pending, the most one AI may "
                      "have; cancel one (nexus_bus_status scheduled lists them) or wait for one to be delivered.");
    Wake w{numbered(notes, "nw-"), author, to, now, due, subject, body, key, comesTo, every, every != 0 ? due : 0};
    if (same != notes.wakes.end()) {
        if (replaced) *replaced = same->id;
        notes.wakes.erase(same);
    }
    notes.wakes.push_back(w);
    return w.id;
}

std::vector<Wake> dueWakes(const Notes& notes, std::uint64_t now) {
    std::vector<Wake> due;
    for (const Wake& w : notes.wakes)
        if (w.due <= now) due.push_back(w);
    std::stable_sort(due.begin(), due.end(), [](const Wake& a, const Wake& b) { return a.due < b.due; });
    return due;
}

WakeStep wakeStep(bool recipientBusy, bool delivered) {
    if (delivered) return WakeStep::Done;
    return recipientBusy ? WakeStep::Wait : WakeStep::Deliver;
}

std::string deliveryId(const Wake& w) {
    return w.every == 0 ? w.id : w.id + "@" + std::to_string(w.due);
}

bool wakeDelivered(Notes& notes, const std::string& id, std::uint64_t now) {
    const auto it = std::find_if(notes.wakes.begin(), notes.wakes.end(), [&](const Wake& w) { return w.id == id; });
    if (it == notes.wakes.end()) return false;
    if (it->every == 0) {
        notes.wakes.erase(it);
        return true;
    }
    it->due = nextDue(it->start, it->every, std::max(now, it->due));
    return true;
}

bool removeWake(Notes& notes, const std::string& id) {
    const auto it = std::find_if(notes.wakes.begin(), notes.wakes.end(), [&](const Wake& w) { return w.id == id; });
    if (it == notes.wakes.end()) return false;
    notes.wakes.erase(it);
    return true;
}

std::string dropWakeGone(Notes& notes, const std::string& id, std::uint64_t now, bool tellAuthor, bool* removed) {
    if (removed) *removed = false;
    const auto it = std::find_if(notes.wakes.begin(), notes.wakes.end(), [&](const Wake& w) { return w.id == id; });
    if (it == notes.wakes.end()) return std::string();
    const Wake gone = *it;
    notes.wakes.erase(it);
    if (removed) *removed = true;
    if (!tellAuthor || gone.author == gone.to || gone.author == kNexusAuthor) return std::string();
    // Its subject, cut to a line's worth at a character's edge, names it; the id is what scheduled showed.
    std::string subject = gone.subject;
    if (subject.size() > 200) {
        std::size_t cut = 200;
        while (cut > 0 && (static_cast<unsigned char>(subject[cut]) & 0xC0) == 0x80) --cut;
        subject = subject.substr(0, cut) + "...";
    }
    const std::string what = gone.every == 0 ? "timed message " : "timer (every " + durationText(gone.every) + ", key " +
                                                                      gone.key + ") ";
    return postNexusNote(notes, gone.author, "Your " + what + gone.id + " to " + gone.to + " was dropped",
                         "Your " + what + gone.id + " to " + gone.to + " (\"" + subject + "\") was dropped, undelivered: " +
                             gone.to + " is no longer an AI of this nexus. Nothing of it will come again; set it anew "
                             "to another AI if it is still wanted.",
                         now);
}

std::string postNexusNote(Notes& notes, const std::string& to, const std::string& subject, const std::string& body,
                          std::uint64_t now) {
    std::string text = body;
    if (characters(subject) + characters(text) > kMaxNoteChars) {
        std::size_t cut = std::min(text.size(), kMaxNoteChars > characters(subject) + 3 ?
                                                    kMaxNoteChars - characters(subject) - 3 : std::size_t{0});
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
        text = text.substr(0, cut) + "...";
    }
    Wake w{numbered(notes, "nw-"), kNexusAuthor, to, now, now, subject, text, {}, 0, 0, 0};
    notes.wakes.push_back(w);
    return w.id;
}

bool cancelWake(Notes& notes, const std::string& ai, const std::string& id, std::string* why) {
    const auto it = std::find_if(notes.wakes.begin(), notes.wakes.end(), [&](const Wake& w) { return w.id == id; });
    if (it == notes.wakes.end() || (it->author != ai && it->to != ai)) {
        if (why) *why = "No pending timed message " + id + " of yours: it was delivered, cancelled, or is not yours "
                        "(nexus_bus_status scheduled lists yours).";
        return false;
    }
    notes.wakes.erase(it);
    return true;
}

std::size_t cancelSelfWakes(Notes& notes, const std::string& ai) {
    return static_cast<std::size_t>(std::erase_if(notes.wakes, [&](const Wake& w) {
        return w.author == ai && w.to == ai;
    }));
}

std::uint64_t waitingUntil(const Notes& notes, const std::string& ai) {
    std::uint64_t until = 0;
    for (const Wake& w : notes.wakes)
        if (w.author == ai && w.to == ai && w.every == 0 && (until == 0 || w.due < until)) until = w.due;
    return until;
}

std::string wakePrompt(const Wake& w) {
    // Its author's words between the marks of a bus envelope (sync/bus_envelope.h), as any message from an AI: nothing
    // in a note reads as the person's or as nexus's.
    // A timer says so, with its key and period, so the AI knows it comes again (and how to stop it).
    const std::string head = w.every == 0
        ? "Note from " + w.author + ", set for " + utcTime(w.due) + " (posted " + utcTime(w.posted) + "; id " + w.id + ")"
        : "Timer from " + w.author + ", due " + utcTime(w.due) + ", repeating every " + durationText(w.every) +
              " (key " + w.key + "; set " + utcTime(w.posted) + "; id " + w.id + ", which cancel takes to stop it)";
    return busPrompt(BusEnvelope{head, w.author, {}, w.subject, w.body, {}, {}});
}

bool overdue(const Wake& w, std::uint64_t now) { return w.every == 0 && w.due <= now && now - w.due >= kOverdueMs; }

std::string batchId(const std::vector<Wake>& ws) {
    std::string id;
    for (const Wake& w : ws) id += (id.empty() ? "" : "+") + deliveryId(w);
    return id;
}

bool receiptNames(const std::string& receipt, const std::string& id) {
    if (id.empty()) return false;
    for (std::size_t at = 0; at <= receipt.size();) {
        const auto end = std::min(receipt.find('+', at), receipt.size());
        if (receipt.compare(at, end - at, id) == 0 && end - at == id.size()) return true;
        at = end + 1;
    }
    return false;
}

namespace {

// "OVERDUE: due 2026-12-02T09:26:40Z (2d23h ago; set 2026-12-01T18:00:00Z)": nexus's own words. The subject and text
// are its author's, so the prompt gives them only inside the wake's own envelope (AGENTS.md, BUS-1); the transcript
// shows the subject here.
std::string overdueLine(const Wake& w, std::uint64_t now) {
    std::string late = durationText(now >= w.due ? now - w.due : 0);
    // Minutes are enough to say how late it is.
    if (const auto s = late.find_last_of("dhm"); s != std::string::npos && late.back() == 's') late.resize(s + 1);
    return "OVERDUE: due " + utcTime(w.due) + " (" + late + " ago; set " + utcTime(w.posted) + ")";
}

std::string overdueHead(std::size_t n) {
    if (n == 1)
        return "A timed message came due while you were away or busy. It is marked OVERDUE with the time it was due, how "
               "late it is and when it was set, then its subject and text as its author wrote them; weigh whether it is "
               "still wanted now.";
    return std::to_string(n) + " timed messages came due while you were away or busy. nexus gives them here together, "
           "in one turn, earliest first, each marked OVERDUE with the time it was due, how late it is and when it was "
           "set, then its subject and text as its author wrote them; weigh whether each is still wanted now.";
}

// "[2 of 3] " before each of a batch's; nothing before one alone.
std::string overdueIndex(std::size_t i, std::size_t n) {
    return n == 1 ? std::string() : "[" + std::to_string(i + 1) + " of " + std::to_string(n) + "] ";
}

} // namespace

std::string overduePrompt(const std::vector<Wake>& ws, std::uint64_t now) {
    std::string out = overdueHead(ws.size());
    for (std::size_t i = 0; i < ws.size(); ++i)
        out += "\n\n" + overdueIndex(i, ws.size()) + overdueLine(ws[i], now) + "\n" + wakePrompt(ws[i]);
    return out;
}

std::string overdueDisplay(const std::vector<Wake>& ws, std::uint64_t now) {
    std::string out = overdueHead(ws.size());
    for (std::size_t i = 0; i < ws.size(); ++i)
        out += "\n\n" + overdueIndex(i, ws.size()) + overdueLine(ws[i], now) + ", from " + ws[i].author + " (id " +
               ws[i].id + ")\n\n" + ws[i].subject + "\n\n" + ws[i].body;
    return out;
}

std::string scheduledText(const Notes& notes, const std::string& ai, std::uint64_t here) {
    std::string out;
    std::size_t n = 0;
    std::vector<const Wake*> mine;
    for (const Wake& w : notes.wakes)
        if (w.author == ai || w.to == ai) mine.push_back(&w);
    std::stable_sort(mine.begin(), mine.end(), [](const Wake* a, const Wake* b) { return a->due < b->due; });
    for (const Wake* w : mine) {
        ++n;
        out += "\n" + w->id + "  " + utcTime(w->due) + "  " +
               (w->author == ai ? (w->to == ai ? std::string("to yourself") : "to " + w->to) : "from " + w->author) +
               (w->every == 0 ? std::string() : "  every " + durationText(w->every)) +
               (w->key.empty() ? std::string() : "  key " + w->key) +
               (here != 0 && w->author == ai && w->to == ai && w->session != 0 && w->session != here ?
                    std::string("  set in another session") : std::string()) +
               "  " + firstLine(w->subject);
    }
    return n == 0 ? std::string("No timed messages pending.") : "Pending " + std::to_string(n) + out;
}

bool sees(const BoardNote& n, const std::string& ai) { return n.to.empty() || n.author == ai || n.to == ai; }

std::string postNote(Notes& notes, const std::string& author, const std::string& to, const std::string& text,
                     const std::vector<NoteFile>& files, std::uint64_t now, bool toIsAI, std::string* why) {
    const auto refuse = [&](const std::string& w) {
        if (why) *why = w;
        return std::string();
    };
    if (!to.empty() && to != author && !toIsAI)
        return refuse("Post to an AI of this nexus, to yourself, or (no `to`) to the shared board; " + to +
                      " is not one.");
    if (text.find_first_not_of(" \t\r\n") == text.npos) return refuse("A note needs text.");
    if (!codec::tableText(text)) return refuse("A note's text is UTF-8.");
    if (characters(text) > kMaxNoteChars)
        return refuse("A note is at most " + std::to_string(kMaxNoteChars) + " characters.");
    if (files.size() > kMaxFilesPerNote)
        return refuse("A note carries at most " + std::to_string(kMaxFilesPerNote) + " files.");
    std::uint64_t total = 0;
    for (const NoteFile& f : files) {
        if (f.size > kMaxFileBytes) return refuse(f.name + " is over 10 MB, the most one attached file may be.");
        total += f.size;
    }
    if (total > kMaxNoteBytes) return refuse("The files come to over 50 MB, the most one note may carry.");
    // No cap on how many notes one AI has open: "There should be no limit to board size" (Glenn, 2026-12-12).
    BoardNote b{numbered(notes, "nb-"), author, to == author ? author : to, now, text, files, {}, 0};
    notes.board.push_back(b);
    return b.id;
}

const BoardNote* noteFor(const Notes& notes, const std::string& ai, const std::string& id, std::string* why) {
    for (const BoardNote& n : notes.board) {
        if (n.id != id || !sees(n, ai)) continue;
        if (!n.takenBy.empty()) {
            if (why) *why = id + " was already taken by " + n.takenBy + " at " + utcTime(n.takenAt) + ".";
            return nullptr;
        }
        return &n;
    }
    if (why) *why = "No note " + id + " on your board (nexus_bus_status board lists it).";
    return nullptr;
}

bool takeNote(Notes& notes, const std::string& ai, const std::string& id, std::uint64_t now, std::string* why) {
    // One step: the check and the mark together, so of two takers exactly one wins (models/Notes.tla OneTaker).
    if (noteFor(notes, ai, id, why) == nullptr) return false;
    for (BoardNote& n : notes.board) {
        if (n.id != id) continue;
        n.takenBy = ai;
        n.takenAt = now;
    }
    return true;
}

void dropOldTaken(Notes& notes, std::uint64_t now) {
    std::erase_if(notes.board, [&](const BoardNote& n) { return !n.takenBy.empty() && n.takenAt + kTakenKeptMs < now; });
}

namespace {

// 1536 -> "1.5 KB": one decimal, binary units, as the board's refusals say sizes.
std::string bytesText(std::uint64_t bytes) {
    static const char* const units[] = {"bytes", "KB", "MB", "GB", "TB", "PB"};
    std::size_t u = 0;
    std::uint64_t whole = bytes, rest = 0;
    while (whole >= 1024 && u + 1 < std::size(units)) {
        rest = whole % 1024;
        whole /= 1024;
        ++u;
    }
    if (u == 0) return std::to_string(bytes) + " bytes";
    return std::to_string(whole) + "." + std::to_string(rest * 10 / 1024) + " " + units[u];
}

} // namespace

std::string boardDiskRefusal(std::uint64_t freeBytes, std::uint64_t totalBytes) {
    if (totalBytes == 0) return std::string();
    // freeBytes * 100 < totalBytes * kBoardFreeFloorPercent, without overflow: floor = ceil(total * pct / 100).
    const std::uint64_t floor = totalBytes / 100 * kBoardFreeFloorPercent +
                                ((totalBytes % 100) * kBoardFreeFloorPercent + 99) / 100;
    if (freeBytes >= floor) return std::string();
    return "Nothing was posted: the server's disk has " + bytesText(freeBytes) + " free of " + bytesText(totalBytes) +
           ", under the " + std::to_string(kBoardFreeFloorPercent) + "% the board keeps free. Take notes you no longer "
           "need off the board (board take <id>; their files go with them), or ask the person to free space on the "
           "server's disk, then post again.";
}

std::string boardText(const Notes& notes, const std::string& ai, bool all) {
    std::string shared, forYou, priv, posted;
    // Newest first: the board is in posting order.
    std::size_t shown = 0, more = 0;
    for (auto it = notes.board.rbegin(); it != notes.board.rend(); ++it) {
        const BoardNote& n = *it;
        if (!sees(n, ai) || (!all && !n.takenBy.empty())) continue;
        if (!all && shown == kBoardShown) {
            ++more;
            continue;
        }
        ++shown;
        const std::string line = "\n" + n.id + "  " + utcTime(n.posted) + "  from " + n.author +
            (n.to.empty() || n.to == ai ? std::string() : " to " + n.to) +
            (n.files.empty() ? std::string() : "  [" + std::to_string(n.files.size()) + " file" +
             (n.files.size() == 1 ? "" : "s") + "]") +
            (n.takenBy.empty() ? std::string() : "  taken by " + n.takenBy + " at " + utcTime(n.takenAt)) + "  " +
            firstLine(n.text);
        if (n.to.empty()) shared += line;
        else if (n.author == ai && n.to == ai) priv += line;
        else if (n.to == ai) forYou += line;
        else posted += line;
    }
    const auto section = [](const char* title, const std::string& lines) {
        return std::string(title) + (lines.empty() ? "\n(none)" : lines);
    };
    std::string out = section("Shared", shared) + "\n\n" + section("For you", forYou) + "\n\n" + section("Private", priv);
    if (!posted.empty()) out += "\n\n" + section("Posted by you for others", posted);
    if (more != 0)
        out += "\n\n" + std::to_string(more) + " more open note" + (more == 1 ? "" : "s") + " not shown; board all " +
               "lists every note, the taken ones too.";
    return out;
}

std::string readText(const BoardNote& n) {
    std::string out = n.id + " from " + n.author + " " +
        (n.to.empty() ? std::string("on the shared board") : n.to == n.author ? "(private)" : "to " + n.to) +
        ", posted " + utcTime(n.posted) + "\n\n" + n.text;
    if (!n.files.empty()) {
        out += "\n\nFiles (board save " + n.id + " [<name>] copies them into your work directory):";
        for (const NoteFile& f : n.files) out += "\n  " + f.name + "  " + std::to_string(f.size) + " bytes";
    }
    return out;
}

std::string encodeNotes(const Notes& notes) {
    const bool timers = std::any_of(notes.wakes.begin(), notes.wakes.end(), [](const Wake& w) { return w.every != 0; });
    std::string out = timers ? kHeader2 : kHeader;
    field(out, "next");
    field(out, notes.next);
    field(out, "epoch");
    field(out, notes.epoch);
    for (const Wake& w : notes.wakes) {
        field(out, "wake");
        for (const std::string* s : {&w.id, &w.author, &w.to}) field(out, *s);
        field(out, w.posted);
        field(out, w.due);
        field(out, w.subject);
        field(out, w.body);
        field(out, w.key);
        if (w.session != 0) {
            field(out, "wake-session");
            field(out, w.id);
            field(out, w.session);
        }
        if (w.every != 0) {
            field(out, "wake-every");
            field(out, w.id);
            field(out, w.every);
            field(out, w.start);
        }
    }
    for (const BoardNote& n : notes.board) {
        field(out, "note");
        for (const std::string* s : {&n.id, &n.author, &n.to}) field(out, *s);
        field(out, n.posted);
        field(out, n.text);
        field(out, n.takenBy);
        field(out, n.takenAt);
        field(out, static_cast<std::uint64_t>(n.files.size()));
        for (const NoteFile& f : n.files) {
            field(out, f.name);
            field(out, f.size);
        }
    }
    return out;
}

std::optional<Notes> decodeNotes(const std::string& text) {
    // Version 1 and 2 have headers of one length; a version 1 file is read as it is (it holds no timer).
    const bool v2 = text.starts_with(kHeader2);
    if (!v2 && !text.starts_with(kHeader)) return std::nullopt;
    Notes notes;
    Fields f{text, std::string(kHeader).size()};
    while (f.ok && !f.done()) {
        const std::string kind = f.str();
        if (kind == "next") {
            notes.next = f.num();
        } else if (kind == "epoch") {
            notes.epoch = f.str();
        } else if (kind == "wake") {
            Wake w;
            w.id = f.str();
            w.author = f.str();
            w.to = f.str();
            w.posted = f.num();
            w.due = f.num();
            w.subject = f.str();
            w.body = f.str();
            w.key = f.str();
            notes.wakes.push_back(std::move(w));
        } else if (kind == "wake-session") {
            const std::string id = f.str();
            const std::uint64_t session = f.num();
            if (notes.wakes.empty() || notes.wakes.back().id != id) return std::nullopt;   // follows its wake
            notes.wakes.back().session = session;
        } else if (kind == "wake-every" && v2) {
            const std::string id = f.str();
            const std::uint64_t every = f.num();
            const std::uint64_t start = f.num();
            // Follows its wake; a period this build would take, and a cadence its due is on.
            if (!f.ok || notes.wakes.empty() || notes.wakes.back().id != id || every < kMinEveryMs ||
                    every > kMaxEveryMs || start > notes.wakes.back().due || (notes.wakes.back().due - start) % every != 0)
                return std::nullopt;
            notes.wakes.back().every = every;
            notes.wakes.back().start = start;
        } else if (kind == "note") {
            BoardNote n;
            n.id = f.str();
            if (!f.ok || !plainName(n.id)) return std::nullopt;
            n.author = f.str();
            n.to = f.str();
            n.posted = f.num();
            n.text = f.str();
            n.takenBy = f.str();
            const std::string at = f.str();
            if (!at.empty()) {
                const auto r = std::from_chars(at.data(), at.data() + at.size(), n.takenAt);
                if (r.ec != std::errc{} || r.ptr != at.data() + at.size()) return std::nullopt;
            }
            const std::uint64_t count = f.num();
            if (count > kMaxFilesPerNote) return std::nullopt;   // never a note this build would post
            for (std::uint64_t i = 0; f.ok && i < count; ++i) {
                NoteFile file;
                file.name = f.str();
                if (!f.ok || !plainName(file.name)) return std::nullopt;
                file.size = f.num();
                n.files.push_back(std::move(file));
            }
            notes.board.push_back(std::move(n));
        } else {
            return std::nullopt;
        }
    }
    if (!f.ok) return std::nullopt;
    return notes;
}

} // namespace nexus::sync
