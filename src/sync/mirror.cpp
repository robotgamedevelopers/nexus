#include "sync/mirror.h"
#include "sync/signin.h"

#include <algorithm>
#include <vector>

namespace nexus::sync {

namespace {

// How many of `mine`'s oldest prompts the server took from the queue, given that its queue is now `theirs`: the fewest
// after which the rest of `mine` is where `theirs` starts. The server's queue changes only by taking from its head and
// putting at its end, so the rest of `mine` is always a start of `theirs` for some count (all of it, at worst), and
// any count that fits leaves the same queue.
std::size_t takenFrom(const std::vector<std::string>& mine, const std::vector<std::string>& theirs) {
    std::size_t k = 0;
    while (k < mine.size() &&
           (mine.size() - k > theirs.size() || !std::equal(mine.begin() + static_cast<std::ptrdiff_t>(k), mine.end(),
                                                           theirs.begin()))) {
        ++k;
    }
    return k;
}

} // namespace

std::string notShownNotice(std::uint64_t count) {
    return std::to_string(count) + (count == 1 ? " earlier entry not shown" : " earlier entries not shown");
}

SessionId Mirror::session(std::size_t id) const {
    auto it = session_.find(id);
    return it == session_.end() ? 0 : it->second;
}

Mirror::Seen Mirror::seen(std::size_t id) const {
    auto it = seen_.find(id);
    return it == seen_.end() ? Seen{} : Seen{it->second.next};
}

const SessionEntry* Mirror::open(std::size_t id) const {
    auto it = seen_.find(id);
    return it == seen_.end() ? nullptr : it->second.open.get();
}

std::uint32_t Mirror::activeAgents(std::size_t id) const {
    auto it = seen_.find(id);
    return it == seen_.end() || !it->second.held ? 0 : it->second.agents;
}

Credits Mirror::credits(std::size_t id) const {
    auto it = seen_.find(id);
    return it == seen_.end() || !it->second.held ? Credits{} : it->second.credits;
}

bool Mirror::compacting(std::size_t id) const {
    auto it = seen_.find(id);
    return it != seen_.end() && it->second.held && it->second.compacting;
}

const Activity* Mirror::activity(std::size_t id) const {
    auto it = seen_.find(id);
    return it == seen_.end() || !it->second.held ? nullptr : &it->second.activity;
}

void Mirror::clearOpen(std::size_t tabId) {
    auto it = seen_.find(tabId);
    if (it != seen_.end()) {
        // The window just cleared this transcript locally. A future roster change must not bring it back.
        it->second.missingHistory = false;
        it->second.bus.clear();
        it->second.visibleBus = 0;
        if (it->second.open) {
            it->second.open.reset();
            ++it->second.next;
        }
    }
}

void Mirror::forget(std::size_t id) {
    session_.erase(id);
    seen_.erase(id);
    awaiting_.erase(id);
    waitEnds_.erase(id);
    dropped_.erase(id);
    seenMax_.erase(id);
    std::erase_if(kept_, [&](const auto& k) { return k.first.first == id; });
}

void Mirror::keep(Model& model, std::size_t i, SessionId from) {
    const std::size_t id = model.tab(i).id;
    if (keptPerTab_ > 0) {
        auto shown = seen_.find(id);
        Kept leaving{model.tab(i).transcript, shown == seen_.end() ? Shown{} : std::move(shown->second), ++switches_};
        kept_[{id, from}] = std::move(leaving);
        std::size_t count = 0;
        for (const auto& [key, k] : kept_) count += key.first == id;
        while (count > keptPerTab_) {
            auto oldest = kept_.end();
            for (auto it = kept_.begin(); it != kept_.end(); ++it)
                if (it->first.first == id && (oldest == kept_.end() || it->second.left < oldest->second.left))
                    oldest = it;
            kept_.erase(oldest);
            --count;
        }
    }
}

void Mirror::restart(Model& model, std::size_t i, const SessionView& view, bool keepLeaving) {
    const std::size_t id = model.tab(i).id;
    // The session it leaves keeps its contents (setKept), the least recently left of the tab's going past the bound.
    if (const auto from = session_.find(id); keepLeaving && from != session_.end() && from->second != view.id)
        keep(model, i, from->second);
    session_[id] = view.id;
    model.clear_output(i);  // the transcript only: what the person holds to send stays
    // One it kept comes back as it was, in this frame, and the next apply goes on from where it left off; never a
    // blank page while the window holds its contents. A context cleared since starts it over.
    if (const auto back = kept_.find({id, view.id}); back != kept_.end()) {
        Kept k = std::move(back->second);
        kept_.erase(back);
        if (k.seen.epoch == view.info.contextEpoch) {
            for (Entry& e : k.transcript) model.append(i, std::move(e));
            seen_[id] = std::move(k.seen);
            seen_[id].held = false;     // its activity and the rest come from the next state applied
            return;
        }
    }
    seen_[id] = {};
    seen_[id].epoch = view.info.contextEpoch;
}

void Mirror::swapDraft(Model& model, std::size_t i, SessionId to) {
    const std::size_t tabId = model.tab(i).id;
    if (const SessionId from = session(tabId); from != 0 && !model.tab(i).draft.empty())
        drafts_[from] = model.tab(i).draft;
    const auto kept = drafts_.find(to);
    model.set_draft(i, kept == drafts_.end() ? std::string() : kept->second);
    if (kept != drafts_.end()) drafts_.erase(kept);
}

void Mirror::swapHeld(Model& model, std::size_t i, SessionId to) {
    const std::size_t tabId = model.tab(i).id;
    if (const SessionId from = session(tabId); from != 0 && from != to && !model.tab(i).held.empty())
        helds_[from] = model.tab(i).held;
    if (session(tabId) == to) return;
    model.pop_held(i);
    if (const auto kept = helds_.find(to); kept != helds_.end()) {
        model.restore_held(i, std::move(kept->second));
        helds_.erase(kept);
    }
}

std::string Mirror::heldOf(const Model& model, SessionId id) const {
    for (std::size_t i = 0; i < model.tab_count(); ++i)
        if (model.tab(i).kind == TabKind::AI && !pending(model.tab(i).id) && session(model.tab(i).id) == id)
            return model.tab(i).held;
    const auto kept = helds_.find(id);
    return kept == helds_.end() ? std::string() : kept->second;
}

// A stop in another window refused a send already in flight. Keep any newer typing
// and put the earlier words first, including when the tab now shows another session.
void Mirror::restoreDraft(Model& model, SessionId id, std::string text) {
    if (!id || text.empty()) return;
    for (std::size_t i = 0; i < model.tab_count(); ++i) {
        const auto& tab = model.tab(i);
        if (tab.kind != TabKind::AI || pending(tab.id) || session(tab.id) != id) continue;
        if (!tab.draft.empty()) text += std::string(kHeldJoin) + tab.draft;
        model.set_draft(i, std::move(text));
        return;
    }
    auto& later = drafts_[id];
    if (!later.empty()) text += std::string(kHeldJoin) + later;
    later = std::move(text);
}

void Mirror::restoreHeld(Model& model, SessionId id, std::size_t tabId, std::string text) {
    for (std::size_t i = 0; i < model.tab_count(); ++i) {
        const Tab& tab = model.tab(i);
        if (tab.kind != TabKind::AI) continue;
        if (id == 0 ? tab.id == tabId : !pending(tab.id) && session(tab.id) == id) {
            model.restore_held(i, std::move(text));
            return;
        }
    }
    if (id == 0) return;
    auto& held = helds_[id];
    held = held.empty() ? std::move(text) : text + std::string(kHeldJoin) + held;
}

void Mirror::leaveNewPage(Model& model, std::size_t i, SessionId to) {
    // Off the new session's page before it came: the draft `to` kept comes back, and what was typed on the page
    // after it, so neither is lost.
    std::string draft;
    if (const auto kept = drafts_.find(to); kept != drafts_.end()) {
        draft = std::move(kept->second);
        drafts_.erase(kept);
    }
    const std::string& typed = model.tab(i).draft;
    if (!typed.empty()) draft = draft.empty() ? typed : draft + "\n" + typed;
    model.set_draft(i, std::move(draft));
    // The held bubble `to` kept comes back, before what was held on the page.
    if (const auto kept = helds_.find(to); kept != helds_.end()) {
        model.restore_held(i, std::move(kept->second));
        helds_.erase(kept);
    }
}

bool Mirror::show(Model& model, std::size_t i, SessionId id, const Sessions& state) {
    if (i >= model.tab_count()) return false;
    const Tab& tab = model.tab(i);
    if (tab.kind != TabKind::AI || tab.primaryChat()) return false;
    const SessionView* view = state.find(id);
    if (view == nullptr || view->info.aiName != tab.name || archived_.contains(id)) return false;
    const bool wasPending = pending(tab.id);
    const Awaited awaited = wasPending ? awaiting_.at(tab.id) : Awaited{};
    awaiting_.erase(tab.id);
    if (wasPending) {
        // The page it leaves is the new session's, blank; the one it showed before was kept at the press. Its create,
        // if sent, is kept in mind until answered (dropped_, keep: its session stays, not archived).
        if (!awaited.deferred) dropped_[tab.id] = Dropped{awaited.above, awaited.action, true, awaited.back};
        waitEnds_[tab.id] = {WaitEnd::Left, 0};
        leaveNewPage(model, i, id);
        restart(model, i, *view, false);
        return true;
    }
    if (session(tab.id) == id) return false;
    swapDraft(model, i, id);
    swapHeld(model, i, id);
    restart(model, i, *view);
    return true;
}

void Mirror::awaitNew(std::size_t tabId, SessionId above, std::uint64_t action) {
    if (above != 0) awaiting_[tabId] = Awaited{above, action};
}

void Mirror::awaitNewShown(Model& model, std::size_t i, SessionId above, std::uint64_t action) {
    if (above == 0 || i >= model.tab_count()) return;
    const std::size_t tabId = model.tab(i).id;
    awaitNew(tabId, above, action);
    awaiting_[tabId].pending = true;
    waitEnds_.erase(tabId);
    // The new session's page at once: the one it leaves keeps its contents and its draft, and the prompt is empty.
    if (const SessionId from = session(tabId); from != 0) {
        keep(model, i, from);
        if (!model.tab(i).draft.empty()) drafts_[from] = model.tab(i).draft;
        // Its held bubble is its own: kept for its return, and the new page holds none.
        if (!model.tab(i).held.empty()) helds_[from] = model.tab(i).held;
        model.pop_held(i);
    }
    model.set_draft(i, std::string());
    model.clear_output(i);
    seen_[tabId] = {};
}

bool Mirror::pending(std::size_t tabId) const {
    const auto it = awaiting_.find(tabId);
    return it != awaiting_.end() && it->second.pending;
}

std::pair<Mirror::WaitEnd, SessionId> Mirror::takeWaitEnd(std::size_t tabId) {
    const auto it = waitEnds_.find(tabId);
    if (it == waitEnds_.end()) return {WaitEnd::None, 0};
    const auto end = it->second;
    waitEnds_.erase(it);
    return end;
}

SessionId Mirror::awaiting(std::size_t tabId) const {
    const auto it = awaiting_.find(tabId);
    return it == awaiting_.end() || it->second.deferred ? 0 : it->second.above;
}

SessionId Mirror::newOnItsWay(std::size_t tabId) const {
    const auto it = awaiting_.find(tabId);
    // A load's page is no new session: Command-N on it leaves it (leavePage) and makes one.
    if (it == awaiting_.end() || it->second.back != 0) return 0;
    return it->second.deferred ? std::max<SessionId>(it->second.above, 1) : it->second.above;
}

SessionId Mirror::dropping(std::size_t tabId) const {
    const auto it = dropped_.find(tabId);
    return it == dropped_.end() ? 0 : it->second.above;
}

bool Mirror::deferred(std::size_t tabId) const {
    const auto it = awaiting_.find(tabId);
    return it != awaiting_.end() && it->second.deferred;
}

bool Mirror::createDue(std::size_t tabId) const { return deferred(tabId) && !dropped_.contains(tabId); }

void Mirror::awaitNewDeferred(Model& model, std::size_t i) {
    if (i >= model.tab_count()) return;
    const std::size_t tabId = model.tab(i).id;
    // The page as awaitNewShown makes it; the wait has no mark until its create goes (createSent).
    awaitNewShown(model, i, std::max<SessionId>(session(tabId), 1), 0);
    awaiting_[tabId].deferred = true;
}

void Mirror::createSent(std::size_t tabId, SessionId above, std::uint64_t action) {
    const auto it = awaiting_.find(tabId);
    if (it == awaiting_.end() || !it->second.deferred) return;
    it->second = Awaited{above, action, true, false, it->second.back};
}

void Mirror::loadSent(std::size_t tabId, std::uint64_t action) {
    const auto it = awaiting_.find(tabId);
    if (it == awaiting_.end() || it->second.back == 0) return;
    it->second.action = action;
    it->second.deferred = false;
}

SessionId Mirror::loading(std::size_t tabId) const {
    const auto it = awaiting_.find(tabId);
    return it == awaiting_.end() ? 0 : it->second.back;
}

bool Mirror::leavePage(Model& model, std::size_t i, const Sessions& state) {
    if (i >= model.tab_count()) return false;
    const std::size_t tabId = model.tab(i).id;
    const auto it = awaiting_.find(tabId);
    if (it == awaiting_.end() || !it->second.pending) return false;
    // As show leaves it for the session the tab showed: back on that session's page as it was kept at the press, its
    // draft with what was typed here after it, for the next page's press to keep again (awaitNewShown).
    if (!it->second.deferred)
        dropped_[tabId] = Dropped{it->second.above, it->second.action, true, it->second.back};
    awaiting_.erase(it);
    waitEnds_[tabId] = {WaitEnd::Left, 0};
    leaveNewPage(model, i, session(tabId));
    if (const SessionView* back = state.find(session(tabId))) restart(model, i, *back, false);
    else seen_[tabId] = {};
    return true;
}

bool Mirror::awaitLoadShown(Model& model, std::size_t i, SessionId id) {
    if (id == 0 || i >= model.tab_count()) return false;
    const std::size_t tabId = model.tab(i).id;
    if (session(tabId) == 0 || session(tabId) == id || loading(tabId) == id) return false;
    // The tab is on no pending page here (FrameHost left it first, leavePage), so the page it leaves is the shown
    // session's, kept as awaitNewShown keeps it; the load's page shows at once.
    awaitNewShown(model, i, std::max<SessionId>(session(tabId), 1), 0);
    Awaited& wait = awaiting_[tabId];
    wait.above = 0;
    wait.back = id;
    wait.deferred = true;       // until loadSent: createDue says when it may go
    archived_.erase(id);        // loaded: no longer one the window archived
    return true;
}

void Mirror::createRefused(Model& model, std::size_t i, const Sessions& state) {
    if (i >= model.tab_count()) return;
    const std::size_t tabId = model.tab(i).id;
    if (!deferred(tabId)) return;
    awaiting_.erase(tabId);
    waitEnds_[tabId] = {WaitEnd::Refused, 0};
    leaveNewPage(model, i, session(tabId));
    if (const SessionView* back = state.find(session(tabId))) restart(model, i, *back, false);
}

bool Mirror::closeNewPage(Model& model, std::size_t i, const Sessions& state) {
    if (i >= model.tab_count()) return false;
    const std::size_t tabId = model.tab(i).id;
    const auto it = awaiting_.find(tabId);
    if (it == awaiting_.end() || !it->second.pending) return false;
    // A create already with the server: its session is archived when it comes. A deferred one never goes, and the
    // closed page before it stays the one remembered.
    if (!it->second.deferred) dropped_[tabId] = Dropped{it->second.above, it->second.action, false, it->second.back};
    awaiting_.erase(it);
    waitEnds_[tabId] = {WaitEnd::Closed, 0};
    leaveNewPage(model, i, session(tabId));
    if (const SessionView* back = state.find(session(tabId))) restart(model, i, *back, false);
    else seen_[tabId] = {};     // gone meanwhile: the next apply gives the tab its neighbour
    return true;
}

bool Mirror::reconcileBus(Model& model, std::size_t tab, Shown& seen, const SessionView& view) {
    const auto& transcript = model.tab(tab).transcript;
    std::vector<TranscriptEdit> edits;
    std::size_t oldVisible = 0;
    for (auto& slot : seen.bus) {
        const std::size_t at = slot.ordinaryBefore + oldVisible;
        oldVisible += slot.visible;
        const SessionEntry* tail = nullptr;
        if (slot.rawIndex >= view.first && slot.rawIndex < view.total())
            tail = view.entries[static_cast<std::size_t>(slot.rawIndex - view.first)].get();
        const Entry* cached = slot.visible ? &transcript[at] : slot.withdrawn.get();
        const bool visible = tail ? tail->kind == EntryKind::Bus && tail->closed && visibleBus(tail->text, view)
                                  : cached && (slot.visible || view.busSenders) && visibleBus(cached->text, view);
        if (visible == slot.visible && (!visible || !tail || tail->text == transcript[at].text)) continue;
        TranscriptEdit edit{at, slot.visible, std::nullopt};
        if (visible) {
            if (tail) edit.replacement = Entry{EntryKind::Bus, tail->text, tail->accountEmailEnd, slot.rawIndex + 1, 0, false, false, tail->peer};
            else edit.replacement = std::move(*slot.withdrawn);
            slot.withdrawn.reset();
        } else {
            slot.withdrawn = std::make_unique<Entry>();
            edit.removed = slot.withdrawn.get();
        }
        edits.push_back(std::move(edit));
        if (visible != slot.visible) {
            if (visible) ++seen.visibleBus;
            else --seen.visibleBus;
            slot.visible = visible;
        }
    }
    if (edits.empty()) return false;
    model.edit_transcript(tab, std::move(edits));
    return true;
}

namespace {
// The AI's session that takes the place of `gone`, which `state` no longer holds: the next older (the row below it in
// the list), else the AI's first (models/TabSessions.tla Neighbour).
// A session the window archived (`archived`: closed by the person while it was being made, Mirror::closeNewPage) is
// never one: it is on its way out and never shown again (models/TabSessions.tla ShownNotArchived).
const SessionView* neighbour(const Sessions& state, const std::string& ai, SessionId gone,
                             const std::set<SessionId>& archived) {
    const SessionView* older = nullptr;
    const SessionView* first = nullptr;
    for (const auto& s : state.sessions()) {
        if (s->info.aiName != ai || archived.contains(s->id)) continue;
        if (!first) first = s.get();    // in id order: the first found has the lowest id
        if (s->id < gone && (!older || s->id > older->id)) older = s.get();
    }
    return older ? older : first;
}
} // namespace

bool Mirror::apply(Model& model, const Sessions& state) {
    bool changed = false;
    // A kept session the server holds no more (closed) is let go: nothing switches back to it.
    std::erase_if(kept_, [&](const auto& k) { return state.find(k.first.second) == nullptr; });
    std::erase_if(archived_, [&](SessionId id) { return state.find(id) == nullptr; });
    for (std::size_t i = 0; i < model.tab_count(); ++i) {
        const Tab& tab = model.tab(i);
        if (tab.kind != TabKind::AI) {
            continue;
        }
        for (const auto& s : state.sessions())
            if (s->info.aiName == tab.name) seenMax_[tab.id] = std::max(seenMax_[tab.id], s->id);
        // A closed page's create (closeNewPage): once a state shows it answered, the AI's first session above its mark
        // the window has not archived is archived, once, and never shown; with none (refused, or closed already)
        // nothing is. Before the tab's own wait, which never takes it (models/TabSessions.tla Receive).
        // Only once the state shows the create answered: before that a session above the mark may be another
        // window's, and the window's own create must not have a second beside it (createDue).
        // A session a state held before the answer is not the create's (another window's): the mark rises past it.
        if (const auto drop = dropped_.find(tab.id); drop != dropped_.end()) {
            if (drop->second.action != 0 && state.nextAction() > drop->second.action) {
                // A load's is the session it named, by its id; a create's the AI's first above the mark. A load's
                // session the tab shows, or that its page awaits back (Command-L on it again after Command-W on its
                // page), is the person's again: not archived (models/TabSessions.tla ReloadsClosed, LoadNotArchived).
                for (const auto& s : state.sessions())
                    if (!drop->second.keep && s->info.aiName == tab.name && !archived_.contains(s->id) &&
                            !(drop->second.back != 0 && (s->id == session(tab.id) || s->id == loading(tab.id))) &&
                            (drop->second.back != 0 ? s->id == drop->second.back : s->id > drop->second.above)) {
                        archived_.insert(s->id);
                        archives_.push_back(s->id);
                        break;
                    }
                dropped_.erase(drop);
            } else if (drop->second.back == 0) {
                for (const auto& s : state.sessions())
                    if (s->info.aiName == tab.name) drop->second.above = std::max(drop->second.above, s->id);
            } else if (state.find(drop->second.back) != nullptr) {
                drop->second.keep = true;   // open before the answer: another window loaded it, not the window's

            }
        }
        const SessionView* view = nullptr;
        // A new session the person made in this tab (Command-N, awaitNew): the AI's first above the mark, once the
        // state holds it, from its start, the draft and held messages kept.
        // A state that shows the create answered (its action number passed) and holds no such session ends the wait:
        // the server refused it, or it was closed before this window saw it (models/TabSessions.tla WaitEnds).
        // A load held back whose wait is over (the create or load before it answered) ends here too when the state
        // holds its session already (another window loaded it): no load is sent (models/TabSessions.tla Receive).
        if (const auto wanted = awaiting_.find(tab.id); wanted != awaiting_.end() &&
                (!wanted->second.deferred || (wanted->second.back != 0 && !dropped_.contains(tab.id)))) {
            const Awaited awaited = wanted->second;
            bool came = false;
            for (const auto& s : state.sessions()) {
                // Command-N's: the AI's first above the mark; Command-L's: the archived session itself, back.
                if (s->info.aiName == tab.name && !archived_.contains(s->id) &&
                        (awaited.back != 0 ? s->id == awaited.back : s->id > awaited.above)) {
                    came = true;
                    if (awaited.pending) {
                        // Its page and prompt were there from the press: it takes the tab with nothing cleared or
                        // swapped, so what was typed meanwhile stays and the page does not flicker.
                        session_[tab.id] = s->id;
                        seen_[tab.id] = {};
                        seen_[tab.id].epoch = s->info.contextEpoch;
                        waitEnds_[tab.id] = {WaitEnd::Made, s->id};
                        changed = true;
                    } else if (session(tab.id) != s->id) {
                        swapDraft(model, i, s->id);
                        swapHeld(model, i, s->id);
                        restart(model, i, *s);
                        changed = true;
                    }
                    break;
                }
            }
            const bool ended = came || (awaited.action != 0 && state.nextAction() > awaited.action);
            if (ended) awaiting_.erase(wanted);
            if (ended && !came && awaited.pending) {
                // The create was refused: the tab goes back to the session it showed, as it kept it, with its draft
                // and what was typed after it; what was entered goes to the held bubble (FrameHost).
                waitEnds_[tab.id] = {WaitEnd::Refused, 0};
                leaveNewPage(model, i, session(tab.id));
                if (const SessionView* back = state.find(session(tab.id))) restart(model, i, *back, false);
                changed = true;
            }
        }
        if (pending(tab.id)) {
            // The new session's page, blank until the session comes. The session it will go back to, if the page is
            // closed or refused, gives way to its neighbour now if it was closed meanwhile (models/TabSessions.tla
            // Shows), so the tab never names a session the server holds no more.
            if (const auto back = session_.find(tab.id);
                    back != session_.end() && !tab.primaryChat() && state.find(back->second) == nullptr)
                if (const SessionView* n = neighbour(state, tab.name, back->second, archived_)) back->second = n->id;
            continue;
        }
        auto shows = session_.find(tab.id);
        if (shows != session_.end()) {
            view = state.find(shows->second);
            if (view == nullptr && !tab.primaryChat() && (view = neighbour(state, tab.name, shows->second, archived_)) != nullptr) {
                // The session it showed was closed (archived, Command-W; the server holds it no more): the tab shows
                // its neighbour in the list now (models/TabSessions.tla Neighbour: the next older, else the AI's
                // first), from its start, as a new tab does. The draft and held messages stay, and the neighbour's
                // own held bubble comes back before them (each session's is its own: swapHeld).
                restart(model, i, *view);
                if (const auto kept = helds_.find(view->id); kept != helds_.end()) {
                    model.restore_held(i, std::move(kept->second));
                    helds_.erase(kept);
                }
                changed = true;
            }
        } else if ((view = neighbour(state, tab.name, 0, archived_)) != nullptr) {
            session_[tab.id] = view->id;     // the AI's first session, from now on
        }
        if (view == nullptr) {
            // The session is gone from the state: nothing of it is held, its open entry included, so no text of it
            // grows beside a cursor that says the window holds nothing.
            auto had = seen_.find(tab.id);
            if (had != seen_.end() && (had->second.held || had->second.open)) {
                had->second.held = false;
                had->second.open = nullptr;
                changed = true;
            }
            continue;
        }
        Shown& seen = seen_[tab.id];
        if (seen.epoch != view->info.contextEpoch || (seen.missingHistory && view->first == 0)) {
            // The transcript only: the held bubble is the person's and stays (Glenn, 2026-12-02: "the fisrt time i do a
            // bubble queue when i reconnect after restart, sometimems the bubble gets eaten").
            model.clear_output(i);
            seen = {};
            seen.epoch = view->info.contextEpoch;
            changed = true;
        }
        // A returning or expanded tail can supply bodies we dropped earlier. Usual appends and streaming updates
        // leave all earlier slots alone.
        if (!seen.held || seen.busSenders != view->busSenders || view->first < seen.tailFirst) {
            if (reconcileBus(model, i, seen, *view)) changed = true;
            seen.busSenders = view->busSenders;
        }
        seen.tailFirst = view->first;
        if (!seen.held || seen.activity != view->activity || seen.agents != view->activeAgents ||
                !(seen.credits == view->credits) || seen.compacting != view->compacting) {
            seen.held = true;
            seen.activity = view->activity;
            seen.agents = view->activeAgents;
            seen.credits = view->credits;
            seen.compacting = view->compacting;
            changed = true;
        }
        if (view->first > seen.next) {
            seen.missingHistory = true;
            model.append(i, Entry{EntryKind::Notice, notShownNotice(view->first - seen.next)});
            seen.next = view->first;
            changed = true;
        }
        while (seen.next < view->total()) {
            const SessionEntry& e = *view->entries[static_cast<std::size_t>(seen.next - view->first)];
            if (!e.closed) {
                break;
            }
            if (e.kind == EntryKind::Notice && !view->info.account.empty() &&
                    e.text == "Signed out of " + view->info.account + " in nexus.") {
                model.clear_output(i);
                seen.bus.clear();
                seen.visibleBus = 0;
                seen.missingHistory = false;
                ++seen.next;
                changed = true;
                continue;
            }
            // The account picker already explains how to sign in.
            if (e.kind == EntryKind::Notice && e.text == signInNeededNotice(view->info.account)) {
                ++seen.next;
                continue;
            }
            if (e.kind == EntryKind::Bus) {
                const bool visible = visibleBus(e.text, *view);
                seen.bus.push_back({seen.next, tab.transcript.size() - seen.visibleBus, visible});
                if (!visible) {
                    ++seen.next;
                    continue;
                }
                ++seen.visibleBus;
            }
            // Driver lifecycle diagnostics remain in server history, including on older servers.
            if (e.kind == EntryKind::Notice && e.text.starts_with(tab.name + "'s driver was ended by signal ")) {
                ++seen.next;
                continue;
            }
            model.append(i, Entry{e.kind, e.text, e.accountEmailEnd, seen.next + 1, e.detailStart, e.answer, e.continues, e.peer,
                                  e.compaction});
            ++seen.next;
            changed = true;
        }
        // What stopped the loop, if anything, is the entry still open.
        EntryRef open = seen.next < view->total() ? view->entries[static_cast<std::size_t>(seen.next - view->first)]
                                                  : nullptr;
        if (!(open == seen.open || (open && seen.open && *open == *seen.open))) {
            seen.open = std::move(open);
            changed = true;
        }
        // The queue: what the server took from its head leaves the model's, then the prompts queued since are put at
        // its end. The model's one way into a queue is queue(), which takes the tab's draft: so the person's draft is
        // put aside, each prompt queued through the draft, and the draft put back. All of it happens between two
        // rounds of the window, so the prompt never shows the queued text.
        const std::vector<std::string> mine = tab.queue;
        const std::size_t taken = takenFrom(mine, view->queue);
        for (std::size_t k = 0; k < taken; ++k) {
            model.take_queued(i);
            changed = true;
        }
        if (mine.size() - taken < view->queue.size()) {
            const std::string draft = tab.draft;
            for (std::size_t q = mine.size() - taken; q < view->queue.size(); ++q) {
                model.set_draft(i, view->queue[q]);
                model.queue(i);
            }
            model.set_draft(i, draft);
            changed = true;
        }
    }
    return changed;
}

} // namespace nexus::sync
