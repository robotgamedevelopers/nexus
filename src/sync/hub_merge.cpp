// /merge, the hub's part (docs/merge.md): it carries out what sync::merge::Run decides against the sessions the store
// holds. The pure part (the interleave, the trim, the choice of model and effort, the words, the state machine) is
// sync/merge.h; models/Merge.tla is the specification.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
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

// What a harness's model catalog (Responder::catalog) says, for the choice of model and effort: its default model,
// each alias's full id, each model's default effort and the efforts each takes. Empty for a catalog that says nothing.
merge::Catalog catalogOf(const std::string& catalog) {
    merge::Catalog out;
    if (catalog.empty()) return out;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, {catalog.data(), catalog.size()}, nullptr) || prJsonKind(d, 0) != PrJsonKind_Object)
        return out;
    const auto text = [&](PrJsonValueIndex v) {
        const auto t = prJsonString(d, v);
        return std::string(t.data, t.size);
    };
    const auto strings = [&](const char* name, std::map<std::string, std::string>& into) {
        const auto obj = prJsonMember(d, 0, {name, std::strlen(name)});
        if (obj == kPrJsonMissing || prJsonKind(d, obj) != PrJsonKind_Object) return;
        for (auto k = prJsonFirst(d, obj); k != kPrJsonMissing; k = prJsonAfter(d, obj, k)) {
            const auto key = prJsonString(d, k);
            const auto v = prJsonMember(d, obj, key);
            if (v != kPrJsonMissing && prJsonKind(d, v) == PrJsonKind_String) into[std::string(key.data, key.size)] = text(v);
        }
    };
    const auto def = prJsonMember(d, 0, {"default", 7});
    if (def != kPrJsonMissing && prJsonKind(d, def) == PrJsonKind_String) out.defaultModel = text(def);
    strings("resolved", out.resolved);
    strings("default_efforts", out.defaultEfforts);
    const auto models = prJsonMember(d, 0, {"models", 6});
    if (models != kPrJsonMissing && prJsonKind(d, models) == PrJsonKind_Object) {
        for (auto k = prJsonFirst(d, models); k != kPrJsonMissing; k = prJsonAfter(d, models, k)) {
            const auto key = prJsonString(d, k);
            const auto levels = prJsonMember(d, models, key);
            if (levels == kPrJsonMissing || prJsonKind(d, levels) != PrJsonKind_Array) continue;
            auto& list = out.efforts[std::string(key.data, key.size)];
            for (std::uint32_t i = 0; i < prJsonCount(d, levels); ++i)
                if (const auto el = prJsonElement(d, levels, i); prJsonKind(d, el) == PrJsonKind_String)
                    list.push_back(text(el));
        }
    }
    return out;
}

// A merge's record in the store (Hub::resumeMerges): "nexus:merge:<ai>:<made>:<m|c>:<id>,<id>,...", its counter the
// phase. The summary pass's session: "nexus:merge-pass:<ai>:<made>", its counter the session's id. A prompt held for the
// merged session: "nexus:merge-held:<made>:<n, 6 digits>:<the prompt in hex>", 1 while held, 2 once released.
constexpr char kMergePrefix[] = "nexus:merge:";
// The record's counter steps one at a time (a store client's counter only ever goes up by one): 1 waiting, 2 the pass
// started, 3 ended; an ended merge that failed also has "nexus:merge-failed:<ai>:<made>". kFailed asks for both.
constexpr std::uint64_t kWaiting = 1, kCompacting = 2, kDone = 3, kFailed = 4;

std::string mergeKey(const std::string& ai, SessionId made, bool closeAll, const std::vector<SessionId>& sources) {
    std::string out = kMergePrefix + ai + ":" + std::to_string(made) + ":" + (closeAll ? "c" : "m") + ":";
    for (std::size_t i = 0; i < sources.size(); ++i) out += (i ? "," : "") + std::to_string(sources[i]);
    return out;
}

struct ParsedKey {
    std::string ai;
    SessionId made = 0;
    bool closeAll = false;
    std::vector<SessionId> sources;
};

