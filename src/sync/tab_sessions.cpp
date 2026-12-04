#include "sync/tab_sessions.h"

#include <algorithm>
#include <string>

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
    if (awaiting != 0) return refuse("A new session with " + std::string(ai) + " is being made.");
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

std::string sessionLabel(const SessionView& view) {
    for (const std::string* name : {&view.info.name, &view.info.harnessName, &view.info.promptName})
        if (!name->empty()) return *name;
    // A session from before names: its first prompt the state holds that is not a slash command (a /name typed to a
    // build that did not know it went to the AI as a prompt, and is no name).
    for (const auto& entry : view.entries) {
        if (entry->kind != EntryKind::Person) continue;
        const auto start = entry->text.find_first_not_of(" \t\r\n");
        if (start != std::string::npos && entry->text[start] == '/') continue;
        if (auto name = shortName(entry->text); !name.empty()) return name;
    }
    return "new session";
}

std::vector<SessionRow> sessionRows(const Sessions& state, std::string_view ai, SessionId shown) {
    std::vector<SessionRow> rows;
    if (ai.empty() || ai == kPrimaryChat) return rows;
    for (const auto& s : state.sessions())
        if (s->info.aiName == ai) rows.push_back(SessionRow{s->id, sessionLabel(*s), s->activity, s->id == shown});
    std::sort(rows.begin(), rows.end(), [](const SessionRow& a, const SessionRow& b) { return a.id > b.id; });
    return rows;
}

SessionId stepSession(const std::vector<SessionRow>& rows, int step) {
    if (step != -1 && step != 1) return 0;
    const auto shown = std::find_if(rows.begin(), rows.end(), [](const SessionRow& r) { return r.shown; });
    if (shown == rows.end()) return 0;
    const auto at = shown - rows.begin() + step;
    if (at < 0 || at >= static_cast<long>(rows.size())) return 0;
    return rows[static_cast<std::size_t>(at)].id;
}

} // namespace nexus::sync
