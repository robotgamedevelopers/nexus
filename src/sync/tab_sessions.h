// Several sessions of one AI (AGENTS.md "Sessions"): an AI's tab is that AI on one harness, and
// the person makes another session of the AI in it with Command-N. Each session has its own transcript, prompt, draft,
// account and turn, kept by the server, and runs beside the others. One of them is the continuing session, the one
// messages to the AI go to (the server's: Hub::deliverBus takes the AI's first session on its default instance, the
// lowest id); a wake an AI sets for itself comes back to the session it was set in (Hub::wakeSession).
//
// Which session a tab shows is the window's own (sync/mirror.h Mirror::show, Mirror::awaitNew). Nothing here is sent
// but the create: the server knows sessions, never tabs. models/TabSessions.tla is the specification, and
// tests/model/tab_sessions_walk.cpp checks that the code's behaviours are behaviours of it. Pure: no OS, no clock.

#pragma once

#include <string_view>

#include "sync/actions.h"
#include "sync/sessions.h"

namespace nexus::sync {

// Command-N on the tab of AI `ai` that shows session `shown`: the create to send, a new session with the AI copying
// `shown`'s account, model and effort (the server decides: Hub::apply), and through `mark` the id above which the tab
// awaits it (Mirror::awaitNew): the highest of the AI's ids in `state`, or `shown`. False, nothing to send, for a tab
// that shows no session yet and for the primary conversation's.
bool newSession(const Sessions& state, std::string_view ai, SessionId shown, Action* create, SessionId* mark);

} // namespace nexus::sync