std::optional<ParsedKey> parseKey(std::string_view key) {
    const std::string_view prefix = kMergePrefix;
    if (!key.starts_with(prefix)) return std::nullopt;
    key.remove_prefix(prefix.size());
    std::vector<std::string_view> parts;
    for (std::size_t at = 0;;) {
        const auto colon = key.find(':', at);
        parts.push_back(key.substr(at, colon == std::string_view::npos ? std::string_view::npos : colon - at));
        if (colon == std::string_view::npos) break;
        at = colon + 1;
    }
    if (parts.size() != 4 || (parts[2] != "m" && parts[2] != "c")) return std::nullopt;
    ParsedKey out;
    out.ai = std::string(parts[0]);
    out.made = std::strtoull(std::string(parts[1]).c_str(), nullptr, 10);
    out.closeAll = parts[2] == "c";
    std::string_view list = parts[3];
    while (!list.empty()) {
        const auto comma = list.find(',');
        out.sources.push_back(std::strtoull(std::string(list.substr(0, comma)).c_str(), nullptr, 10));
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    if (out.made == 0) return std::nullopt;
    return out;
}

std::string passPrefix(const std::string& ai, SessionId made) {
    return "nexus:merge-pass:" + ai + ":" + std::to_string(made) + ":";
}
std::string failedKey(const std::string& ai, SessionId made) {
    return "nexus:merge-failed:" + ai + ":" + std::to_string(made);
}

std::string heldPrefix(SessionId made) { return "nexus:merge-held:" + std::to_string(made) + ":"; }

std::string hexOf(std::string_view text) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() * 2);
    for (unsigned char c : text) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::string unhex(std::string_view hex) {
    std::string out;
    const auto v = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out += static_cast<char>(v(hex[i]) << 4 | v(hex[i + 1]));
    return out;
}

} // namespace

bool Hub::mergeRecord(MergeState& m, std::uint64_t phase) {
    std::string failed;
    const std::uint64_t to = std::min(phase, kDone);
    for (std::uint64_t at = store_.applied(m.key); at < to; ++at)
        if (!storeCommit(0, {}, m.key, at + 1, &failed)) {
            logQuiet(m.made, std::string(), "merge: its record was not kept: " + failed);
            return false;
        }
    if (phase == kFailed) {
        const auto parsed = parseKey(m.key);
        const std::string key = failedKey(parsed ? parsed->ai : std::string(), m.made);
        if (!store_.applied(key) && !storeCommit(0, {}, key, 1, &failed)) {
            logQuiet(m.made, std::string(), "merge: its failure was not kept: " + failed);
            return false;
        }
    }
    return true;
}

bool Hub::startMerge(const Action& action, const StoredSession& session, std::string* why, const std::string& client,
                     bool closeAll) {
    const std::string ai = session.info.aiName;
    const std::string command = closeAll ? "/close all" : "/merge";
    // It never asks: one that cannot start says why in the session it was typed in, and changes nothing.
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
        ranking = merge::Ranking{r->second.models, r->second.efforts, r->second.variants, r->second.defaultModel,
                                 r->second.defaultEffort};
    std::vector<merge::Setting> found;
    std::vector<std::string> labels;
    for (const SessionId id : sources) {
        const auto* s = store_.find(id);
        labels.push_back(merge::label(ai, id));
        // The new session runs the AI's own harness: a session on another harness has no model it could start on.
        if (s->info.harness == info.harness) found.push_back({labels.back(), s->info.model, s->info.effort});
    }
    merge::Choice choice;
    if (closeAll) {
        // /close all: the AI's current model and effort, the tab's it was typed in (its own harness's), never the
        // highest across them.
        choice.ok = true;
        if (session.info.harness == info.harness) {
            choice.model = session.info.model;
            choice.effort = session.info.effort;
        }
    } else {
        choice = merge::highest(info.harness, ranking, found, catalogOf(responder_ ? responder_->catalog(info) : std::string()));
    }
    if (!choice.ok) return refuse(choice.why);
    // Room for the new session: the sessions still at work stay open until their work ends.
    std::size_t staying = 0;
    for (const SessionId id : sources) staying += mergeWait(id).empty() ? 0 : 1;
    if (store_.size() - (sources.size() - staying) + 1 > limits_.sessions)
        return refuse(command + " needs room for the new session while " + std::to_string(staying) + " of " + ai +
                      "'s sessions finish their work, and nexus keeps at most " + std::to_string(limits_.sessions) +
                      " sessions open. Archive another session, then " + command + " again.");
    // Never an empty model or effort over the AI's own: empty means every session ran the harness's default.
    if (!choice.model.empty()) info.model = choice.model;
    if (!choice.effort.empty()) info.effort = choice.effort;
    // /close all's session has the name a new session has (none: "new session"); a merged one is "merged".
    info.name = closeAll ? std::string() : std::string(merge::kMergedName);
    info.clean = true;
    const SessionId made = store_.nextId();
    MergeState state{merge::Run(sources, closeAll), made, 0, 0, {}, {}, {}, mergeKey(ai, made, closeAll, sources),
                     action.session, {}, {}};
    state.labels = std::move(labels);
    // Its record first: a server that stops anywhere after it takes the merge up again (resumeMerges).
    if (!mergeRecord(state, kWaiting)) return refuse(command + " could not start: the store did not take its record.");
    std::string failed;
    // The new session and its light blue bubble, in one step with the person's command.
    if (!storeCommit(made, {infoChange(info), {notice(merge::bubbleText(state.labels, closeAll), false, true), {}}},
                     client, action.num, &failed)) {
        mergeRecord(state, kFailed);
        if (why != nullptr) *why = "no new session made for " + ai + ": " + failed;
        return false;
    }
    refresh(made);
    if (responder_ != nullptr) responder_->made(made);
    logQuiet(made, ai, std::string(closeAll ? "close all" : "merge") + " of " + std::to_string(sources.size()) +
             " sessions started on " + info.harness + " (model " + (info.model.empty() ? "the harness's default" : info.model) +
             ", effort " + (info.effort.empty() ? "the harness's default" : info.effort) + ")");
    merges_.emplace(ai, std::move(state));
    mergeStep(ai);
    return true;
}

