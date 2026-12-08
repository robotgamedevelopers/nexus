// /merge's pure part (merge.h): no store, process or clock.

#include "sync/merge.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <tuple>

namespace nexus::sync::merge {

std::string label(std::string_view ai, SessionId id) {
    return std::string(ai) + "." + std::to_string(id);
}

SessionId labelled(std::string_view ai, std::string_view text) {
    if (text.size() <= ai.size() + 1 || text.substr(0, ai.size()) != ai || text[ai.size()] != '.') return 0;
    const auto digits = text.substr(ai.size() + 1);
    if (digits.size() > 19 || digits.front() == '0') return 0;
    SessionId id = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') return 0;
        id = id * 10 + static_cast<SessionId>(c - '0');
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
        for (std::size_t i = 0; i < stream.entries.size(); ++i) {
            const EntryRef& e = stream.entries[i];
            const std::uint64_t ms = i < stream.ms.size() ? stream.ms[i] : 0;
            // A session's own order always stands: an entry with no time, or a time before the entry above it (a
            // clock set back), takes the time of the one above.
            last = std::max(last, ms);
            if (!e || !e->closed || e->text.empty()) continue;
            all.push_back({last, s, at++, Line{stream.label, last, e->kind, e->text, false}});
        }
        for (const auto& prompt : stream.queued)
            all.push_back({last, s, at++, Line{stream.label, last, EntryKind::Person, prompt, true}});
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
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04lld-%02lld-%02lld", y, m, d);
    return buf;
}

std::string clock(std::uint64_t ms) {
    if (ms == 0) return "--:--Z";
    const std::uint64_t minutes = (ms / 60'000ull) % (24 * 60);
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02u:%02uZ", static_cast<unsigned>(minutes / 60), static_cast<unsigned>(minutes % 60));
    return buf;
}

const char* who(const Line& line) {
    if (line.queued) return "person (queued, never sent)";
    switch (line.kind) {
        case EntryKind::Person: return "person";
        case EntryKind::AI: return "ai";
        case EntryKind::Tool: return "tool";
        case EntryKind::Bus: return "message";
        case EntryKind::Notice: return "nexus";
    }
    return "nexus";
}

// The last `most` bytes of `text`, cut at the start of a UTF-8 character.
std::string tail(const std::string& text, std::size_t most) {
    if (text.size() <= most) return text;
    std::size_t from = text.size() - most;
    while (from < text.size() && (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) ++from;
    return text.substr(from);
}

} // namespace

std::string render(const Line& line) {
    std::string out = "[" + line.label + " " + clock(line.ms) + "] " + who(line) + ": ";
    for (char c : line.text) {
        out += c;
        if (c == '\n') out += "  ";
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    out += '\n';
    return out;
}

std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left) {
    std::vector<std::string> rendered;
    rendered.reserve(lines.size());
    std::size_t total = 0;
    for (const Line& l : lines) {
        rendered.push_back(render(l));
        total += rendered.back().size();
    }
    std::vector<bool> keep(lines.size(), true);
    std::size_t dropped = 0;
    // The day lines and the note of what was left out are small; a reserve keeps them inside the budget.
    const std::size_t reserve = std::min<std::size_t>(budget / 8, 256 + 24 * 64);
    const std::size_t room = budget > reserve ? budget - reserve : 0;
    // First the old tool output: every tool line but those in the newest quarter, oldest first.
    const std::size_t toolLimit = lines.empty() ? 0 : std::min(lines.size() - lines.size() / 4, lines.size() - 1);
    for (std::size_t i = 0; i < toolLimit && total > room; ++i) {
        if (lines[i].kind != EntryKind::Tool || lines[i].queued) continue;
        keep[i] = false;
        total -= rendered[i].size();
        ++dropped;
    }
    // Then the oldest lines of any kind, always keeping the newest line.
    for (std::size_t i = 0; i + 1 < lines.size() && total > room; ++i) {
        if (!keep[i]) continue;
        keep[i] = false;
        total -= rendered[i].size();
        ++dropped;
    }
    if (!lines.empty() && total > room) rendered.back() = tail(rendered.back(), room);
    if (left != nullptr) *left = dropped;
    std::string out;
    if (dropped != 0)
        out += "[nexus: the " + std::to_string(dropped) + " oldest line" + (dropped == 1 ? "" : "s") +
               " of the merged transcript were left out to fit; old tool output first.]\n";
    std::string shownDay;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!keep[i]) continue;
        if (lines[i].ms != 0 && day(lines[i].ms) != shownDay) {
            shownDay = day(lines[i].ms);
            out += "--- " + shownDay + " (UTC) ---\n";
        }
        out += rendered[i];
    }
    return out;
}

