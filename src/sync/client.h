// The window's rules for its link to nexus-server, apart from the link itself so that they run in unit tests: what the
// status line says, and what a prompt sends.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "accounts/registry.h"
#include "cursor.h"
#include "model.h"
#include "sync/actions.h"
#include "sync/mirror.h"

namespace nexus::sync {

enum class LinkPhase {
    Connecting,     // resolving the host and running nexus-server new over ssh, until the server is first heard
    Connected,      // the server has been heard
    Failed,         // the bootstrap failed; `problem` says why
};

// After this long without hearing the server, the status line says so (mosh's heartbeat is every 3 s).
constexpr std::uint64_t kQuietMs = 6000;

// The status line over the prompt's place: plain, and empty while all is well. Connecting: "Connecting to <host>".
// Failed: "<host>: <problem>". Connected and heard within kQuietMs: empty. Connected and not heard for longer:
// "No contact with <host> for <seconds> s".
std::string linkStatus(LinkPhase phase, const std::string& host, std::uint64_t heardMsAgo, const std::string& problem);

// The window has lost the server: not yet connected, the bootstrap failed, or not heard for longer than kQuietMs. What
// the window shows of the server's sessions is then stale.
bool linkLost(LinkPhase phase, std::uint64_t heardMsAgo);

// The state cursor of an AI's tab (AGENTS.md "The state cursor"), from the server's state only: Lost while the link
// is lost (never Busy or Idle then: what the window holds is stale), and while no state has held the session the tab
// shows; otherwise the session's activity in the newest state the window applied (Mirror::activity).
CursorState cursorOf(LinkPhase phase, std::uint64_t heardMsAgo, const Mirror& mirror, std::size_t tabId);

// cursorOf, from the activity the window holds for the session (nullptr: no state has held it). A link quiet for less
// than kQuietMs keeps the activity it last heard (a working AI stays blue through mosh's 3 s heartbeat gap); from
// kQuietMs on, or with no state held, it is Lost, drawn hollow (cursor.h CursorLook::Outline), never the idle grey.
CursorState cursorFrom(LinkPhase phase, std::uint64_t heardMsAgo, const Activity* activity);

// The cursor out of credits (models/OutOfCredits.tla LookOf; credits_bubble.h): at rest (Idle) out of credits,
// OutOfCredits, the steady red cell under the bubble, and the same red for the session's circle in the session menu
// (Glenn, 2026-12-10: "When an AI is out of credits, they should have a red prompt, and their circle in the menu should
// be red."; 2026-12-11: "when an AI is out of credits, I would like the cursor to be red", which supersede
// re-5627d95c's grey pip; the server still never shows Down for the credits alone: Supervisor::shownActivity). While a
// turn tries to run (Busy or Working, on the press or on the server), it stays Busy or Working so the blue strip pulses
// at once (the owner, 2026-12-06); Down stays Down for a break besides the credits, Lost stays Lost, and with credits
// nothing changes.
CursorState withCredits(CursorState state, const Credits& credits);

// Whether the "Out of credits" bubble is drawn for `state` and `credits` (models/OutOfCredits.tla ShowsOut): hidden as
// soon as the AI tries to run (Busy or Working), shown at rest or broken while `credits.out`.
bool showsOutOfCredits(CursorState state, const Credits& credits);

// Every byte an ASCII space, tab, newline, vertical tab, form feed or carriage return (the empty text too): the rule
// Model::send uses (model.cpp blank).
bool blankText(const std::string& text);

// The prompt of tab i as an action of `kind`: true, with its text, and the tab's draft cleared, when i is an AI's tab
// whose draft is not all whitespace and fits `limit` bytes; otherwise false, nothing changed, and `why` says so when the
// draft is too long (an empty or blank draft sends nothing, as Model::send).
bool takePrompt(Model& model, std::size_t i, std::size_t limit, std::string* text, std::string* why);

// The session tab i shows, which an action from it names: 0 when i is not an AI's tab, or when no state the mirror
// applied has held a session of its AI yet (the window then sends nothing from it; its draft stays).
SessionId sessionOf(const Model& model, std::size_t i, const Mirror& mirror);

// A name the window shows as an AI's tab and saves in its tab order: the server's own rule for an AI's name
// (accounts::isName: 1 to 64 letters, digits, '-', '_' or '.', not starting with '.' or '-'), so no control character,
// no newline and nothing a label or a line of a saved file cannot hold.
bool aiNameShown(std::string_view name);

// The most AI tabs a window shows: the most AIs a server's ais.json holds (accounts::kMaxAIs). A list
// longer than that comes only from a server of another build; its first kMaxAITabs AIs get tabs. Measured
// (tests/window/test_frames.cpp, many_ais_while_streaming): 2,000 new tabs cost one frame 24 ms of layout, every
// new label set at once; 256 keep the budget.
constexpr std::size_t kMaxAITabs = accounts::kMaxAIs;

// The AIs a window shows for `state`: the server's own list when the state carries one (Sessions::aisKnown),
// in its order; otherwise, from a server before the list, the AIs of the sessions it holds, each once, in the
// order of its first session. The server's list names no model: an AI's model is the server's, per session. A name
// that is not aiNameShown is left out, and named once in `dropped` when given; past kMaxAITabs AIs the rest
// are left out, and counted in `past` when given. Time linear in the list or the sessions.
std::vector<AIInfo> aisOf(const Sessions& state, std::vector<std::string>* dropped = nullptr,
    std::size_t* past = nullptr);

// The drafts the window keeps for AIs of its server that have no tab, by AI name: what the person typed to an
// AI the server's list then left out, given back when an AI of that name has a tab again (applyAIs). The
// window keeps them across launches by server and name (tab_order.h KeptChange) and never deletes one itself.
using KeptDrafts = std::map<std::string, std::string>;

// What applyAIs changed: the names of the AIs whose tabs it added, in the order it added them, the ids
// (Tab::id) of the AIs' tabs it removed, whether the kept drafts changed, and how: the drafts it kept (`put`, a
// removed tab's AI and draft) and those it gave back to a new tab (`taken`, the AI and the draft given).
struct AIChanges {
    std::vector<std::string> added;
    std::vector<std::size_t> removed;
    bool keptChanged = false;
    std::vector<std::pair<std::string, std::string>> put;
    std::vector<std::pair<std::string, std::string>> taken;
};

// Brings the model's AI tabs to `ais` (models/Window.tla AddAI, RemoveAI). With `exact` (the server's
// own list), each AI's tab whose AI the list does not name is removed (Model::remove_ais: its transcript
// and queue, which are the server's, go with it, and if it was active the tab selected before it shows); without (the
// AIs of an older server's sessions, which name only the AIs that have one), none is. A removed tab's draft,
// when it is not empty, goes into `kept` under its AI's name. Each AI the list names that has no tab gets one
// (Model::add_ais), at the end of the AIs' zone, in the order `savedOrder` (tab_order.h) names them, then in the
// list's order, with the draft `kept` holds for its name, which then leaves `kept`. The tabs already standing keep
// their order. Time linear in the tabs, the list and the saved order. Pure: no OS.
AIChanges applyAIs(Model& model, const std::vector<AIInfo>& ais, bool exact,
    const std::vector<std::string>& savedOrder, KeptDrafts* kept = nullptr);

// The stop of tab i's AI's work (Command-Escape) as an action: true, with the session the tab shows (the session
// the action names), when i is an AI's tab that shows one; otherwise false. A stop carries no text, changes nothing
// in the window, and is sent whatever the session shows and whether or not the link is up (it waits in the outbox, in
// order): the server decides, against its state when it processes the stop.
bool stopTarget(const Model& model, std::size_t i, const Mirror& mirror, SessionId* session);
// /stop all (Glenn, 2026-12-09: the blank slate). To a server whose Hello names kCapBlankSlate (`capabilities`), one
// stop that says kStopAll, naming `shown` (the session the tab shows; 0 for none: the AI's first in `state`): the
// server ends every turn of AI `ai`, drops its queued prompts, self-wakes and declarations, and stops its sub-agents
// (Hub::blankSlate). To one known to lack it, a plain stop of every live session of the AI, `shown` first, each once.
// Capabilities not known (nullopt): both, the plain stops first. As stopTarget's, each is sent whatever the session
// shows; the server decides. Empty when there is no session to name.
inline constexpr std::string_view kStopAll = "all";
std::vector<Action> stopAllActions(const Sessions& state, const std::string& ai, SessionId shown,
                                   const std::optional<std::string>& capabilities);

// What a confirmed /close sends from tab i: a close naming the session the tab shows, then an ensure naming its AI, so
// that the AI has a session to show again once the server has closed this one (an ensure makes one only for an AI
// with no open session). Empty when i is not an AI's tab, shows no session yet, or is the primary conversation. The
// server decides whether the session closes (sync/hub.h Hub::apply); once the one it showed is gone, the window shows
// its neighbour, the next older session of its AI the state holds, else the AI's first (sync/mirror.cpp). `archive` (Command-W, confirmed): a stop of the session first,
// then the close, which says "archive" and which the server carries out while the AI works in the session too.
// `session`, when not 0: that session of the tab's AI in place of the one shown (Command-W from the open session menu
// archives the session lit there). The archive's stop says kArchiveClose, the session's turn alone (closing one tab of
// several stops no AI), unless `capabilities` (the server's Hello) is known and lacks kCapStopBlank: then it is a plain
// stop, as such a server takes it.
inline constexpr std::string_view kArchiveClose = "archive";
std::vector<Action> closeActions(const Model& model, std::size_t i, const Mirror& mirror, bool archive = false,
                                 SessionId session = 0, const std::optional<std::string>& capabilities = std::nullopt);

} // namespace nexus::sync