// Why a merge waits for session `id` ("": it does not). Busy tabs never block it, and nexus waits for each tab's live
// work to end (Glenn, 2026-12-08): a turn open or about to begin, its child agents, its background work while no turn
// runs (Working), prompts queued in it, or messages held for it, which go into it once it can take them and an
// archived session could not. A session down, out of credits, or held at a model limit is merged as it stands.
std::string Hub::mergeWait(SessionId id) {
    const auto* s = store_.find(id);
    if (s == nullptr) return {};
    const auto act = activity_.find(id);
    const Activity activity = act == activity_.end() ? Activity::Idle : act->second.first;
    if (activity == Activity::Down) return {};
    if (const auto c = credits_.find(id); c != credits_.end() && c->second.out) return {};
    if (s->driver.modelLimitPending) return {};
    const auto& d = s->driver;
    if (d.openTurn != 0 || !d.waiting.empty() || !d.continuationPrompt.empty() || activity == Activity::Busy)
        return "its turn is running";
    const auto kids = childCounts_.find(id);
    if ((kids != childCounts_.end() && kids->second > 0) || (children_.contains(id) && !children_.at(id).empty()))
        return "its child agents are running";
    if (!s->queue.empty()) return "prompts are queued in it";
    readHeld();
    if (std::any_of(held_.begin(), held_.end(), [&](const HeldMail& h) { return h.session == id; }))
        return "messages are held for it until " + s->info.aiName + " can take them";
    if (activity == Activity::Working || waiting_.contains(id)) return "its background work is running";
    return {};
}

bool Hub::mergeHolds(SessionId id) const {
    for (const auto& [ai, m] : merges_)
        if (m.made == id && !m.run.fresh() && m.run.phase() != merge::Phase::Done && m.run.phase() != merge::Phase::Failed)
            return true;
    return false;
}

bool Hub::mergePass(SessionId id) const {
    for (const auto& [ai, m] : merges_)
        if (m.summary == id && id != 0) return true;
    return false;
}

std::string Hub::mergePhase(const std::string& ai) const {
    if (const auto it = merges_.find(ai); it != merges_.end()) return merge::phaseName(it->second.run.phase());
    SessionId newest = 0;
    std::uint64_t phase = 0;
    for (const auto& [key, count] : store_.appliedFrom(kMergePrefix + ai + ":")) {
        const auto parsed = parseKey(key);
        if (parsed && parsed->ai == ai && parsed->made > newest) {
            newest = parsed->made;
            phase = count;
        }
    }
    if (phase == kDone) return store_.applied(failedKey(ai, newest)) ? "failed" : "done";
    if (phase == kCompacting) return "compacting";
    if (phase == kWaiting) return "waiting";
    return "none";
}

