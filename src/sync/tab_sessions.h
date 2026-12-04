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

// Command-N on the tab of AI `ai` that shows session `shown` and awaits a new session above `awaiting` (0 for none;
// Mirror::awaiting): the create to send, a new session with the AI copying `shown`'s account, model and effort (the
// server decides: Hub::apply), and through `mark` the id above which the tab awaits it (Mirror::awaitNew): the highest
// of the AI's ids in `state`, or `shown`. False, nothing to send, and `why` for the person: for a tab that shows no
// session yet, for the primary conversation's, while the tab still awaits the session its last Command-N made (a
// second press makes no second session), and when `state` holds as many sessions as the server keeps open
// (Limits::sessions), a create it would refuse.
bool newSession(const Sessions& state, std::string_view ai, SessionId shown, SessionId awaiting, Action* create,
                SessionId* mark, std::string* why);

} // namespace nexus::sync
