// /merge, the hub's part (docs/merge.md): it carries out what sync::merge::Run decides against the sessions the store
// holds. The pure part (the interleave, the trim, the choice of model and effort, the words, the state machine) is
// sync/merge.h; models/Merge.tla is the specification.

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "policy/host.h"
#include "pr/json.h"
#include "sync/client.h"
#include "sync/hub.h"
#include "sync/merge.h"

namespace nexus::sync {

namespace {

EntryRef notice(std::string text, bool answer, bool compaction) {
    SessionEntry e{EntryKind::Notice, std::move(text), true};
    e.answer = answer;
    e.compaction = compaction;
    return std::make_shared<const SessionEntry>(std::move(e));
}

Action internal(ActionKind kind, SessionId id, std::string text = {}) {
    Action a;
    a.kind = kind;
    a.session = id;
    a.text = std::move(text);
    return a;
}

// The efforts `catalog` (a harness's model catalog, Responder::catalog) lists for `model`; none when it lists none.
std::vector<std::string> catalogEfforts(const std::string& catalog, const std::string& model) {
    std::vector<std::string> out;
    if (catalog.empty() || model.empty()) return out;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, {catalog.data(), catalog.size()}, nullptr) || prJsonKind(d, 0) != PrJsonKind_Object)
        return out;
    const auto models = prJsonMember(d, 0, {"models", 6});
    if (models == kPrJsonMissing || prJsonKind(d, models) != PrJsonKind_Object) return out;
    const auto levels = prJsonMember(d, models, {model.data(), model.size()});
    if (levels == kPrJsonMissing || prJsonKind(d, levels) != PrJsonKind_Array) return out;
    for (std::uint32_t i = 0; i < prJsonCount(d, levels); ++i) {
        const auto el = prJsonElement(d, levels, i);
        if (prJsonKind(d, el) != PrJsonKind_String) continue;
        const auto v = prJsonString(d, el);
        out.emplace_back(v.data, v.size);
    }
    return out;
}

} // namespace