// A prompt to the merged session before its opening went out waits (the AI would start a turn with no context): shown
// as the person's entry, kept in the store, and sent once the opening has gone, in order (mergeRelease).
bool Hub::mergeHold(const Action& action, const std::string& text, std::string* why, const std::string& client) {
    const SessionId made = action.session;
    const auto held = store_.appliedFrom(heldPrefix(made));
    char n[16];
    std::snprintf(n, sizeof n, "%06zu", held.size() + 1);
    std::string failed;
    if (!storeCommit(0, {}, heldPrefix(made) + n + ":" + hexOf(text), 1, &failed) ||
            !storeCommit(made, {{std::make_shared<const SessionEntry>(SessionEntry{EntryKind::Person, text, true}), {}}},
                         client, action.num, &failed)) {
        if (why) *why = "session " + std::to_string(made) + ": the prompt was not kept: " + failed;
        return false;
    }
    refresh(made);
    return true;
}

bool Hub::mergeRelease(SessionId made) {
    if (responder_ == nullptr) return false;
    bool any = false;
    for (const auto& [key, count] : store_.appliedFrom(heldPrefix(made))) {     // in name order: by number
        if (count != 1) continue;
        const std::string rest = key.substr(heldPrefix(made).size());
        const std::string prompt = unhex(rest.substr(rest.find(':') + 1));
        std::string failed;
        if (!storeCommit(0, {}, key, 2, &failed)) return any;
        auto changes = responder_->queue(made, prompt);
        // Its entry stands already, where the person sent it.
        const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
            return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == prompt;
        });
        if (person != changes.end()) changes.erase(person);
        const bool ok = changes.empty() || storeCommit(made, changes, std::string(), 0, &failed);
        responder_->sent(made, ok);
        any = true;
    }
    if (any) refresh(made);
    return any;
}

bool Hub::serveMerges() {
    if (!mergesResumed_) resumeMerges();
    bool changed = false;
    std::vector<std::string> ais;
    for (const auto& [ai, m] : merges_) ais.push_back(ai);
    for (const auto& ai : ais) {
        changed = mergeStep(ai) || changed;
        if (failed()) break;
    }
    return changed;
}

// Archive source `id`: its background programs spared and put on the AI's ledger now, so a failure or a restart
// later never orphans them; spared only once the archive itself is committed (else the driver ends them as ever).
bool Hub::mergeArchive(const std::string& ai, MergeState& m, SessionId id, std::string* why) {
    std::vector<Responder::SparedJob> jobs;
    if (responder_ != nullptr) jobs = responder_->spareJobs(id);
    if (!closeSession(internal(ActionKind::Close, id, std::string(kArchiveClose)), why, std::string())) {
        if (responder_ != nullptr) responder_->unspare(id);
        return false;
    }
    for (const auto& job : jobs) {
        std::string refused;
        LedgerAsk ask;
        ask.action = "declare";
        ask.what = job.what;
        ask.howToStop = job.howToStop;
        (void)ledgerAsk(m.made, ask, refused);
        if (!refused.empty()) logQuiet(m.made, ai, "merge: " + job.what + " was not declared: " + refused);
        m.carried.push_back(job.what + "; to stop it: " + job.howToStop);
    }
    logQuiet(id, ai, "archived by the merge into session " + std::to_string(m.made));
    return true;
}

