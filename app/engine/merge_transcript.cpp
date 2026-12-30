// /merge's pure transcript work (merge_transcript.h; v1.0.80 src/sync/merge.cpp).
#include "app/engine/merge_transcript.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <map>
#include <sstream>
#include <tuple>

namespace nexus::app::engine::merge {

std::string label(std::string_view ai, std::uint64_t id) {
    return std::string(ai) + "." + std::to_string(id);
}

std::uint64_t labelled(std::string_view ai, std::string_view text) {
    if (text.size() <= ai.size() + 1 || text.substr(0, ai.size()) != ai || text[ai.size()] != '.') return 0;
    const auto digits = text.substr(ai.size() + 1);
    if (digits.size() > 19 || digits.front() == '0') return 0;
    std::uint64_t id = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') return 0;
        id = id * 10 + static_cast<std::uint64_t>(c - '0');
    }
    return id;
}

std::vector<Line> interleave(const std::vector<Stream>& streams) {
    struct Keyed {
        std::uint64_t ms;
        std::size_t stream;
        std::size_t at;
        Line line;
    };
    std::vector<Keyed> all;
    for (std::size_t s = 0; s < streams.size(); ++s) {
        const Stream& stream = streams[s];
        std::uint64_t last = 0;
        std::size_t at = 0;
        for (const TranscriptItem* e : stream.entries) {
            if (e == nullptr) continue;
            // A session's own order always stands: an entry with no time, or a time before the entry above it (a
            // clock set back), takes the time of the one above.
            last = std::max(last, e->at_ms);
            if (e->text.empty()) continue;
            all.push_back({last, s, at++, Line{stream.label, last, e->kind, e->text, false, e->peer}});
        }
        for (const auto& prompt : stream.queued)
            all.push_back({last, s, at++, Line{stream.label, last, Kind::UserPrompt, prompt, true, false}});
    }
    std::stable_sort(all.begin(), all.end(), [](const Keyed& a, const Keyed& b) {
        return std::tie(a.ms, a.stream, a.at) < std::tie(b.ms, b.stream, b.at);
    });
    std::vector<Line> out;
    out.reserve(all.size());
    for (auto& k : all) out.push_back(std::move(k.line));
    return out;
}