bool Hub::startMerge(const Action& action, const StoredSession& session, std::string* why, const std::string& client,
                     bool closeAll) {
    const std::string ai = session.info.aiName;
    const std::string command = closeAll ? "/close all" : "/merge";
    // /merge never asks: a merge that cannot start says why in the session it was typed in, and changes nothing.
    const auto refuse = [&](const std::string& text) {
        std::vector<SessionChange> said{{notice(text, true, false), {}}};
        if (commitNoticeOrdered(action.session, session, said, client, action.num, why)) refresh(action.session);
        if (why != nullptr) *why = "session " + std::to_string(action.session) + ": " + text;
        return false;
    };
    if (isPrimary(action.session) || ai == kPrimaryChat)
        return refuse(closeAll ? "The primary conversation is one session: /close all does not apply to it."
                               : "The primary conversation is one session: there is nothing to merge.");
    if (merges_.contains(ai))
        return refuse(std::string(merges_.at(ai).run.fresh() ? "A /close all" : "A merge") + " of " + ai +
                      "'s sessions is already under way.");
    std::vector<SessionId> sources;
    for (const SessionId id : store_.ids())
        if (const auto* s = store_.find(id); s && s->info.aiName == ai && !isPrimary(id)) sources.push_back(id);
    SessionInfo info;
    std::string error;
    if (!prepareSessionInfo(ai, nullptr, false, info, &error)) return refuse(command + " could not start: " + error);
    std::string policyWhy;
    const policy::MergeSettings settings = policy::mergeSettings(application_, bundlePath_(), policyWhy);
    if (!policyWhy.empty()) logQuiet(action.session, ai, "merge: the policy's merge settings: " + policyWhy);
    std::optional<merge::Ranking> ranking;
    if (const auto r = settings.ranking.find(info.harness); r != settings.ranking.end())
        ranking = merge::Ranking{r->second.models, r->second.efforts};
    std::vector<merge::Setting> found;
    std::vector<std::string> labels;
    for (const SessionId id : sources) {
        const auto* s = store_.find(id);
        labels.push_back(merge::label(ai, id));
        // The new session runs the AI's own harness: a session on another harness has no model it could start on.
        if (s->info.harness == info.harness) found.push_back({labels.back(), s->info.model, s->info.effort});
    }
    const std::string catalog = responder_ ? responder_->catalog(info) : std::string();
    merge::Choice choice;
    if (closeAll) {
        // /close all: the AI's current model and effort, the tab's it was typed in (its own harness's), never the
        // highest across them; else the AI's defaults.
        choice.ok = true;
        choice.model = session.info.harness == info.harness ? session.info.model : info.model;
        choice.effort = session.info.harness == info.harness ? session.info.effort : info.effort;
    } else {
        choice = merge::highest(info.harness, ranking, found,
            [&](const std::string& model) { return catalogEfforts(catalog, model); });
    }
    if (!choice.ok) return refuse(choice.why);
    // Room for the merged session: the sessions still at work stay open until their turns end.
    std::size_t staying = 0;
    for (const SessionId id : sources) staying += mergeBusy(id) ? 1 : 0;
    if (store_.size() - (sources.size() - staying) + 1 > limits_.sessions)
        return refuse(command + " needs room for the new session while " + std::to_string(staying) + " of " + ai +
                      "'s sessions finish their turns, and nexus keeps at most " + std::to_string(limits_.sessions) +
                      " sessions open. Archive another session, then " + command + " again.");
    info.model = choice.model;
    info.effort = choice.effort;
    // /close all's session has the name a new session has (none: "new session"); a merged one is "merged".
    info.name = closeAll ? std::string() : std::string(merge::kMergedName);
    info.clean = true;
    const SessionId made = store_.nextId();
    std::string failed;
    // The merged session and its light blue "Merging" bubble, in one step with the person's /merge.
    if (!storeCommit(made, {infoChange(info), {notice(merge::bubbleText(labels, closeAll), false, true), {}}}, client, action.num,
                     &failed)) {
        if (why != nullptr) *why = "no merged session made for " + ai + ": " + failed;
        return false;
    }
    refresh(made);
    if (responder_ != nullptr) responder_->made(made);
    logQuiet(made, ai, std::string(closeAll ? "close all" : "merge") + " of " + std::to_string(sources.size()) + " sessions started on " + info.harness + " (model " +
             (choice.model.empty() ? std::string("the harness's default") : choice.model) + ", effort " +
             (choice.effort.empty() ? std::string("the harness's default") : choice.effort) + ")");
    MergeState state{merge::Run(sources, closeAll), made, 0, 0, {}, {}, {}};
    state.labels = std::move(labels);
    merges_.emplace(ai, std::move(state));
    mergeStep(ai);
    return true;
}

// A session's live work that a merge waits for (Glenn, 2026-12-08: busy tabs never block it, and nexus waits for each
// tab's live turn to end): a turn open or about to begin, or its child agents. A session down, out of credits, or held
// for the person's choice at a model limit is merged as it stands. Messages held for it wait for it too: they go into
// it once it can take them, and an archived session could not.
bool Hub::mergeBusy(SessionId id) {
    const auto* s = store_.find(id);
    if (s == nullptr) return false;
    const auto act = activity_.find(id);
    const Activity activity = act == activity_.end() ? Activity::Idle : act->second.first;
    if (activity == Activity::Down) return false;
    if (const auto c = credits_.find(id); c != credits_.end() && c->second.out) return false;
    if (s->driver.modelLimitPending) return false;
    const auto& d = s->driver;
    const bool turn = d.openTurn != 0 || !d.waiting.empty() || !d.continuationPrompt.empty() || activity == Activity::Busy;
    const auto kids = childCounts_.find(id);
    const bool children = (kids != childCounts_.end() && kids->second > 0) ||
                          (children_.contains(id) && !children_.at(id).empty());
    readHeld();
    const bool holding = std::any_of(held_.begin(), held_.end(), [&](const HeldMail& h) { return h.session == id; });
    return turn || children || holding;
}

bool Hub::serveMerges() {
    if (!mergesResumed_) {
        mergesResumed_ = true;
        resumeMerges();
    }
    bool changed = false;
    std::vector<std::string> ais;
    for (const auto& [ai, m] : merges_) ais.push_back(ai);
    for (const auto& ai : ais) {
        changed = mergeStep(ai) || changed;
        if (failed()) break;
    }
    return changed;
}