bool Hub::mergeStep(const std::string& ai) {
    auto it = merges_.find(ai);
    if (it == merges_.end()) return false;
    MergeState& m = it->second;
    // A session someone else archived or closed meanwhile counts as archived: its transcript stands as it is, and a
    // failure brings it back with the rest (found before anything else, so a failure now knows it too).
    if (m.run.phase() == merge::Phase::Waiting)
        for (const SessionId id : m.run.sources())
            if (!m.run.isArchived(id) && store_.find(id) == nullptr) m.run.gone(id);
    if (store_.find(m.made) == nullptr) {
        m.why = "its new session was closed before it finished.";
        mergeFailed(ai, m, m.run.fail());
        return true;
    }
    bool changed = false;
    if (m.run.phase() == merge::Phase::Waiting) {
        std::map<SessionId, std::string> waits;
        const merge::Effects effects = m.run.tick([&](SessionId id) {
            std::string w = mergeWait(id);
            if (!w.empty()) waits[id] = std::move(w);
            return waits.contains(id);
        });
        for (const SessionId id : effects.archive) {
            if (store_.find(id) == nullptr) continue;
            std::string refused;
            if (!mergeArchive(ai, m, id, &refused)) {
                m.why = "session " + merge::label(ai, id) + " could not be archived: " + refused;
                mergeFailed(ai, m, m.run.fail());
                return true;
            }
            changed = true;
        }
        // What it waits for, said in the new session whenever that changes (never a timer: a long wait is no failure).
        std::string said;
        for (const auto& [id, w] : waits) said += (said.empty() ? "" : "; ") + merge::label(ai, id) + ": " + w;
        if (!said.empty()) said = std::string(m.run.fresh() ? "/close all" : "The merge") + " waits for " + said + ".";
        if (said != m.waitSaid) {
            m.waitSaid = said;
            std::string failed;
            if (!said.empty() && storeCommit(m.made, {{notice(said, false, false), {}}}, std::string(), 0, &failed)) {
                refresh(m.made);
                changed = true;
            }
        }
        if (effects.open && m.run.fresh()) {
            // /close all: every session is archived and the fresh one stands, its background work on the ledger.
            mergeRecord(m, kDone);
            logQuiet(m.made, ai, "close all done: " + std::to_string(m.run.sources().size()) + " sessions archived");
            merges_.erase(ai);
            return true;
        }
        if (effects.summarize) {
            mergeRecord(m, kCompacting);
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
            (end != driverEnds_.end() && !end->second.first.empty() ? ": " + end->second.first : std::string("."));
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
    if (summary.empty()) {
        m.why = "the summary pass answered with no text.";
        mergeFailed(ai, m, m.run.summarized(false));
        return true;
    }
    std::string refused;
    if (!mergeOpen(ai, m, summary, &refused)) {
        m.why = "the new session could not be opened: " + refused;
        mergeFailed(ai, m, m.run.fail());
        return true;
    }
    (void)m.run.summarized(true);
    mergeRecord(m, kDone);
    mergeRelease(m.made);
    merges_.erase(ai);
    return true;
}

bool Hub::mergeSummarize(const std::string& ai, MergeState& m, std::string* why) {
    std::vector<merge::Stream> streams;
    m.leftOut.clear();
    for (const SessionId id : m.run.sources()) {
        std::optional<StoredSession> kept = store_.archivedSession(id);
        if (!kept) {
            // Loaded back (Command-L) or closed for good meanwhile: not in the summary, and the opening says so.
            m.leftOut.push_back(merge::label(ai, id));
            continue;
        }
        streams.push_back({merge::label(ai, id), kept->transcript, kept->entryMs, kept->queue});
    }
    const auto* made = store_.find(m.made);
    if (made == nullptr) {
        if (why) *why = "its new session was closed before it finished.";
        return false;
    }
    std::string policyWhy;
    const auto settings = policy::mergeSettings(application_, bundlePath_(), policyWhy);
    const auto lines = merge::interleave(streams);
    // The prompt is one line to the driver, at most kDriverLine bytes once escaped: the budget shrinks until it fits.
    std::size_t budget = settings.inputBytes, left = 0;
    std::string prompt;
    for (int tries = 0; tries < 16; ++tries) {
        const std::string head = merge::summaryPrompt(ai, m.labels, std::string(), lines.size());
        const std::size_t room = budget > head.size() ? budget - head.size() : 0;
        prompt = merge::summaryPrompt(ai, m.labels, merge::within(lines, room, &left), left);
        const std::size_t escaped = merge::escapedSize(prompt);
        if (escaped <= merge::kPromptLine) break;
        budget = static_cast<std::size_t>(static_cast<double>(budget) * merge::kPromptLine / escaped * 0.9);
    }
    if (merge::escapedSize(prompt) > merge::kPromptLine) {
        if (why) *why = "its summary pass's prompt could not be made to fit one driver line.";
        return false;
    }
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
    if (!storeCommit(0, {}, passPrefix(ai, m.made) + std::to_string(summary), 1, &failed) ||
            !storeCommit(summary, {infoChange(info)}, std::string(), 0, &failed)) {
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
    std::string text = merge::opening(ai, m.made, m.labels, summary, m.carried);
    if (!m.leftOut.empty()) {
        text += "\n\n[nexus: these sessions were opened again while the merge ran, and are not in this summary:";
        for (std::size_t i = 0; i < m.leftOut.size(); ++i) text += (i ? ", " : " ") + m.leftOut[i];
        text += ".]";
    }
    if (responder_ == nullptr) {
        if (why) *why = "no AI runs on this server.";
        return false;
    }
    auto changes = responder_->send(m.made, text);
    const bool admitted = responder_->admitted();
    const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
        return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == text;
    });
    if (person != changes.end()) changes.erase(person);
    std::string failed;
    const bool ok = changes.empty() || storeCommit(m.made, changes, std::string(), 0, &failed);
    responder_->sent(m.made, ok);
    refresh(m.made);
    if (!ok || !admitted) {
        if (why) *why = ok ? "its AI has no driver it can start." : failed;
        return false;
    }
    logQuiet(m.made, ai, "merge done: opened with a summary of " + std::to_string(summary.size()) + " bytes");
    return true;
}

void Hub::mergeFailed(const std::string& ai, MergeState& m, const merge::Effects& effects) {
    // The summary's session, if any, is kept archived.
    if (m.summary != 0 && store_.find(m.summary) != nullptr) {
        std::string refused;
        (void)closeSession(internal(ActionKind::Close, m.summary, std::string(kArchiveClose)), &refused, std::string());
    }
    // Room for every session to come back: the new session goes first when the limit would refuse one of them, and
    // the failure is then said in a session that came back.
    std::size_t toLoad = 0;
    for (const SessionId id : effects.load) toLoad += store_.find(id) == nullptr ? 1 : 0;
    bool madeOpen = store_.find(m.made) != nullptr;
    if (madeOpen && store_.size() + toLoad > limits_.sessions) {
        std::string refused;
        madeOpen = !closeSession(internal(ActionKind::Close, m.made, std::string(kArchiveClose)), &refused, std::string());
    }
    std::vector<std::string> back, notBack;
    SessionId firstBack = 0;
    for (const SessionId id : effects.load) {
        if (store_.find(id) != nullptr) {
            back.push_back(merge::label(ai, id));
            continue;
        }
        std::string refused;
        if (loadSession(internal(ActionKind::Load, id), &refused, std::string())) {
            back.push_back(merge::label(ai, id));
            if (firstBack == 0 || id == m.typedIn) firstBack = id;
        } else {
            notBack.push_back(merge::label(ai, id));
        }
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
    const SessionId tell = madeOpen ? m.made : firstBack;
    if (tell != 0 && store_.find(tell) != nullptr) {
        std::string failed;
        if (storeCommit(tell, {{notice(text, true, false), {}}}, std::string(), 0, &failed)) refresh(tell);
    }
    mergeRecord(m, kFailed);
    // What was held for the new session goes now, where it stands (its opening never came).
    if (madeOpen) mergeRelease(m.made);
    merges_.erase(ai);
}

// Every merge the store holds not done or failed, taken up again: called when the server starts (serverStarted) and
// at the first serveMerges. Its sessions already archived stay archived; a summary pass's session left open is archived
// and the pass starts again, once. One whose new session is gone fails, and its sessions come back.
void Hub::resumeMerges() {
    mergesResumed_ = true;
    for (const auto& [key, phase] : store_.appliedFrom(kMergePrefix)) {
        if (phase != kWaiting && phase != kCompacting) continue;
        const auto parsed = parseKey(key);
        if (!parsed || merges_.contains(parsed->ai)) continue;
        MergeState state{merge::Run(parsed->sources, parsed->closeAll), parsed->made, 0, 0, {}, {}, {}, key, 0, {}, {}};
        for (const SessionId id : parsed->sources) state.labels.push_back(merge::label(parsed->ai, id));
        state.run.restarted();
        for (const SessionId id : parsed->sources)
            if (store_.find(id) == nullptr) state.run.gone(id);
        const std::string passes = passPrefix(parsed->ai, parsed->made);
        for (const auto& [passKey, n] : store_.appliedFrom(passes)) {
            const SessionId pass = std::strtoull(passKey.substr(passes.size()).c_str(), nullptr, 10);
            if (pass != 0 && store_.find(pass) != nullptr) {
                std::string refused;
                (void)closeSession(internal(ActionKind::Close, pass, std::string(kArchiveClose)), &refused, std::string());
            }
        }
        logQuiet(parsed->made, parsed->ai, "merge taken up again after the server started");
        merges_.emplace(parsed->ai, std::move(state));
    }
}

} // namespace nexus::sync
