// The window's side of the down state: brings the window's model (model.h) up to the sessions nexus-server sends
// (sync/sessions.h). Which session an AI's tab shows is the window's own, kept here and nowhere on the server or the
// wire: the AI's first session (the lowest id) in the first state that holds one, and that one from then on, until
// the person chooses another of the AI's sessions from the tab's list (show; sync/tab_sessions.h), makes a new one in
// the tab (awaitNew: the tab shows it once a state holds it), loads an archived one (awaitLoadShown: the same, by its
// id), or the server holds it no more (the person closed it):
// then the AI's first session in the state, from its start (models/TabSessions.tla). The
// mirror appends the session's closed entries in order, each once. Changes to the server's bus sender list can hide
// or reveal bus rows within those entries. An entry still open (the AI's text as it grows) is not
// appended: the mirror holds it (open()) for the window to show after the transcript, and appends it once it is
// closed. When a state's tail starts past what the window has shown (it was away for longer than the tail holds), the
// window gets a notice of how many entries it did not receive, then the tail. Each entry appended carries its index in
// the session's transcript, plus one (Entry::origin), so that what the server keeps per entry finds it. The model's queue is made the server's:
// the prompts the server took from the queue's head (delivered at a turn's end) leave it, and the prompts queued since
// are appended. Sessions no AI tab shows are left out.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "model.h"
#include "sync/sessions.h"

namespace nexus::sync {

// The notice for `count` entries the window did not receive.
std::string notShownNotice(std::uint64_t count);

class Mirror {
public:
    // Returns true if it changed the model or the open entry it holds.
    bool apply(Model& model, const Sessions& state);

    // The session an AI's tab (by Tab::id) shows: 0 until a state has held one of the AI's.
    SessionId session(std::size_t id) const;

    // What the window has shown of the session behind an AI's tab (by Tab::id): the transcript index of the next
    // entry to show.
    struct Seen {
        std::uint64_t next = 0;
    };
    Seen seen(std::size_t id) const;
    bool missingHistory(std::size_t id) const {
        const auto it = seen_.find(id);
        return it != seen_.end() && it->second.missingHistory;
    }

    // The AI's entry still growing in the session behind an AI's tab (by Tab::id), as the last state applied
    // holds it: the entry at seen(id).next, still open. Null when there is none.
    const SessionEntry* open(std::size_t id) const;

    // What the AI of the session behind an AI's tab (by Tab::id) is doing, as the last state applied that held
    // the session says: null until a state has held it, or when the last state applied did not.
    std::uint32_t activeAgents(std::size_t id) const;
    const Activity* activity(std::size_t id) const;
    // Whether that AI is out of credits, as the last state applied that held the session says: not, until one has.
    Credits credits(std::size_t id) const;
    // Whether that AI's harness is compacting its context now, as the last state applied that held the session says.
    bool compacting(std::size_t id) const;
    // Unix milliseconds, zero when the session has no live hold or is no longer mirrored.
    std::uint64_t headsDownUntilMs(std::size_t id) const;