bool Hub::mergeStep(const std::string& ai) {
    auto it = merges_.find(ai);
    if (it == merges_.end()) return false;
    MergeState& m = it->second;
    if (store_.find(m.made) == nullptr) {
        m.why = "the merged session was closed before the merge finished.";
        mergeFailed(ai, m, m.run.fail());
        return true;
    }
    bool changed = false;
    if (m.run.phase() == merge::Phase::Waiting) {
        // A session someone else archived or closed meanwhile counts as archived: its transcript stands as it is.
        for (const SessionId id : m.run.sources())
            if (!m.run.isArchived(id) && store_.find(id) == nullptr) m.run.gone(id);
        const merge::Effects effects = m.run.tick([this](SessionId id) { return mergeBusy(id); });
        for (const SessionId id : effects.archive) {
            if (store_.find(id) == nullptr) continue;
            // Nothing is killed: its background programs outlive its driver, carried to the merged session's ledger.
            if (responder_ != nullptr)
                for (auto& job : responder_->spareJobs(id)) m.carried.push_back(std::move(job));
            std::string refused;
            if (!closeSession(internal(ActionKind::Close, id, std::string(kArchiveClose)), &refused, std::string())) {
                m.why = "session " + merge::label(ai, id) + " could not be archived: " + refused;
                mergeFailed(ai, m, m.run.fail());
                return true;
            }
            logQuiet(id, ai, "archived by the merge into session " + std::to_string(m.made));
            changed = true;
        }
        if (effects.open && m.run.fresh()) {
            // /close all: every session is archived and the fresh one stands; what still runs goes on its ledger.
            for (const auto& job : m.carried) {
                std::string refused;
                LedgerAsk ask;
                ask.action = "declare";
                ask.what = job.what;
                ask.howToStop = job.howToStop;
                (void)ledgerAsk(m.made, ask, refused);
                if (!refused.empty()) logQuiet(m.made, ai, "close all: " + job.what + " was not declared: " + refused);
            }
            logQuiet(m.made, ai, "close all done: " + std::to_string(m.run.sources().size()) + " sessions archived");
            merges_.erase(ai);
            return true;
        }
        if (effects.summarize) {
            std::string refused;
            if (!mergeSummarize(ai, m, &refused)) {
                m.why = refused;
                mergeFailed(ai, m, m.run.fail());
                return true;
            }
            changed = true;
        }
        return changed;
    }
    if (m.run.phase() != merge::Phase::Compacting) return changed;
    // The one summary pass runs in its own session: it ends when its turn does, with the AI's text as the summary.
    const auto* t = store_.find(m.summary);
    if (t == nullptr) {
        m.why = "the summary pass's session was closed before it answered.";
        mergeFailed(ai, m, m.run.fail());
        return true;
    }
    const auto act = activity_.find(m.summary);
    const Activity activity = act == activity_.end() ? Activity::Idle : act->second.first;
    std::string cause;
    if (activity == Activity::Down) {
        const auto end = driverEnds_.find(m.summary);
        cause = "the summary pass could not run" +
            (end != driverEnds_.end() && !end->second.first.empty() ? ": " + end->second.first : std::string(".")) ;
    } else if (const auto c = credits_.find(m.summary); c != credits_.end() && c->second.out) {
        cause = "the summary pass's account is out of credits.";
    } else if (t->driver.modelLimitPending) {
        cause = "the summary pass met its model's usage limit.";
    }
    if (!cause.empty()) {
        m.why = cause;
        mergeFailed(ai, m, m.run.fail());
        return true;
    }
    if (t->driver.openTurn != 0 || !t->driver.waiting.empty() || activity == Activity::Busy) return changed;
    std::string summary;
    for (std::size_t i = m.summaryFrom; i < t->transcript.size(); ++i) {
        const auto& e = t->transcript[i];
        if (!e || e->kind != EntryKind::AI || !e->closed) continue;
        if (!summary.empty() && !e->continues) summary += "\n\n";
        summary += e->text;
    }
    while (!summary.empty() && (summary.back() == '\n' || summary.back() == ' ')) summary.pop_back();
    const merge::Effects effects = m.run.summarized(!summary.empty());
    if (effects.failed) {
        m.why = "the summary pass answered with no text.";
        mergeFailed(ai, m, effects);
        return true;
    }
    std::string refused;
    if (effects.open && !mergeOpen(ai, m, summary, &refused)) {
        // Done as far as the merge goes: the sessions stay archived; the merged session says what did not happen.
        logQuiet(m.made, ai, "merge: the merged session could not be opened: " + refused);
    }
    merges_.erase(ai);
    return true;
}

