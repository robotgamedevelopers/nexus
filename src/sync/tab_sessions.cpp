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

} // namespace nexus::sync