    // The person chose session `id` for the AI tab at index `i` (sync/tab_sessions.h): from now on the tab shows it,
    // from its start, as a new tab does. Each session keeps its own draft: the tab's draft is kept for the session it
    // left, and the draft it had for `id` comes back (empty for none). The next apply brings its entries. Any new
    // session the tab awaited is no longer awaited: the person's choice wins. False, and the transcript as it was,
    // unless `id` is a session of the tab's AI in `state` other than the one it shows (one that is not the AI's
    // changes nothing at all).
    bool show(Model& model, std::size_t i, SessionId id, const Sessions& state);
    // Command-N on the AI tab `tabId`: the window sent a create of a session with its AI, as action number `action`.
    // The tab shows the AI's first session with an id above `above` (the highest id of the AI's the window holds, or
    // the one it shows) once a state holds it, as show would; a state past `action` (Sessions::nextAction) that holds
    // none ends the wait: the create was refused, or its session closed already.
    void awaitNew(std::size_t tabId, SessionId above, std::uint64_t action);
    // The id above which the tab (by Tab::id) awaits a new session; 0 when it awaits none.
    SessionId awaiting(std::size_t tabId) const;
    // Command-N as the window does it (Glenn, 2026-12-04: "Do not even show \"a new session with rowan is being made\"
    // just queue up anything i type and enter in prompt the end."): awaitNew, and the new session's page at once, in
    // the frame of the press: the tab at index `i` keeps the contents and draft of the session it shows (setKept), and
    // its transcript and prompt are empty. session() still names the session it showed until the new one comes; the
    // tab is pending meanwhile. When it comes it takes the tab with nothing cleared or swapped (what was typed stays);
    // a refused create puts the tab back on the session it showed, as it kept it.
    void awaitNewShown(Model& model, std::size_t i, SessionId above, std::uint64_t action);
    // Whether the tab (by Tab::id) shows a new session's page that the server has not made yet.
    bool pending(std::size_t tabId) const;
    // How a pending tab's wait ended, once, for FrameHost to send or give back what was typed meanwhile: Made with the
    // new session's id, Refused (the create answered with none), Left (the person picked another session), Closed
    // (the person closed the page, closeNewPage); None while it waits, or when there was no pending wait.
    enum class WaitEnd { None, Made, Refused, Left, Closed };
    std::pair<WaitEnd, SessionId> takeWaitEnd(std::size_t tabId);

    // Command-W on the new session's page before the server made it (Glenn, 2026-12-04: "please always, immediately,
    // close that new session window, clean it up in the background as needed. user input cmd-w must have instant
    // feedback."): in this frame the tab at index `i` goes back to the session it showed, as it kept it at the press,
    // its draft with what was typed on the page after it (leaveNewPage), and the wait ends Closed. The create is not
    // taken back: the session it makes is remembered, never shown, and archived once a state holds it (takeArchives);
    // a create the server refuses leaves nothing to archive, and one not sent yet (createDue) is never sent. False,
    // and nothing changed, when the tab shows no such page (models/TabSessions.tla CloseNew).
    bool closeNewPage(Model& model, std::size_t i, const Sessions& state);
    // The sessions made by creates whose page was closed (closeNewPage), each once, as the state that first holds it
    // was applied: for FrameHost to archive (sync::closeActions with `archive`).
    std::vector<SessionId> takeArchives() { return std::exchange(archives_, {}); }
    // The sessions the window archived that way and the state still holds: never shown, picked or given way to.
    bool archived(SessionId id) const { return archived_.contains(id); }
    const std::set<SessionId>& archivedSessions() const { return archived_; }
    // The mark of the create of a page closed (closeNewPage) or left by a pick (show) whose answer the window has not
    // seen yet (0: none), by Tab::id. A left page's session is kept, never archived; either way the next Command-N's
    // create waits for that answer (awaitNewDeferred), so the window tells the sessions apart.
    SessionId dropping(std::size_t tabId) const;
    // Command-N on the AI tab at index `i` while a closed page's create is still with the server (dropping): its page
    // at once, as awaitNewShown, but the create waits until the closed one is answered, so the window tells the two
    // sessions apart (one create with the server at a time); createDue says when to send it.
    void awaitNewDeferred(Model& model, std::size_t i);
    // Whether the tab (by Tab::id) holds such a page whose create may go now (the closed one answered); whether it
    // holds one at all.
    bool createDue(std::size_t tabId) const;
    bool deferred(std::size_t tabId) const;
    // The deferred create sent, as action `action`, awaiting the AI's first session above `above` (newSession's mark).
    void createSent(std::size_t tabId, SessionId above, std::uint64_t action);
    // The deferred create refused before it went (newSession said no: the sessions full): as a create the server
    // refused, the tab goes back to the session it showed and the wait ends Refused.
    void createRefused(Model& model, std::size_t i, const Sessions& state);
    // Whether Command-N in the tab would make a second new session: a new one awaited or deferred (newSession's
    // `awaiting`).
    SessionId newOnItsWay(std::size_t tabId) const;

