#include "sync/tab_sessions.h"

#include <algorithm>
#include <string>

#include "model.h"

namespace nexus::sync {

bool newSession(const Sessions& state, std::string_view ai, SessionId shown, Action* create, SessionId* mark) {
    if (shown == 0 || ai.empty() || ai == kPrimaryChat) return false;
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
