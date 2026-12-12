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

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

// /merge on the tab of AI `ai` that shows session `shown` (docs/merge.md): the send of "/merge" to that session, for the
// server to merge every session of the AI into a new one, and through `mark` the id above which the tab awaits the
// merged session (Mirror::awaitNew): the highest of the AI's ids in `state`, or `shown`. False, nothing to send, and
// `why` for the person: for a tab that shows no session yet, and for the primary conversation's, which is one session.
// `text` is the command sent: "/merge", or "/close all" (every session archived, one fresh one left).
// `capabilities`, what the server says it does (its Hello's; none: this link does not know): a server that does not say
// "merge" (sync::kCapMerge) has neither command, and the window says so instead of sending it (an older server would
// hand "/merge" to the AI as a prompt); not known, it is sent and the server answers.
bool mergeSessions(const Sessions& state, std::string_view ai, SessionId shown, Action* send, SessionId* mark,
                   std::string* why, std::string_view text = "/merge",
                   const std::optional<std::string>& capabilities = std::nullopt);

// /restart on the tab of AI `ai` that shows session `shown` (docs/continuity.md, "Restarting an AI's driver"): the send
// of "/restart" to that session, for the server to restart the AI's driver (Drivers::restartAI), which answers in it.
// False, nothing to send, and `why` for the person: for a tab that shows no session yet, and for a server whose
// `capabilities` (its Hello's; none: this link does not know, and it is sent) do not say "restart-ai"
// (sync::kCapRestartAI), which would hand "/restart" to the AI as a prompt. Sent when the capabilities are unknown (the
// native window's relay), as /merge is (mergeSessions): the server answers, and an older one behind such a relay would
// take it as a prompt, a risk /merge has as well.
bool restartAI(std::string_view ai, SessionId shown, Action* send, std::string* why,
               const std::optional<std::string>& capabilities = std::nullopt);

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
// The words a session's label takes from the window's configuration (ui_text): `unnamed`, the name of a session with
// none (session_unnamed, "new session"); `opening`, the prompt the window sends by itself to a session Command-N made
// (session_new_prompt), which names nothing (Glenn, 2026-12-04: "Do not call the session let's begin :)", "it is new
// session until i actually type something").
struct SessionWords {
    std::string unnamed;
    std::string opening;
};
std::vector<SessionRow> sessionRows(const Sessions& state, std::string_view ai, SessionId shown,
                                    const SessionWords& words);

// A session's name in its AI's list (AGENTS.md "Sessions"): the person's own (/name), else the harness's, else the
// one the server took from the person's first prompt in it (SessionInfo promptName); for a session from before names,
// the first prompt the state holds that is not a slash command; words.unnamed for one with none. The opening prompt
// (words.opening) names nothing: a promptName that is its short name (a server from before Action::opening took it)
// and a first prompt that is it are passed over.
inline constexpr std::size_t kSessionLabelChars = 48;
std::string sessionLabel(const SessionView& view, const SessionWords& words);

// A name made from `text`: its first line with anything on it, without the spaces around it, at most
// kSessionLabelChars characters, cut between UTF-8 sequences with "…"; empty for text with nothing on it.
std::string shortName(std::string_view text);

// What waits on a new session's page (Command-N, Mirror::awaitNewShown) for the server to make the session, by
// Tab::id: first the opening prompt the window sends by itself (ui_text session_new_prompt; Glenn, 2026-12-04: "When I
// load a new session with cmd-n, please implicitly put in as if i typed it "Let's begin""), then what the person
// entered there, in order. FrameHost::sendAfterCreate settles it when Mirror::takeWaitEnd says the wait ended: made,
// everything goes to the session in order, the opening first and once; otherwise the opening is dropped and the
// person's entries go back to the held bubble. models/TabSessions.tla (Open, Type) is its model, bound by
// tests/model/tab_sessions_walk.cpp.
class PageQueue {
public:
    // Command-N's page: the opening prompt `text` goes first ("" sends nothing). A Send marked Action::opening, which
    // the server names no session from. True if one was queued.
    bool open(std::size_t tab, const std::string& text, std::uint64_t generation = 0) {
        if (text.empty()) return false;
        Action action;
        action.kind = ActionKind::Send;
        action.text = text;
        action.opening = true;
        action.stopGeneration = generation;
        auto& queued = queued_[tab];
        queued.insert(queued.begin(), std::move(action));
        return true;
    }
    // What the person entered on the page, after what waits already.
    void enter(std::size_t tab, Action action) { queued_[tab].push_back(std::move(action)); }
    // The tabs with something waiting.
    std::vector<std::size_t> tabs() const {
        std::vector<std::size_t> out;
        for (const auto& [tab, queued] : queued_) out.push_back(tab);
        return out;
    }
    // Whether the opening waits on the tab's page; whether something the person entered does.
    bool due(std::size_t tab) const { return any(tab, true); }
    bool typed(std::size_t tab) const { return any(tab, false); }
    struct Settled {
        std::vector<Action> send;   // made: everything, in order, to the session
        std::vector<Action> back;   // not made: the person's entries, in order, for the held bubble
        std::vector<Action> dropped;    // not made: the opening, never the person's
    };
    // The tab's wait ended: `made`, the session `session` exists and takes everything; else nothing is sent. The
    // tab then holds nothing.
    Settled settle(std::size_t tab, bool made, SessionId session) {
        Settled out;
        const auto it = queued_.find(tab);
        if (it == queued_.end()) return out;
        for (auto& action : it->second) {
            if (made) {
                action.session = session;
                out.send.push_back(std::move(action));
            } else {
                (action.opening ? out.dropped : out.back).push_back(std::move(action));
            }
        }
        queued_.erase(it);
        return out;
    }

private:
    bool any(std::size_t tab, bool opening) const {
        const auto it = queued_.find(tab);
        if (it == queued_.end()) return false;
        for (const auto& action : it->second)
            if (action.opening == opening) return true;
        return false;
    }
    std::map<std::size_t, std::vector<Action>> queued_;
};

} // namespace nexus::sync
