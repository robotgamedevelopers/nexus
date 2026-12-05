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

#include <string>
#include <string_view>
#include <vector>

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

// One row of the menu of an AI's live sessions under its tab (view.cpp sessionDropMenu): the session, its label, what
// its AI is doing, and whether the tab shows it.
struct SessionRow {
    SessionId id = 0;
    std::string label;
    Activity activity = Activity::Idle;
    bool shown = false;
};

// The rows of AI `ai`'s live sessions in `state`, newest first (the highest id: a new session goes to the top), the one
// the tab shows (`shown`) marked. The order is creation's alone, never what a session last did (Glenn, 2026-12-04:
// "sessions are strictly in the order of creation, newest at top"): ids only grow, so a session reopened later stands
// where it was made. Only live sessions: a closed one is not in the state. Empty for the primary
// conversation's tab, which is one session.
std::vector<SessionRow> sessionRows(const Sessions& state, std::string_view ai, SessionId shown);

// Command-Up (`step` -1) or Down (1) in `rows` (sessionRows: newest at the top): the session above or below the shown
// one, or 0 at either end (no wrap), with none shown, or for any other step.
SessionId stepSession(const std::vector<SessionRow>& rows, int step);

// A session's name in its AI's list (AGENTS.md "Sessions"): the person's own (/name), else the harness's, else the
// one the server took from the person's first prompt in it (SessionInfo promptName); for a session from before names,
// the first prompt the state holds that is not a slash command; "new session" for one with none.
inline constexpr std::size_t kSessionLabelChars = 48;
std::string sessionLabel(const SessionView& view);

// A name made from `text`: its first line with anything on it, without the spaces around it, at most
// kSessionLabelChars characters, cut between UTF-8 sequences with "…"; empty for text with nothing on it.
std::string shortName(std::string_view text);

} // namespace nexus::sync
