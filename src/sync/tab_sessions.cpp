#include "sync/tab_sessions.h"

#include <algorithm>
#include <string>
#include <utility>

#include "model.h"
#include "sync/hub.h"

namespace nexus::sync {

bool newSession(const Sessions& state, std::string_view ai, SessionId shown, SessionId awaiting, Action* create,
                SessionId* mark, std::string* why) {
    const auto refuse = [&](std::string text) {
        if (why) *why = std::move(text);
        return false;
    };
    if (ai == kPrimaryChat) return refuse("The primary conversation is one session.");
    if (shown == 0 || ai.empty()) return refuse("This tab shows no session to make another of yet.");
    // A second press while the new one is on its way makes none, and says nothing: its page and prompt are there
    // already (Glenn, 2026-12-04: "Do not even show \"a new session with rowan is being made\"").
    if (awaiting != 0) return refuse(std::string());
    if (state.sessions().size() >= Limits{}.sessions)
        return refuse("nexus keeps at most " + std::to_string(Limits{}.sessions) + " sessions open; close one first.");
    SessionId highest = shown;
    for (const auto& s : state.sessions())
        if (s->info.aiName == ai) highest = std::max(highest, s->id);
    Action action;
    action.kind = ActionKind::Create;
    action.session = shown;
    action.aiName = std::string(ai);
    *create = std::move(action);
    *mark = highest;
    return true;
}

bool olderVersion(std::string_view a, std::string_view b) {
    const auto parts = [](std::string_view v, std::vector<unsigned long>& out) {
        if (v.empty()) return false;
        unsigned long n = 0;
        bool digit = false;
        for (char c : v) {
            if (c >= '0' && c <= '9') {
                n = n * 10 + static_cast<unsigned long>(c - '0');
                digit = true;
            } else if (c == '.' && digit) {
                out.push_back(n);
                n = 0;
                digit = false;
            } else {
                return false;
            }
        }
        if (!digit) return false;
        out.push_back(n);
        return true;
    };
    std::vector<unsigned long> x, y;
    if (!parts(a, x) || !parts(b, y)) return false;
    return x < y;
}

bool mergeSessions(const Sessions& state, std::string_view ai, SessionId shown, Action* send, SessionId* mark,
                   std::string* why, std::string_view text, std::string_view serverVersion) {
    if (olderVersion(serverVersion, kMergeServer)) {
        if (why) *why = "The nexus server here is " + std::string(serverVersion) + ", which has no " + std::string(text) +
                        ": update nexus-server to " + kMergeServer + " or later.";
        return false;
    }
    if (ai == kPrimaryChat) {
        if (why) *why = "The primary conversation is one session: there is nothing to merge.";
        return false;
    }
    if (shown == 0 || ai.empty()) {
        if (why) *why = "This tab shows no session to merge yet.";
        return false;
    }
    SessionId highest = shown;
    for (const auto& s : state.sessions())
        if (s->info.aiName == ai) highest = std::max(highest, s->id);
    Action action;
    action.kind = ActionKind::Send;
    action.session = shown;
    action.text = std::string(text);
    *send = std::move(action);
    *mark = highest;
    return true;
}

std::string shortName(std::string_view text) {
    while (!text.empty()) {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        const auto from = line.find_first_not_of(" \t\r");
        if (from != std::string_view::npos) {
            line = line.substr(from, line.find_last_not_of(" \t\r") - from + 1);
            std::size_t at = 0, chars = 0;
            while (at < line.size() && chars < kSessionLabelChars) {
                ++at;
                while (at < line.size() && (static_cast<unsigned char>(line[at]) & 0xC0) == 0x80) ++at;
                ++chars;
            }
            return at < line.size() ? std::string(line.substr(0, at)) + "\u2026" : std::string(line);
        }
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return {};
}

std::string sessionLabel(const SessionView& view, const SessionWords& words) {
    const std::string opening = words.opening.empty() ? std::string() : shortName(words.opening);
    for (const std::string* name : {&view.info.name, &view.info.harnessName, &view.info.promptName})
        if (!name->empty() && !(name == &view.info.promptName && !opening.empty() && *name == opening)) return *name;
    // A session from before names, or one an older server named from the opening prompt: its first prompt the state
    // holds that is not a slash command (a /name typed to a build that did not know it went to the AI as a prompt, and
    // is no name), past the opening prompt if that came first.
    bool first = view.first == 0;
    for (const auto& entry : view.entries) {
        if (entry->kind != EntryKind::Person) continue;
        const bool wasFirst = std::exchange(first, false);
        if (wasFirst && !words.opening.empty() && entry->text == words.opening) continue;
        const auto start = entry->text.find_first_not_of(" \t\r\n");
        if (start != std::string::npos && entry->text[start] == '/') continue;
        if (auto name = shortName(entry->text); !name.empty()) return name;
    }
    return words.unnamed;
}

std::vector<SessionRow> sessionRows(const Sessions& state, std::string_view ai, SessionId shown,
                                    const SessionWords& words) {
    std::vector<SessionRow> rows;
    if (ai.empty() || ai == kPrimaryChat) return rows;
    for (const auto& s : state.sessions())
        if (s->info.aiName == ai) rows.push_back(SessionRow{s->id, sessionLabel(*s, words), s->activity, s->id == shown});
    std::sort(rows.begin(), rows.end(), [](const SessionRow& a, const SessionRow& b) { return a.id > b.id; });
    return rows;
}

} // namespace nexus::sync