namespace {

// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm), for the day lines.
std::string day(std::uint64_t ms) {
    const long long z0 = static_cast<long long>(ms / 86'400'000ull) + 719468;
    const long long era = z0 / 146097;
    const long long doe = z0 - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    const long long d = doy - (153 * mp + 2) / 5 + 1;
    const long long m = mp < 10 ? mp + 3 : mp - 9;
    const long long y = yoe + era * 400 + (m <= 2 ? 1 : 0);
    std::ostringstream out;  // as %04lld-%02lld-%02lld, with no upper bound on the year
    out << std::setfill('0') << std::setw(4) << y << '-' << std::setw(2) << m << '-' << std::setw(2) << d;
    return out.str();
}

std::string clock(std::uint64_t ms) {
    if (ms == 0) return "--:--Z";
    const std::uint64_t minutes = (ms / 60'000ull) % (24 * 60);
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02u:%02uZ", static_cast<unsigned>(minutes / 60), static_cast<unsigned>(minutes % 60));
    return buf;
}

// Every break a model may read as a new line starts an indented one (v1's audit BUS-1 rule), so nothing an entry
// holds can stand at a line's start and read as "[rowan.112 ...]" of its own.
std::string summaryLines(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    const auto at = [&text](std::size_t i) { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u; };
    while (!text.empty()) {
        std::size_t n = 0;
        if (at(0) == '\r') n = at(1) == '\n' ? 2 : 1;
        else if (at(0) == '\n' || at(0) == '\v' || at(0) == '\f') n = 1;
        else if (at(0) == 0xc2 && at(1) == 0x85) n = 2;
        else if (at(0) == 0xe2 && at(1) == 0x80 && (at(2) == 0xa8 || at(2) == 0xa9)) n = 3;
        if (n != 0) {
            out += "\n  ";
            text.remove_prefix(n);
        } else {
            out.push_back(text.front());
            text.remove_prefix(1);
        }
    }
    return out;
}

const char* who(const Line& line) {
    if (line.queued) return "person (queued, never sent)";
    switch (line.kind) {
        case Kind::UserPrompt: return "person";
        case Kind::AiText: return line.peer ? "message" : "ai";
        case Kind::Notice: return "nexus";
        case Kind::Tool: return "tool";
        case Kind::Bus: return "message";
    }
    return "nexus";
}

// The trim's tool-output-first rule: tool lines go before any other kind (v1.0.80 merge.cpp).
bool isToolLine(const Line& line) {
    return line.kind == Kind::Tool;
}

// The last `most` bytes of `text`, cut at the start of a UTF-8 character.
std::string tail(const std::string& text, std::size_t most) {
    if (text.size() <= most) return text;
    std::size_t from = text.size() - most;
    while (from < text.size() && (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) ++from;
    return text.substr(from);
}

}  // namespace

std::string prefixOf(const Line& line) {
    return "[" + line.label + " " + clock(line.ms) + "] " + who(line) + ": ";
}

std::string render(const Line& line) {
    // Every break a model may read as one starts an indented line above, so nothing an entry holds can stand at a
    // line's start and read as "[rowan.112 ...]" of its own.
    std::string out = prefixOf(line) + summaryLines(line.text);
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    out += '\n';
    return out;
}

namespace {
std::string dayLine(const std::string& d) { return "--- " + d + " (UTC) ---\n"; }
std::string leftNote(std::size_t dropped) {
    return "[nexus: the " + std::to_string(dropped) + " oldest line" + (dropped == 1 ? "" : "s") +
           " of the merged transcript were left out to fit; old tool output first.]\n";
}

}  // namespace

std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left) {
    std::vector<std::string> rendered;
    std::vector<std::string> days;
    rendered.reserve(lines.size());
    for (const Line& l : lines) {
        rendered.push_back(render(l));
    }
    std::map<std::string, std::size_t> perDay;  // kept lines of each day: its day line stands while one is kept
    std::size_t total = 0, headers = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        total += rendered[i].size();
        days.push_back(lines[i].ms != 0 ? day(lines[i].ms) : std::string());
        if (!days.back().empty() && perDay[days.back()]++ == 0) headers += dayLine(days.back()).size();
    }
    std::vector<bool> keep(lines.size(), true);
    std::size_t dropped = 0;
    // Exact: the lines kept, a day line for each day with one kept, and the note of what was left out.
    const auto size = [&] { return total + headers + (dropped ? leftNote(dropped).size() : 0); };
    const auto drop = [&](std::size_t i) {
        keep[i] = false;
        total -= rendered[i].size();
        ++dropped;
        if (!days[i].empty() && --perDay[days[i]] == 0) headers -= dayLine(days[i]).size();
    };
    // First the old tool output: every tool line but those in the newest quarter, oldest first.
    const std::size_t toolLimit = lines.empty() ? 0 : std::min(lines.size() - lines.size() / 4, lines.size() - 1);
    for (std::size_t i = 0; i < toolLimit && size() > budget; ++i)
        if (isToolLine(lines[i]) && !lines[i].queued) drop(i);
    // Then the oldest lines of any kind, always keeping the newest line.
    for (std::size_t i = 0; i + 1 < lines.size() && size() > budget; ++i)
        if (keep[i]) drop(i);
    if (!lines.empty() && size() > budget) {
        // The newest line alone is too long: its newest part, under its own "[label time] who:" again, so what is kept
        // can never read as a line of another session's.
        const std::string head = prefixOf(lines.back()) + "[...] ";
        const std::size_t other = size() - rendered.back().size();
        const std::size_t room = budget > other + head.size() + 1 ? budget - other - head.size() - 1 : 0;
        std::string kept = tail(rendered.back().substr(prefixOf(lines.back()).size()), room);
        while (!kept.empty() && (kept.front() == ' ' || kept.front() == '\n')) kept.erase(kept.begin());
        if (!kept.empty() && kept.back() == '\n') kept.pop_back();
        total -= rendered.back().size();
        rendered.back() = head + kept + "\n";
        total += rendered.back().size();
        if (size() > budget) {
            total -= rendered.back().size();
            rendered.back() = head.substr(0, budget > other + 1 ? budget - other - 1 : 0) + "\n";
            total += rendered.back().size();
        }
    }
    if (left != nullptr) *left = dropped;
    std::string out;
    if (dropped != 0) out += leftNote(dropped);
    std::string shownDay;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!keep[i]) continue;
        if (!days[i].empty() && days[i] != shownDay) {
            shownDay = days[i];
            out += dayLine(shownDay);
        }
        out += rendered[i];
    }
    return out;
}