bool matches(std::string_view pattern, std::string_view text) {
    // Iterative glob with one star at a time: backtrack to the last star.
    std::size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    const auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] != '*' && lower(pattern[p]) == lower(text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

int modelRank(const Ranking& ranking, std::string_view model) {
    if (model.empty() || model == "default") return -1;
    int best = -2;
    std::size_t bestLiteral = 0;
    for (std::size_t i = 0; i < ranking.models.size(); ++i) {
        const std::string& pattern = ranking.models[i];
        if (!matches(pattern, model)) continue;
        const std::size_t literal = static_cast<std::size_t>(std::count_if(pattern.begin(), pattern.end(),
            [](char c) { return c != '*'; }));
        if (best == -2 || literal >= bestLiteral) {
            best = static_cast<int>(i);
            bestLiteral = literal;
        }
    }
    return best;
}

int effortRank(const Ranking& ranking, std::string_view effort) {
    if (effort.empty()) return -1;
    for (std::size_t i = 0; i < ranking.efforts.size(); ++i)
        if (ranking.efforts[i] == effort) return static_cast<int>(i);
    return -2;
}

Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const std::function<std::vector<std::string>(const std::string& model)>& efforts) {
    Choice out;
    if (!ranking) {
        out.why = "/merge needs to know which of " + std::string(harness) + "'s models and efforts is highest, and the "
            "policy config has no ranking for " + std::string(harness) + ". Add one under \"merge\" \"ranking\" \"" +
            std::string(harness) + "\" (docs/merge.md), then /merge again.";
        return out;
    }
    int bestModel = -1, bestEffort = -1;
    for (const Setting& s : settings) {
        const int m = modelRank(*ranking, s.model);
        if (m == -2) {
            out.why = "/merge cannot rank the model " + s.model + " of " + s.label + ": no pattern under \"merge\" "
                "\"ranking\" \"" + std::string(harness) + "\" \"models\" in the policy config matches it. Add it "
                "(docs/merge.md), then /merge again.";
            return out;
        }
        const int e = effortRank(*ranking, s.effort);
        if (e == -2) {
            out.why = "/merge cannot rank the effort " + s.effort + " of " + s.label + ": it is not under \"merge\" "
                "\"ranking\" \"" + std::string(harness) + "\" \"efforts\" in the policy config. Add it "
                "(docs/merge.md), then /merge again.";
            return out;
        }
        if (m > bestModel) {
            bestModel = m;
            out.model = s.model;
        }
        if (e > bestEffort) {
            bestEffort = e;
            out.effort = s.effort;
        }
    }
    if (efforts && !out.effort.empty()) {
        const std::vector<std::string> takes = efforts(out.model);
        if (!takes.empty() && std::find(takes.begin(), takes.end(), out.effort) == takes.end()) {
            std::string fallen;
            int fallenRank = -1;
            for (const auto& level : takes) {
                const int r = effortRank(*ranking, level);
                if (r >= 0 && r <= bestEffort && r > fallenRank) {
                    fallenRank = r;
                    fallen = level;
                }
            }
            out.effort = fallen;
        }
    }
    out.ok = true;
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

std::vector<std::string> bubbleLabels(std::string_view text, bool* closeAll) {
    const std::string_view merging = kBubblePrefix, closed = kClosedPrefix;
    const bool isClose = text.starts_with(closed);
    if ((!isClose && !text.starts_with(merging)) || !text.ends_with(".")) return {};
    const std::size_t from = isClose ? closed.size() : merging.size();
    if (text.size() <= from + 1) return {};
    text = text.substr(from, text.size() - from - 1);
    std::vector<std::string> out;
    while (!text.empty()) {
        const auto comma = text.find(", ");
        const auto one = text.substr(0, comma);
        if (one.empty() || one.find_first_of(" \n") != std::string_view::npos || one.find('.') == std::string_view::npos)
            return {};
        out.emplace_back(one);
        if (comma == std::string_view::npos) break;
        text = text.substr(comma + 2);
    }
    if (closeAll != nullptr) *closeAll = isClose;
    return out;
}

bool isBubble(const SessionEntry& entry) {
    return entry.kind == EntryKind::Notice && entry.compaction && !bubbleLabels(entry.text).empty();
}

namespace {
std::string listed(const std::vector<std::string>& labels) {
    std::string out;
    for (std::size_t i = 0; i < labels.size(); ++i) out += (i ? ", " : "") + labels[i];
    return out;
}
} // namespace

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

std::string opening(std::string_view ai, SessionId made, const std::vector<std::string>& labels,
                    const std::string& summary, const std::vector<std::string>& carried) {
    std::string out = "You are " + label(ai, made) + ". You have now merged into one session, from " + listed(labels) +
        ".\n\n" + summary;
    while (!out.empty() && out.back() == '\n') out.pop_back();
    if (!carried.empty()) {
        out += "\n\n[nexus: background work from the merged sessions still runs, and is in your ledger (nexus_own "
               "list), each with how to stop it:]";
        for (const auto& line : carried) out += "\n- " + line;
    }
    out += "\n\n[nexus: this session is named \"" + std::string(kMergedName) + "\". To name it otherwise, use "
           "nexus_bus_status with action name and the words as text; nexus keeps names lowercase.]";
    return out;
}

// ---- Run ----

const char* phaseName(Phase phase) {
    switch (phase) {
        case Phase::Waiting: return "waiting";
        case Phase::Compacting: return "compacting";
        case Phase::Done: return "done";
        case Phase::Failed: return "failed";
    }
    return "failed";
}

Run::Run(std::vector<SessionId> sources, bool fresh) : sources_(std::move(sources)), fresh_(fresh) {}

Effects Run::tick(const std::function<bool(SessionId)>& busy) {
    Effects out;
    if (phase_ != Phase::Waiting) return out;
    for (SessionId id : sources_) {
        if (archived_.contains(id) || busy(id)) continue;
        archived_.insert(id);
        out.archive.push_back(id);
    }
    if (archived_.size() == sources_.size()) {
        if (fresh_) {
            // /close all: no summary; the fresh session is done as it is.
            phase_ = Phase::Done;
            out.open = true;
            return out;
        }
        phase_ = Phase::Compacting;
        ++passes_;
        out.summarize = true;
    }
    return out;
}

void Run::gone(SessionId id) {
    if (phase_ == Phase::Waiting && std::find(sources_.begin(), sources_.end(), id) != sources_.end())
        archived_.insert(id);
}

Effects Run::summarized(bool ok) {
    if (phase_ != Phase::Compacting) return {};
    if (!ok) return fail();
    phase_ = Phase::Done;
    Effects out;
    out.open = true;
    return out;
}

Effects Run::fail() {
    Effects out;
    if (phase_ == Phase::Done || phase_ == Phase::Failed) return out;
    phase_ = Phase::Failed;
    for (SessionId id : sources_)
        if (archived_.contains(id)) out.load.push_back(id);
    archived_.clear();
    out.failed = true;
    return out;
}

void Run::restarted() {
    if (phase_ == Phase::Compacting) phase_ = Phase::Waiting;
    passes_ = 0;
}

} // namespace nexus::sync::merge