    // Command-L on the AI tab at index `i`: load archived session `id` (Glenn, 2026-12-04: "command-l = LOAD"). One
    // create or load of the tab's is with the server at a time (models/TabSessions.tla OneCreateOut), so the window
    // tells the sessions apart: Command-N's is the AI's first above a mark, which a loaded session's old id may be.
    // The press is answered in its frame as Command-N's is (awaitNewShown): the session's page at once, pending, its
    // prompt empty, what is typed and entered meanwhile kept for it; it takes the tab with nothing cleared once a state
    // holds it, and a state past the load's action that holds none ends the wait Refused (the limit on open sessions),
    // the tab back on the session it showed. A page already pending is left first (leavePage). The load goes now
    // (loadSent, with its action number) when no create or load of the tab's is with the server; else it waits
    // (deferred, as awaitNewDeferred) and goes when that one is answered (createDue), whatever its answer
    // (models/TabSessions.tla Load). FrameHost::newPagesAfterApply sends it. Nothing, false, for a load of the session
    // the tab awaits already, or one the tab shows.
    bool awaitLoadShown(Model& model, std::size_t i, SessionId id);
    // The load awaitLoadShown left waiting may go now: true when no create or load of the tab's is out (outstanding).
    // FrameHost sends it then and calls loadSent with its action number.
    void loadSent(std::size_t tabId, std::uint64_t action);
    // The archived session the tab (by Tab::id) awaits back, sent or deferred; 0 when it awaits none.
    SessionId loading(std::size_t tabId) const;
    // Whether a create or load of the tab's, left or closed, is still with the server unanswered as far as the window
    // has seen (dropping, for a create; or a load's): a new create or load of the tab's waits for it.
    bool outstanding(std::size_t tabId) const { return dropped_.contains(tabId); }
    // The highest id of the tab's AI any state applied has held: Command-N's mark is at least this (FrameHost), so a
    // session loaded back (its id old, held once) is never taken for the new one (models/TabSessions.tla seenMax).
    SessionId highestSeen(std::size_t tabId) const {
        const auto it = seenMax_.find(tabId);
        return it == seenMax_.end() ? 0 : it->second;
    }
    // The session the left or closed page's load names, while it is outstanding; 0 for a create's, or none.
    SessionId droppingLoad(std::size_t tabId) const {
        const auto it = dropped_.find(tabId);
        return it == dropped_.end() ? 0 : it->second.back;
    }
    // Off a pending page (a new session's or a load's) before its session came, for another press that brings its own
    // page at once (Command-N on a load's page, Command-L on any): as a pick leaves it (show), the wait ends Left, a
    // create or load already sent is kept in mind until answered (its session kept, never archived), one deferred is
    // never sent, and the tab is back on the session it showed as it kept it, its draft with what was typed on the
    // page and not entered, for the next page's press to keep again. FrameHost settles what was entered there
    // (sendAfterCreate) before the next page is made. False with none.
    bool leavePage(Model& model, std::size_t i, const Sessions& state);

    // Forgets the tab (by Tab::id) whose AI left the server's list (sync/client.h applyAIs): the session it
    // showed and what it showed of it. Ids are never reused, so an AI that comes back has a new tab, which starts
    // from the session's first entries as any new tab does.
    void forget(std::size_t id);
    void clearOpen(std::size_t tabId);

