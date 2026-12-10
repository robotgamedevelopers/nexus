// /merge's pure part (merge.h): no store, process or clock.

#include "sync/merge.h"

#include "sync/bus_envelope.h"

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

std::string prefixOf(const Line& line) {
    return "[" + line.label + " " + clock(line.ms) + "] " + who(line) + ": ";
}

std::string render(const Line& line) {
    // Every break a model may read as a new line starts an indented one (sync::summaryLines, the audit BUS-1 rule), so
    // nothing an entry holds can stand at a line's start and read as "[rowan.112 ...]" of its own.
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
} // namespace

std::string within(const std::vector<Line>& lines, std::size_t budget, std::size_t* left) {
    std::vector<std::string> rendered;
    std::vector<std::string> days;
    rendered.reserve(lines.size());
    std::map<std::string, std::size_t> perDay;     // kept lines of each day: its day line stands while one is kept
    std::size_t total = 0, headers = 0;
    for (const Line& l : lines) {
        rendered.push_back(render(l));
        total += rendered.back().size();
        days.push_back(l.ms != 0 ? day(l.ms) : std::string());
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
        if (lines[i].kind == EntryKind::Tool && !lines[i].queued) drop(i);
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
            n += 6;     // U+2028, U+2029: some encoders write \u2028
            i += 2;
        } else n += 1;
    }
    return n;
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

int family(const Ranking& ranking, std::string_view model) {
    int best = -1;
    std::size_t bestLiteral = 0;
    for (std::size_t i = 0; i < ranking.models.size(); ++i) {
        const std::string& pattern = ranking.models[i];
        if (!matches(pattern, model)) continue;
        const std::size_t literal = static_cast<std::size_t>(std::count_if(pattern.begin(), pattern.end(),
            [](char c) { return c != '*'; }));
        if (best == -1 || literal >= bestLiteral) {
            best = static_cast<int>(i);
            bestLiteral = literal;
        }
    }
    return best;
}

std::vector<unsigned long> version(std::string_view model) {
    model = model.substr(0, model.find('['));
    std::vector<unsigned long> out;
    std::size_t i = 0;
    while (i < model.size()) {
        if (model[i] < '0' || model[i] > '9') {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < model.size() && model[j] >= '0' && model[j] <= '9') ++j;
        if (j - i < 8) out.push_back(std::stoul(std::string(model.substr(i, j - i))));
        i = j;
    }
    return out;
}

int effortRank(const Ranking& ranking, std::string_view effort) {
    for (std::size_t i = 0; i < ranking.efforts.size(); ++i)
        if (ranking.efforts[i] == effort) return static_cast<int>(i);
    return -1;
}