std::size_t escapedSize(std::string_view text) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t') n += 2;
        else if (c < 0x20 || c == 0x7f) n += 6;
        else if (c == 0xe2 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80 &&
                 (static_cast<unsigned char>(text[i + 2]) == 0xa8 || static_cast<unsigned char>(text[i + 2]) == 0xa9)) {
            n += 6;  // U+2028, U+2029: some encoders write \u2028
            i += 2;
        } else n += 1;
    }
    return n;
}

namespace {
std::string listed(const std::vector<std::string>& labels) {
    std::string out;
    for (std::size_t i = 0; i < labels.size(); ++i) out += (i ? ", " : "") + labels[i];
    return out;
}
}  // namespace

std::string summaryPrompt(std::string_view ai, const std::vector<std::string>& labels, const std::string& transcript,
                          std::size_t left) {
    std::string out = "[nexus: /merge] The person is merging every session of " + std::string(ai) + " into one: " +
        listed(labels) + ". Below is ONE transcript: every entry of those sessions in order of time, each line marked "
        "[<ai>.<session id> <time UTC>] and who wrote it (person, ai, tool, message from another AI, nexus).";
    if (left != 0)
        out += " It was too long to give whole, so its " + std::to_string(left) + " oldest lines were left out, old "
            "tool output first.";
    out += "\n\nWrite the summary the merged session will start from. Organise it by piece of work, never by "
        "session: the same work is often spread across sessions. For each piece of work say what it is, where it "
        "stands now, what is open or next, and the files, branches, pull requests, commands and decisions that matter "
        "to carry it on. Say where sessions duplicated each other's work or disagreed: the most recent word wins, and "
        "where it matters, say what to check in the record (the repository, the files, the pull request) before "
        "trusting either. Name sessions only by their labels (" + listed(labels) + ") where it helps. Leave out "
        "pleasantries and anything finished that needs nothing more. Answer with the summary alone, in plain "
        "Markdown, and call no tools: this is a summary pass, not a turn of work.\n\n"
        "--- the merged transcript ---\n" + transcript;
    if (out.back() != '\n') out += '\n';
    out += "--- end of the merged transcript ---\n";
    return out;
}

std::string opening(std::string_view ai, std::uint64_t made, const std::vector<std::string>& labels,
                    const std::string& summary) {
    std::string out = "You are " + label(ai, made) + ". You have now merged into one session, from " + listed(labels) +
        ".\n\n" + summary;
    while (!out.empty() && out.back() == '\n') out.pop_back();
    out += "\n\n[nexus: this session is named \"" + std::string(kMergedName) + "\". To name it otherwise, use "
           "nexus_bus_status with action name and the words as text; nexus keeps names lowercase.]";
    return out;
}

std::string lowered(std::string_view name) {
    std::string out(name);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string bubbleText(const std::vector<std::string>& labels, bool closeAll) {
    std::string out = closeAll ? kClosedPrefix : kBubblePrefix;
    for (std::size_t i = 0; i < labels.size(); ++i) out += (i ? ", " : "") + labels[i];
    return out + ".";
}

}  // namespace nexus::app::engine::merge