    // How many sessions each AI tab keeps the contents of once it switches away from them (Command-N, Command-W's
    // fall-back, the session menu), so that switching back shows them in the same frame (Glenn, 2026-12-04: "the old
    // session should maintain its contents so i can switch to it instantly."): the transcript as the window held it and
    // what it had shown of it, brought up to date by the next apply from where it left off. The least recently left
    // goes first past the bound; 0 keeps none (each switch starts the session from its tail, as before). The window
    // sets it from ui_style sessions_kept_per_tab.
    void setKept(std::size_t perTab) { keptPerTab_ = perTab; }
    // The held bubble of session `id` (Tab::held while a tab shows it, else kept for its return): each session keeps
    // its own (Glenn, 2026-12-05: "I should actually be able to queue up stuff in one session, switch to another, queue
    // up stuff in that session, switch back and between, and the queues remain there, inside each session.").
    std::string heldOf(const Model& model, SessionId id) const;
    // Puts `text` back before what session `id` holds (a send that did not go): in the tab that shows it, or kept for
    // its return.
    void restoreHeld(Model& model, SessionId id, std::size_t tabId, std::string text);
    // Whether the tab (by Tab::id) keeps session `id`'s contents.
    bool keeps(std::size_t tabId, SessionId id) const { return kept_.contains({tabId, id}); }

private:
    struct BusSlot {
        std::uint64_t rawIndex;
        std::size_t ordinaryBefore;    // independent of any insertions or removals of other bus rows
        bool visible;
        std::unique_ptr<Entry> withdrawn{};  // a row this window previously displayed, retained through a roster outage
    };
    struct Shown {
        std::uint64_t next = 0;
        std::uint64_t epoch = 0;
        EntryRef open;
        std::uint32_t agents = 0;
        bool missingHistory = false;
        bool held = false;              // the last state applied held the session
        Activity activity = Activity::Idle;
        Credits credits{};
        bool compacting = false;
        std::uint64_t headsDownUntilMs = 0;
        std::optional<std::vector<std::string>> busSenders;
        std::vector<BusSlot> bus;
        std::size_t visibleBus = 0;
        std::uint64_t tailFirst = 0;
    };
    static bool reconcileBus(Model& model, std::size_t tab, Shown& seen, const SessionView& view);
    // The tab at index i shows `view` from its start: the transcript only goes, what the person holds to send stays.
    // `keepLeaving`: the session it leaves keeps its contents (keep).
    void restart(Model& model, std::size_t i, const SessionView& view, bool keepLeaving = true);
    // The tab at index i keeps the contents of `from`, the session it leaves, the least recently left going past the
    // bound.
    void keep(Model& model, std::size_t i, SessionId from);
    // The tab at index i leaves the new session's page before the session came, for `to`: its draft comes back with
    // what was typed on the page after it.
    void leaveNewPage(Model& model, std::size_t i, SessionId to);
    // The tab at index i goes to session `to` by the person's choice (show, Command-N): its draft is kept for the
    // session it leaves, and `to`'s comes back.
    void swapDraft(Model& model, std::size_t i, SessionId to);
    // The same for the held bubble, which belongs to its session (heldOf); the prompt's draft is swapDraft's.
    void swapHeld(Model& model, std::size_t i, SessionId to);
    std::map<std::size_t, SessionId> session_;   // tab id -> the session it shows: the window's own, never sent
    struct Awaited {
        SessionId above = 0;        // the tab awaits the AI's first session above this id (Command-N)
        std::uint64_t action = 0;   // the create's action number; 0 when not known
        bool pending = false;       // the tab shows the new session's page already (awaitNewShown)
        bool deferred = false;      // its create waits for a closed page's to be answered (awaitNewDeferred)
        SessionId back = 0;         // or: Command-L, the archived session it awaits back (awaitLoadShown), above 0
    };
    struct Dropped {
        SessionId above = 0;        // the closed page's create makes the AI's first session above this id
        std::uint64_t action = 0;   // the create's action number
        bool keep = false;          // the page was left by a pick (show), not closed: its session stays, unarchived
        SessionId back = 0;         // a load's (Command-L): the session it brings back, above 0
    };
    std::map<std::size_t, SessionId> seenMax_;  // tab id -> highestSeen
    std::map<std::size_t, Dropped> dropped_;   // tab id -> a closed or left page's create, not yet seen answered
    std::set<SessionId> archived_;             // sessions archived that way the state still holds
    std::vector<SessionId> archives_;          // to be archived, for FrameHost (takeArchives)
    std::map<std::size_t, std::pair<WaitEnd, SessionId>> waitEnds_;
    std::map<std::size_t, Awaited> awaiting_;  // tab id -> the new session it awaits
    std::map<SessionId, std::string> drafts_;  // the drafts of sessions no tab shows now, kept for their return
    std::map<SessionId, std::string> helds_;   // the held bubbles of sessions no tab shows now, kept for their return
    std::map<std::size_t, Shown> seen_;
    struct Kept {
        std::vector<Entry> transcript;
        Shown seen;
        std::uint64_t left = 0;     // when the tab left it, in switches: the least recent goes first
    };
    std::map<std::pair<std::size_t, SessionId>, Kept> kept_;    // (tab id, session) -> its contents
    std::size_t keptPerTab_ = 4;
    std::uint64_t switches_ = 0;
};

} // namespace nexus::sync