bool Hub::mergeSummarize(const std::string& ai, MergeState& m, std::string* why) {
    std::vector<merge::Stream> streams;
    for (const SessionId id : m.run.sources()) {
        std::optional<StoredSession> kept = store_.archivedSession(id);
        if (!kept) continue;    // closed for good by the person meanwhile: nothing of it to read
        streams.push_back({merge::label(ai, id), kept->transcript, kept->entryMs, kept->queue});
    }
    const auto* made = store_.find(m.made);
    if (made == nullptr) {
        if (why) *why = "the merged session was closed before the merge finished.";
        return false;
    }
    std::string policyWhy;
    const auto settings = policy::mergeSettings(application_, bundlePath_(), policyWhy);
    const std::string head = merge::summaryPrompt(ai, m.labels, std::string(), 1);
    const std::size_t budget = settings.inputBytes > head.size() + 1024 ? settings.inputBytes - head.size() : 1024;
    std::size_t left = 0;
    const std::string transcript = merge::within(merge::interleave(streams), budget, &left);
    const std::string prompt = merge::summaryPrompt(ai, m.labels, transcript, left);
    if (store_.size() >= limits_.sessions) {
        if (why) *why = "nexus keeps at most " + std::to_string(limits_.sessions) + " sessions open, and the summary pass "
                        "needs one.";
        return false;
    }
    // Its own session on the merged session's harness, account, model and effort: the AI's own model call, whatever
    // its harness, and never a part of the merged session's context. Archived once it answered, never deleted.
    SessionInfo info = made->info;
    info.name = merge::kSummaryName;
    info.clean = true;
    info.goal.clear();
    info.goalNextMs = 0;
    const SessionId summary = store_.nextId();
    std::string failed;
    if (!storeCommit(summary, {infoChange(info)}, std::string(), 0, &failed)) {
        if (why) *why = "the summary pass's session could not be made: " + failed;
        return false;
    }
    refresh(summary);
    if (responder_ != nullptr) responder_->made(summary);
    m.summary = summary;
    if (responder_ == nullptr) {
        if (why) *why = "this server runs no AI to write the summary.";
        return false;
    }
    auto changes = responder_->send(summary, prompt);
    const bool admitted = responder_->admitted();
    // The pass's prompt goes to the AI only, as Command-N's opening does: the transcript keeps no entry of it.
    const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
        return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == prompt;
    });
    if (person != changes.end()) changes.erase(person);
    const bool ok = changes.empty() || storeCommit(summary, changes, std::string(), 0, &failed);
    responder_->sent(summary, ok);
    refresh(summary);
    if (!ok || !admitted) {
        if (why) *why = "the summary pass was not sent" + (ok ? std::string(" (its AI has no driver it can start).")
                                                              : ": " + failed);
        return false;
    }
    const auto* t = store_.find(summary);
    m.summaryFrom = t ? t->transcript.size() : 0;
    logQuiet(summary, ai, "merge: the summary pass of " + std::to_string(prompt.size()) + " bytes was sent" +
             (left ? ", its " + std::to_string(left) + " oldest lines left out to fit" : std::string()));
    return true;
}

bool Hub::mergeOpen(const std::string& ai, MergeState& m, const std::string& summary, std::string* why) {
    // The summary's session is kept, archived (Command-L loads it).
    if (m.summary != 0 && store_.find(m.summary) != nullptr) {
        std::string refused;
        if (!closeSession(internal(ActionKind::Close, m.summary, std::string(kArchiveClose)), &refused, std::string()))
            logQuiet(m.summary, ai, "merge: the summary pass's session was not archived: " + refused);
    }
    // The background work carried over goes on the AI's ledger, each with how to stop it (docs/coming-back.md).
    std::vector<std::string> carried;
    for (const auto& job : m.carried) {
        std::string refused;
        LedgerAsk ask;
        ask.action = "declare";
        ask.what = job.what;
        ask.howToStop = job.howToStop;
        (void)ledgerAsk(m.made, ask, refused);
        if (!refused.empty()) logQuiet(m.made, ai, "merge: " + job.what + " was not declared: " + refused);
        carried.push_back(job.what + "; to stop it: " + job.howToStop);
    }
    const std::string opening = merge::opening(ai, m.made, m.labels, summary, carried);
    if (responder_ == nullptr) {
        if (why) *why = "no responder";
        return false;
    }
    auto changes = responder_->send(m.made, opening);
    const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
        return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == opening;
    });
    if (person != changes.end()) changes.erase(person);
    std::string failed;
    const bool ok = changes.empty() || storeCommit(m.made, changes, std::string(), 0, &failed);
    responder_->sent(m.made, ok);
    refresh(m.made);
    if (!ok) {
        if (why) *why = failed;
        return false;
    }
    logQuiet(m.made, ai, "merge done: opened with a summary of " + std::to_string(summary.size()) + " bytes");
    return true;
}