namespace {
bool isDefault(std::string_view model) { return model.empty() || model == "default"; }
template <class M>
std::string lookup(const M& map, const std::string& key) {
    const auto it = map.find(key);
    return it == map.end() ? std::string() : it->second;
}
} // namespace

Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const Catalog& catalog) {
    Choice out;
    const std::string h(harness);
    if (!ranking) {
        out.why = "/merge needs to know which of " + h + "'s models and efforts is highest, and the policy config has no "
            "ranking for " + h + ". Add one under \"merge\" \"ranking\" \"" + h + "\" (docs/merge.md), then /merge again.";
        return out;
    }
    struct Seen {
        std::string label, model, full, effort;
        int fam = -1;
        std::vector<unsigned long> ver;
        int variant = 0;
        int effortRank = -1;
    };
    std::vector<Seen> seen;
    bool anyModel = false, anyEffort = false;
    for (const Setting& s : settings) {
        anyModel = anyModel || !isDefault(s.model);
        anyEffort = anyEffort || !s.effort.empty();
    }
    // A default that cannot be known (no "default" in the catalog, none in the ranking): the harness picks it, maybe the
    // highest it has. Never a downgrade: a named model or effort is taken over it only when it is provably at or above
    // anything the default could be (every model, every effort the catalog lists); else the default stays (unset).
    bool unknownModel = false, unknownEffort = false;
    for (const Setting& s : settings) {
        Seen x;
        x.label = s.label;
        x.model = s.model;
        if (isDefault(x.model)) x.model = !catalog.defaultModel.empty() ? catalog.defaultModel : ranking->defaultModel;
        if (isDefault(x.model)) unknownModel = true;
        if (!isDefault(x.model)) {
            // Ranked by what it runs as: the catalog's value ("fable" runs as claude-fable-5-2[1m]), else its full id.
            const std::string value = lookup(catalog.values, x.model);
            x.full = lookup(catalog.resolved, x.model);
            if (x.full.empty()) x.full = value.empty() ? x.model : value;
            if (!value.empty() && value.find('[') != std::string::npos && x.full.find('[') == std::string::npos)
                x.full += value.substr(value.find('['));
            x.fam = family(*ranking, x.full);
            if (x.fam < 0) x.fam = family(*ranking, x.model);
            if (x.fam < 0) {
                out.why = "/merge cannot rank the model " + x.model + " of " + s.label + ": no pattern under \"merge\" "
                    "\"ranking\" \"" + h + "\" \"models\" in the policy config matches it. Add it (docs/merge.md), "
                    "then /merge again.";
                return out;
            }
            x.ver = version(x.full);
            for (std::size_t v = 0; v < ranking->variants.size(); ++v)
                if (x.model.find(ranking->variants[v]) != std::string::npos ||
                    x.full.find(ranking->variants[v]) != std::string::npos)
                    x.variant = static_cast<int>(v) + 1;
        }
        x.effort = s.effort;
        if (x.effort.empty()) {
            x.effort = lookup(catalog.defaultEfforts, x.model);
            if (x.effort.empty()) x.effort = lookup(catalog.defaultEfforts, x.full);
            if (x.effort.empty()) x.effort = ranking->defaultEffort;
        }
        if (x.effort.empty()) unknownEffort = true;
        if (!x.effort.empty()) {
            x.effortRank = effortRank(*ranking, x.effort);
            if (x.effortRank < 0) {
                out.why = "/merge cannot rank the effort " + x.effort + " of " + s.label + ": it is not under \"merge\" "
                    "\"ranking\" \"" + h + "\" \"efforts\" in the policy config. Add it (docs/merge.md), then /merge "
                    "again.";
                return out;
            }
        }
        seen.push_back(std::move(x));
    }
    const Seen* top = nullptr;
    for (const Seen& x : seen) {
        if (isDefault(x.model)) continue;
        if (top == nullptr) {
            top = &x;
            continue;
        }
        const auto a = std::tie(x.fam, x.ver, x.variant), b = std::tie(top->fam, top->ver, top->variant);
        if (a > b) {
            top = &x;
        } else if (a == b && x.full != top->full && x.model != top->model) {
            out.why = "/merge cannot tell which is higher, " + top->model + " (" + top->label + ") or " + x.model + " (" +
                x.label + "): the ranking under \"merge\" \"ranking\" \"" + h + "\" puts them level. Set one session's "
                "model with /model, or order them in the ranking (docs/merge.md), then /merge again.";
            return out;
        }
    }
    if (top != nullptr) out.model = top->model;
    if (top != nullptr && unknownModel && anyModel) {
        // Provably at or above every model the default could be: each the catalog lists, ranked as above.
        bool provable = !catalog.order.empty();
        for (const auto& name : catalog.order) {
            const std::string value = lookup(catalog.values, name);
            std::string full = lookup(catalog.resolved, name);
            if (full.empty()) full = value.empty() ? name : value;
            if (!value.empty() && value.find('[') != std::string::npos && full.find('[') == std::string::npos)
                full += value.substr(value.find('['));
            int fam = family(*ranking, full);
            if (fam < 0) fam = family(*ranking, name);
            int variant = 0;
            for (std::size_t v = 0; v < ranking->variants.size(); ++v)
                if (name.find(ranking->variants[v]) != std::string::npos || full.find(ranking->variants[v]) != std::string::npos)
                    variant = static_cast<int>(v) + 1;
            const auto ver = version(full);
            if (fam < 0 || std::tie(fam, ver, variant) > std::tie(top->fam, top->ver, top->variant)) provable = false;
        }
        if (!provable) {
            out.model.clear();
            out.note = "the model stays the harness's default: " + top->model + " (" + top->label + ") is not provably "
                       "at or above every model " + h + "'s default could be";
        }
    }
    int bestEffort = -1;
    for (const Seen& x : seen)
        if (x.effortRank > bestEffort) {
            bestEffort = x.effortRank;
            out.effort = x.effort;
        }
    if (unknownEffort && anyEffort && !out.effort.empty()) {
        // Every level the catalog lists for any model, else the ranking's: the default could be any of them.
        int ceiling = -1;
        for (const auto& [name, levels] : catalog.efforts)
            for (const auto& level : levels) ceiling = std::max(ceiling, effortRank(*ranking, level));
        if (catalog.efforts.empty()) ceiling = static_cast<int>(ranking->efforts.size()) - 1;
        if (bestEffort < ceiling) {
            out.effort.clear();
            out.note += std::string(out.note.empty() ? "" : "; ") + "the effort stays the harness's default: no session "
                        "names one provably at or above it";
        }
    }
    if (!out.effort.empty() && !out.model.empty()) {
        std::vector<std::string> takes = catalog.efforts.contains(out.model) ? catalog.efforts.at(out.model)
                                                                             : std::vector<std::string>{};
        if (takes.empty() && top && catalog.efforts.contains(top->full)) takes = catalog.efforts.at(top->full);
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

SettingWords settingWords(const Catalog& catalog, std::string_view model, std::string_view effort) {
    const auto clean = [](std::string text) {
        for (char& c : text) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        return text;
    };
    const auto with = [&](std::string head, const std::string& runs) {
        return clean(runs.empty() || runs == head ? std::move(head) : std::move(head) + " (" + runs + ")");
    };
    // What a model runs as: its full id (claude-opus-5-5), with the variant its value carries (fable runs as
    // claude-fable-5-2[1m]), as highest() ranks it; empty when the catalog does not say.
    const auto runsAs = [&](const std::string& name) {
        const std::string value = lookup(catalog.values, name);
        std::string full = lookup(catalog.resolved, name);
        if (full.empty()) return value;
        if (value.find('[') != std::string::npos && full.find('[') == std::string::npos) full += value.substr(value.find('['));
        return full;
    };
    SettingWords out;
    const std::string runs = isDefault(model) ? catalog.defaultModel : std::string(model);
    const std::string full = runs.empty() ? std::string() : runsAs(runs);
    if (isDefault(model)) out.model = with("default", full.empty() || runs == full ? runs : runs + ", " + full);
    else out.model = with(std::string(model), full);
    if (isDefault(effort)) {
        std::string level = runs.empty() ? std::string() : lookup(catalog.defaultEfforts, runs);
        if (level.empty() && !full.empty()) level = lookup(catalog.defaultEfforts, full);
        out.effort = with("default", level);
    } else {
        out.effort = clean(std::string(effort));
    }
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
        if (archived_.contains(id) || back_.contains(id) || busy(id)) continue;
        archived_.insert(id);
        out.archive.push_back(id);
    }
    if (archived_.size() + back_.size() == sources_.size()) {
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
    if (phase_ == Phase::Waiting && !back_.contains(id) && std::find(sources_.begin(), sources_.end(), id) != sources_.end())
        archived_.insert(id);
}

void Run::loadedBack(SessionId id) {
    if (phase_ != Phase::Waiting && phase_ != Phase::Compacting) return;
    if (std::find(sources_.begin(), sources_.end(), id) == sources_.end()) return;
    archived_.erase(id);
    back_.insert(id);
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

void Run::makeFresh() {
    if (phase_ != Phase::Waiting && phase_ != Phase::Compacting) return;
    fresh_ = true;
    if (phase_ == Phase::Compacting) phase_ = Phase::Done;
}

void Run::restarted() {
    if (phase_ == Phase::Compacting) phase_ = Phase::Waiting;
    passes_ = 0;
}

} // namespace nexus::sync::merge