void Hub::mergeFailed(const std::string& ai, MergeState& m, const merge::Effects& effects) {
    // The summary's session, if any, is kept archived; the sessions the merge archived are loaded back.
    if (m.summary != 0 && store_.find(m.summary) != nullptr) {
        std::string refused;
        (void)closeSession(internal(ActionKind::Close, m.summary, std::string(kArchiveClose)), &refused, std::string());
    }
    std::vector<std::string> back, notBack;
    for (const SessionId id : effects.load) {
        if (store_.find(id) != nullptr) {
            back.push_back(merge::label(ai, id));
            continue;
        }
        std::string refused;
        if (loadSession(internal(ActionKind::Load, id), &refused, std::string())) back.push_back(merge::label(ai, id));
        else notBack.push_back(merge::label(ai, id));
    }
    std::string text = std::string(m.run.fresh() ? "/close all did not finish: " : "The merge did not finish: ") + m.why;
    if (!back.empty()) {
        text += " Its sessions are back:";
        for (std::size_t i = 0; i < back.size(); ++i) text += (i ? ", " : " ") + back[i];
        text += ".";
    }
    if (!notBack.empty()) {
        text += " These could not be opened again, and are archived (Command-L loads them):";
        for (std::size_t i = 0; i < notBack.size(); ++i) text += (i ? ", " : " ") + notBack[i];
        text += ".";
    }
    logQuiet(m.made, ai, "merge failed: " + text);
    if (store_.find(m.made) != nullptr) {
        std::string failed;
        if (storeCommit(m.made, {{notice(text, true, false), {}}}, std::string(), 0, &failed)) refresh(m.made);
    }
    merges_.erase(ai);
}

// A merge a server before this one left unfinished: an open session whose transcript ends with the "Merging" bubble and
// that never had a turn. Its sessions are the bubble's; those already archived stay so. A summary pass's session left
// open is archived (its pass is started again, once).
void Hub::resumeMerges() {
    for (const SessionId id : store_.ids()) {
        const auto* s = store_.find(id);
        if (s == nullptr || s->transcript.empty() || !s->transcript.back() || !merge::isBubble(*s->transcript.back()))
            continue;
        if (s->driver.nextTurn != 1 || s->driver.openTurn != 0 || !s->driver.waiting.empty()) continue;
        const std::string ai = s->info.aiName;
        if (merges_.contains(ai)) continue;
        std::vector<SessionId> sources;
        bool closeAll = false;
        std::vector<std::string> labels = merge::bubbleLabels(s->transcript.back()->text, &closeAll);
        for (const auto& l : labels)
            if (const SessionId source = merge::labelled(ai, l); source != 0 && source != id) sources.push_back(source);
        if (sources.empty()) continue;
        // A /close all that finished leaves its fresh session as it was made: taken up again only while one of its
        // sessions is still open.
        if (closeAll && std::none_of(sources.begin(), sources.end(), [&](SessionId x) { return store_.find(x); }))
            continue;
        for (const SessionId other : store_.ids()) {
            const auto* o = store_.find(other);
            if (o && other != id && o->info.aiName == ai && o->info.name == merge::kSummaryName) {
                std::string refused;
                (void)closeSession(internal(ActionKind::Close, other, std::string(kArchiveClose)), &refused, std::string());
            }
        }
        MergeState state{merge::Run(sources, closeAll), id, 0, 0, {}, {}, {}};
        state.labels = std::move(labels);
        state.run.restarted();
        for (const SessionId source : sources)
            if (store_.find(source) == nullptr) state.run.gone(source);
        logQuiet(id, ai, "merge taken up again after the server started");
        merges_.emplace(ai, std::move(state));
    }
}

} // namespace nexus::sync
