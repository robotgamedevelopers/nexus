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
// A merge done while its new session was archived: its opening waits for the session to be loaded back (1), and
// went (2).
std::string pendingKey(const std::string& ai, SessionId made) {
    return "nexus:merge-pending:" + ai + ":" + std::to_string(made);
}
// A merge /clear turned into /close all.
std::string freshKey(const std::string& ai, SessionId made) {
    return "nexus:merge-fresh:" + ai + ":" + std::to_string(made);
}
// The opening of a merge done while its new session was archived, its summary's place marked (kSummaryMark).
std::string notesPrefix(const std::string& ai, SessionId made) {
    return "nexus:merge-opening:" + ai + ":" + std::to_string(made) + ":";
}
constexpr char kSummaryMark[] = "\x01summary\x01";

std::string hexOf(std::string_view text) {
    static const char* digits = "0123456789abcdef";
    std::string out;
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

std::string failedKey(const std::string& ai, SessionId made) {
    return "nexus:merge-failed:" + ai + ":" + std::to_string(made);
}

std::string heldPrefix(SessionId made) { return "nexus:merge-held:" + std::to_string(made) + ":"; }

// A stop the merge made, kept in the stop's own step so a restart forgets neither the work it stopped nor what it
// dropped: "nexus:merge-stop:<made>:<n, 6 digits>:<id>:<prompts>", the prompts the stop dropped from the queue (none
// for /close all's, which keeps it) each in hex, joined by '.'. Its counter is one plus those a failure gave back,
// and one past its prompts once the merge ended (mergeStopsEnded); a failed merge's record stays while it is owed.
std::string stopPrefix(SessionId made) { return "nexus:merge-stop:" + std::to_string(made) + ":"; }

std::string stopKey(SessionId made, std::size_t n, SessionId id, const std::vector<std::string>& dropped) {
    char seq[16];
    std::snprintf(seq, sizeof seq, "%06zu", n);
    std::string out = stopPrefix(made) + seq + ":" + std::to_string(id) + ":";
    for (std::size_t i = 0; i < dropped.size(); ++i) out += (i ? "." : "") + hexOf(dropped[i]);
    return out;
}

std::pair<SessionId, std::vector<std::string>> stopOf(std::string_view key, SessionId made) {
    key.remove_prefix(stopPrefix(made).size());
    key.remove_prefix(key.find(':') + 1);
    const auto colon = key.find(':');
    std::pair<SessionId, std::vector<std::string>> out;
    out.first = std::strtoull(std::string(key.substr(0, colon)).c_str(), nullptr, 10);
    for (std::string_view list = key.substr(colon + 1); !list.empty();) {
        const auto dot = list.find('.');
        out.second.push_back(unhex(list.substr(0, dot)));
        if (dot == std::string_view::npos) break;
        list.remove_prefix(dot + 1);
    }
    return out;
}
// A source the merge itself archived (so one found open again after a restart was loaded back).
std::string archKey(SessionId made, SessionId id) {
    return "nexus:merge-arch:" + std::to_string(made) + ":" + std::to_string(id);
}

} // namespace

// What a harness's model catalog (Responder::catalog) says, for the choice of model and effort: its default model,
// each alias's full id, each model's default effort and the efforts each takes. Empty for a catalog that says nothing.
merge::Catalog merge::catalogOf(const std::string& catalog) {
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
    // Every model it lists. No "default": the harness picks its own (Claude Code with no --model may pick any of them),
    // which is not known, and never taken to be the first of the order.
    const auto order = prJsonMember(d, 0, {"order", 5});
    if (order != kPrJsonMissing && prJsonKind(d, order) == PrJsonKind_Array)
        for (std::uint32_t i = 0; i < prJsonCount(d, order); ++i)
            if (const auto el = prJsonElement(d, order, i); prJsonKind(d, el) == PrJsonKind_String)
                out.order.push_back(text(el));
    strings("resolved", out.resolved);
    strings("values", out.values);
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

merge::SettingWords Hub::settingShown(const SessionInfo& info) const {
    return merge::settingWords(merge::catalogOf(responder_ ? responder_->catalog(info) : std::string()), info.model,
                               info.effort);
}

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
    if (phase >= kDone) mergeStopsEnded(m.made, phase == kFailed);
    return true;
}

void Hub::mergeStopsEnded(SessionId made, bool failedMerge) {
    for (const auto& [key, count] : store_.appliedFrom(stopPrefix(made))) {
        std::string failed;
        const std::uint64_t prompts = stopOf(key, made).second.size();
        if (failedMerge && count <= prompts) continue;
        for (std::uint64_t at = count; at < prompts + 2; ++at)
            if (!storeCommit(0, {}, key, at + 1, &failed)) break;
    }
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
        choice = merge::highest(info.harness, ranking, found, merge::catalogOf(responder_ ? responder_->catalog(info) : std::string()));
    }
    if (!choice.ok) return refuse(choice.why);
    if (!choice.note.empty()) logQuiet(action.session, ai, "merge: " + choice.note);
    // Room for the new session: a session whose held messages wait for it stays open until they can move.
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
    MergeState state{merge::Run(sources, closeAll), made, 0, 0, {}, {}, mergeKey(ai, made, closeAll, sources),
                     action.session, {}, {}, {}, false, {}, {}};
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
    // /close all's session is a fresh start: what was declared before it holds it blue no more (conversationStart).
    if (closeAll) markFresh(made);
    refresh(made);
    if (responder_ != nullptr) responder_->made(made);
    logQuiet(made, ai, std::string(closeAll ? "close all" : "merge") + " of " + std::to_string(sources.size()) +
             " sessions started on " + info.harness + " (model " + (info.model.empty() ? "the harness's default" : info.model) +
             ", effort " + (info.effort.empty() ? "the harness's default" : info.effort) + ")");
    merges_.emplace(ai, std::move(state));
    mergeStep(ai);
    return true;
}

// Whether session `id` is at work, so /merge and /close all stop it before they archive it, never waiting for it
// (Glenn, 2026-12-09: "you have to first actualyl stop the sessions and anything they're running... you can' tjust
// wait"; 2026-12-10: "Yes it should stop."; of /close all: "Make /close all do the same thing as /close. Close is a
// disruptive option."): a turn open or about to begin, or a continuation to resume (down or out of
// credits too), its child agents, its background work while no turn runs (Working), or prompts queued in it. A session
// down, out of credits or held at a model limit with nothing to resume is merged as it stands.
bool Hub::mergeBusy(SessionId id) const {
    const auto* s = store_.find(id);
    if (s == nullptr) return false;
    const auto act = activity_.find(id);
    const Activity activity = act == activity_.end() ? Activity::Idle : act->second.first;
    const auto& d = s->driver;
    if (!d.continuationPrompt.empty() || d.openTurn != 0 || !d.waiting.empty()) return true;
    if (activity == Activity::Down || (credits_.contains(id) && credits_.at(id).out) || d.modelLimitPending) return false;
    const auto kids = childCounts_.find(id);
    return activity == Activity::Busy || (kids != childCounts_.end() && kids->second > 0) ||
           (children_.contains(id) && !children_.at(id).empty()) || !s->queue.empty() || activity == Activity::Working ||
           waiting_.contains(id) || running_.contains(id);
}

// Why a merge waits for session `id` ("": it does not). Never for its work, which it stops (mergeBusy): only while the
// new session is archived and messages held for this one must move to it.
std::string Hub::mergeWait(SessionId id) {
    if (store_.find(id) == nullptr) return {};
    // Messages held for it move to the new session when it is archived, and an archived new session takes none: they
    // wait for it to be loaded back (Command-L), and so does this session.
    readHeld();
    if (const auto it = std::find_if(merges_.begin(), merges_.end(), [&](const auto& kv) {
            const auto& src = kv.second.run.sources();
            return std::find(src.begin(), src.end(), id) != src.end();
        });
        it != merges_.end() && store_.find(it->second.made) == nullptr &&
        std::any_of(held_.begin(), held_.end(), [&](const HeldMail& h) { return h.session == id; }))
        return "messages held for it move to the new session once that is loaded back (Command-L)";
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
    // In memory, unless this hub stopped mid-step (the walk's crash): then the store's word, as a restart would read it.
    if (const auto it = merges_.find(ai); it != merges_.end() && !crashed_) return merge::phaseName(it->second.run.phase());
    SessionId newest = 0;
    std::uint64_t phase = 0;
    for (const auto& [key, count] : store_.appliedFrom(kMergePrefix + ai + ":")) {
        const auto parsed = parseKey(key);
        if (parsed && parsed->ai == ai && parsed->made > newest) {
            newest = parsed->made;
            phase = count;
        }
    }
    if (newest != 0 && store_.applied(failedKey(ai, newest))) return "failed";     // a failure begun counts as one
    if (phase == kDone) return "done";
    if (phase == kCompacting) return "compacting";
    if (phase == kWaiting) return "waiting";
    return "none";
}

// A prompt to the merged session before its opening went out waits (the AI would start a turn with no context): shown
// as the person's entry where it was sent, and sent once the opening has gone, in order (mergeRelease). What waits is
// kept by the entry's place in the transcript ("nexus:merge-held:<made>:<n>:<index>"), never its text: the key is
// written first, so a crash before the entry leaves a key that names no prompt, which the release passes over.
bool Hub::mergeHold(const Action& action, const std::string& text, std::string* why, const std::string& client) {
    const SessionId made = action.session;
    const auto* s = store_.find(made);
    const auto held = store_.appliedFrom(heldPrefix(made));
    char n[16];
    std::snprintf(n, sizeof n, "%06zu", held.size() + 1);
    std::string failed;
    if (!storeCommit(0, {}, heldPrefix(made) + n + ":" + std::to_string(s->transcript.size()), 1, &failed) ||
            !storeCommit(made, {{std::make_shared<const SessionEntry>(SessionEntry{EntryKind::Person, text, true}), {}}},
                         client, action.num, &failed)) {
        if (why) *why = "session " + std::to_string(made) + ": the prompt was not kept: " + failed;
        return false;
    }
    refresh(made);
    return true;
}

namespace {
// The prompt a held key names in `session` (its person's entry at that place), or none.
std::optional<std::string> heldPrompt(const StoredSession& session, const std::string& key, const std::string& prefix) {
    const std::string rest = key.substr(prefix.size());
    const auto colon = rest.find(':');
    if (colon == std::string::npos) return std::nullopt;
    const std::size_t index = std::strtoull(rest.substr(colon + 1).c_str(), nullptr, 10);
    if (index >= session.transcript.size() || !session.transcript[index] ||
            session.transcript[index]->kind != EntryKind::Person)
        return std::nullopt;
    return session.transcript[index]->text;
}
} // namespace

// Each prompt held for the merged session goes now, in order. The mark that it went rides in the same step as its
// queueing, so a crash never sends one twice nor loses one: a restart releases what is still unmarked (resumeMerges).
bool Hub::mergeRelease(SessionId made) {
    if (responder_ == nullptr) return false;
    bool any = false;
    const std::string prefix = heldPrefix(made);
    for (const auto& [key, count] : store_.appliedFrom(prefix)) {     // in name order: by number
        if (count != 1) continue;
        const auto* s = store_.find(made);
        if (s == nullptr) return any;
        const auto prompt = heldPrompt(*s, key, prefix);
        std::string failed;
        if (!prompt) {
            (void)storeCommit(0, {}, key, 2, &failed);
            continue;
        }
        auto changes = responder_->queue(made, *prompt);
        // Its entry stands already, where the person sent it.
        const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
            return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == *prompt;
        });
        if (person != changes.end()) changes.erase(person);
        const bool ok = storeCommit(changes.empty() ? 0 : made, changes, key, 2, &failed);
        responder_->sent(made, ok);
        if (!ok) return any;
        any = true;
    }
    if (any) refresh(made);
    return any;
}

// The prompts still held for a merged session that will never open (it was archived): marked, and given back in words.
std::vector<std::string> Hub::mergeUnsent(SessionId made) {
    std::vector<std::string> out;
    const std::string prefix = heldPrefix(made);
    const std::optional<StoredSession> kept = store_.find(made) ? std::optional<StoredSession>(*store_.find(made))
                                                                : store_.archivedSession(made);
    for (const auto& [key, count] : store_.appliedFrom(prefix)) {
        if (count != 1) continue;
        if (const auto prompt = kept ? heldPrompt(*kept, key, prefix) : std::nullopt) out.push_back(*prompt);
        std::string failed;
        (void)storeCommit(0, {}, key, 2, &failed);
    }
    return out;
}

void Hub::mergeNoteClosed(SessionId id) {
    for (auto& [ai, m] : merges_) {
        const auto& sources = m.run.sources();
        // Waiting, or Compacting already: Run::tick moves on before the hub carries out the archives it decided.
        if ((m.run.phase() != merge::Phase::Waiting && m.run.phase() != merge::Phase::Compacting &&
             m.run.phase() != merge::Phase::Done) ||
                std::find(sources.begin(), sources.end(), id) == sources.end())
            continue;
        std::string failed;
        if (!store_.applied(archKey(m.made, id))) (void)storeCommit(0, {}, archKey(m.made, id), 1, &failed);
        m.run.gone(id);
    }
}

void Hub::mergeNoteLoaded(SessionId id) {
    for (auto& [ai, m] : merges_) {
        if (!m.run.isArchived(id)) continue;
        // Loaded back while the summary is being written: its work until now is in it, what it does next is not.
        if (m.run.phase() == merge::Phase::Compacting) m.lateBack.push_back(merge::label(ai, id));
        m.run.loadedBack(id);
    }
    // What is held for a session loaded back (messages a merge moved, or gave back, to it) is read again.
    held_.clear();
    heldRead_ = false;
    mergeOpenWaiting(id);
}

bool Hub::serveMerges() {
    if (crashed_) return false;
    if (!mergesResumed_) resumeMerges();
    bool changed = false;
    std::vector<std::string> ais;
    for (const auto& [ai, m] : merges_) ais.push_back(ai);
    for (const auto& ai : ais) {
        changed = mergeStep(ai) || changed;
        if (failed() || crashed_) break;
    }
    return changed;
}

// Stop source `id`'s work when it is at work (mergeBusy); `always`: even a turn stopped before (the archive follows).
// /merge stops it with the blank slate's stop (blankSession): its turn, child agents and background work ended, its
// queue dropped, since its sources are merged; what it dropped is kept, and a failed merge gives it back (mergeFailed).
// /close all stops it as a single /close archive does (sync::closeActions: the plain stop, Command-Escape's), its
// queue kept (Glenn, 2026-12-10: "Make /close all do the same thing as /close."). Neither stops the AI itself: the new
// session remains. A source whose archive waits for its held messages is stopped all the same: only the archive waits
// (Glenn: "when the user says do it, we do it"); once per turn, so a stop already sent is not sent on every pass.
void Hub::mergeStop(const std::string& ai, MergeState& m, SessionId id, bool always) {
    const auto* s = store_.find(id);
    if (s == nullptr || !mergeBusy(id)) {
        m.stopping.erase(id);
        return;
    }
    if (const auto it = m.stopping.find(id); !always && it != m.stopping.end() && it->second == s->driver.nextTurn) return;
    m.stopping[id] = s->driver.nextTurn;
    m.stopped.insert(id);
    // Its record rides in the stop's own step: a stop whose step failed dropped nothing, and kept nothing.
    const std::string record = stopKey(m.made, store_.appliedFrom(stopPrefix(m.made)).size() + 1, id,
                                       m.run.fresh() ? std::vector<std::string>() : s->queue);
    if (!m.run.fresh()) {
        (void)blankSession(id, ai, record);
    } else if (responder_ != nullptr) {
        std::string failed;
        const auto changes = responder_->stop(id);
        const bool ok = storeCommit(changes.empty() ? 0 : id, changes, record, 1, &failed);
        responder_->sent(id, ok);
        if (!ok) logQuiet(id, ai, "close all: the stop was not stored: " + failed);
        refresh(id);
    }
    logQuiet(id, ai, "merge: its work stopped, for the merge into session " + std::to_string(m.made));
}

// Archive source `id`, its work stopped first (mergeStop, after its held messages moved, so no restart comes between
// the stop and the archive); the archive then ends its driver, and with it every program it started, as any archive
// does. File jobs (nexus's own, not the driver's) run to their end, as with a single /close.
bool Hub::mergeArchive(const std::string& ai, MergeState& m, SessionId id, std::string* why) {
    // Messages held for it move to the new session, where they go once it can take them (after its opening): first
    // the copy there (its entry and its held receipt, one step), then the mark that it moved, so a crash between leaves
    // it held in both places at most, and the move done again finds the copy made.
    readHeld();
    std::vector<HeldMail> moving;
    for (const auto& h : held_)
        if (h.session == id) moving.push_back(h);
    for (const auto& h : moving) {
        const auto* s = store_.find(id);
        std::string display;
        for (const auto& [index, prompt] : s->busPrompts)
            if (prompt == h.prompt && index < s->transcript.size()) display = s->transcript[index]->text;
        std::string failed;
        if (!store_.applied(heldKey(m.made, h.id)) &&
                !storeCommit(m.made, {SessionChange{std::make_shared<const SessionEntry>(
                    SessionEntry{EntryKind::Bus, display, true}), h.prompt}}, heldKey(m.made, h.id), 1, &failed)) {
            if (why) *why = "a message held for it could not move to the new session: " + failed;
            return false;
        }
        if (crashAfterCopy_) {      // the walk's crash between the two steps (testCrashAfterMailCopy)
            crashed_ = true;
            return false;
        }
        const std::string moved = merge::movedKey(id, h.id);
        if (store_.applied(moved) % 2 == 0 && !storeCommit(0, {}, moved, store_.applied(moved) + 1, &failed)) {
            if (why) *why = "a message held for it could not move to the new session: " + failed;
            return false;
        }
        std::erase_if(held_, [&](const HeldMail& x) { return x.session == id && x.id == h.id; });
        held_.push_back(HeldMail{m.made, h.id, h.prompt});
        refresh(m.made);
    }
    mergeStop(ai, m, id, true);
    // Which sessions the merge archived is kept once the archive is committed (mergeNoteClosed): one found open again
    // after a restart was loaded back.
    if (!closeSession(internal(ActionKind::Close, id, std::string(kArchiveClose)), why, std::string())) return false;
    logQuiet(id, ai, "archived by the merge into session " + std::to_string(m.made));
    return true;
}

bool Hub::mergeStep(const std::string& ai) {
    auto it = merges_.find(ai);
    if (it == merges_.end()) return false;
    MergeState& m = it->second;
    // A session someone else archived or closed meanwhile counts as archived: its transcript stands as it is, and a
    // failure brings it back with the rest (found before anything else, so a failure now knows it too).
    // One the merge archived that is open again was loaded back (Command-L): out of the merge, never archived again.
    if (m.run.phase() == merge::Phase::Waiting || m.run.phase() == merge::Phase::Compacting)
        for (const SessionId id : m.run.sources()) {
            if (m.run.isArchived(id) && store_.find(id) != nullptr)
                m.run.loadedBack(id);
            else if (!m.run.isArchived(id) && !m.run.back().contains(id) && store_.find(id) == nullptr)
                m.run.gone(id);
        }
    // The new session archived (Command-W) or closed: the merge goes on in it all the same, and its opening waits
    // for it to be loaded back (Glenn, 2026-12-08).
    const bool madeOpen = store_.find(m.made) != nullptr;
    bool changed = false;
    if (m.run.phase() == merge::Phase::Waiting) {
        std::map<SessionId, std::string> waits;
        const merge::Effects effects = m.run.tick([&](SessionId id) {
            std::string w = mergeWait(id);
            if (!w.empty()) {
                mergeStop(ai, m, id, false);        // only the archive waits; the work does not
                waits[id] = std::move(w);
            }
            return waits.contains(id);
        });
        for (const SessionId id : effects.archive) {
            if (store_.find(id) == nullptr) continue;
            std::string refused;
            if (!mergeArchive(ai, m, id, &refused)) {
                if (crashed_) return true;      // the walk's crash: this hub does nothing more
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
        if (said != m.waitSaid && madeOpen && !m.cleared) {
            m.waitSaid = said;
            std::string failed;
            if (!said.empty() && storeCommit(m.made, {{notice(said, false, false), {}}}, std::string(), 0, &failed)) {
                refresh(m.made);
                changed = true;
            }
        }
        if (effects.open && m.run.fresh()) {
            // /close all: every session is archived, a busy one stopped first, and the fresh one stands.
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
        // The person archived or closed the pass's session: no real error (docs/merge.md 7), so nothing archived comes
        // back (Command-L alone loads one). The merge ends with no summary, as /clear ends it.
        m.run.makeFresh();
        mergeRecord(m, kDone);
        logQuiet(m.made, ai, "merge ended with no summary: the summary pass's session was closed before it answered");
        if (store_.find(m.made) != nullptr) mergeRelease(m.made);
        merges_.erase(ai);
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
    if (store_.find(m.made) != nullptr) mergeRelease(m.made);
    merges_.erase(ai);
    return true;
}

bool Hub::mergeSummarize(const std::string& ai, MergeState& m, std::string* why) {
    std::vector<merge::Stream> streams;
    m.leftOut.clear();
    for (const SessionId id : m.run.sources()) {
        std::optional<StoredSession> kept = store_.archivedSession(id);
        if (!kept) {
            // Loaded back (Command-L) or closed for good meanwhile: not in the summary, and the opening says which.
            m.leftOut.push_back(merge::label(ai, id) + (store_.find(id) != nullptr ? " (loaded back while the merge ran)"
                                                                                   : " (closed for good while the merge ran)"));
            continue;
        }
        streams.push_back({merge::label(ai, id), kept->transcript, kept->entryMs, kept->queue});
    }
    if (streams.empty()) {
        if (why) *why = "every one of its sessions was loaded back or closed while it ran: there is nothing to merge.";
        return false;
    }
    const std::optional<StoredSession> madeKept = store_.find(m.made) ? std::optional<StoredSession>(*store_.find(m.made))
                                                                      : store_.archivedSession(m.made);
    if (!madeKept) {
        if (why) *why = "its new session was closed for good before it finished.";
        return false;
    }
    const StoredSession* made = &*madeKept;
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
    std::string text = merge::opening(ai, m.made, m.labels, summary);
    if (!m.leftOut.empty()) {
        text += "\n\n[nexus: these sessions are not in this summary:";
        for (std::size_t i = 0; i < m.leftOut.size(); ++i) text += (i ? ", " : " ") + m.leftOut[i];
        text += ".]";
    }
    if (!m.lateBack.empty()) {
        text += "\n\n[nexus: these sessions were loaded back while this summary was written: their work until then is in "
                "it, what they did after is not:";
        for (std::size_t i = 0; i < m.lateBack.size(); ++i) text += (i ? ", " : " ") + m.lateBack[i];
        text += ".]";
    }
    if (responder_ == nullptr) {
        if (why) *why = "no AI runs on this server.";
        return false;
    }
    if (store_.find(m.made) == nullptr) {
        // Its new session is archived: the merge is done, and its opening waits for it to be loaded back
        // (mergeOpenWaiting). Kept: the opening with the summary's place marked (the summary stays in the archived
        // summary session), then the done mark.
        std::string shape = text;
        if (const auto at = shape.find(summary); at != std::string::npos) shape.replace(at, summary.size(), kSummaryMark);
        std::string failed;
        const bool kept = storeCommit(0, {}, notesPrefix(ai, m.made) + hexOf(shape), 1, &failed) &&
                          storeCommit(0, {}, pendingKey(ai, m.made), 1, &failed) && mergeRecord(m, kDone);
        if (!kept && why) *why = failed;
        if (kept) logQuiet(m.made, ai, "merge done while its session is archived: its opening waits for it to be loaded");
        return kept;
    }
    auto changes = responder_->send(m.made, text);
    const bool admitted = responder_->admitted();
    const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
        return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == text;
    });
    if (person != changes.end()) changes.erase(person);
    std::string failed;
    // The opening and the merge's done mark are one step: a crash after it never runs the pass or sends it again.
    const bool marks = admitted && mergeRecord(m, kCompacting) && store_.applied(m.key) == kCompacting;
    const bool ok = marks ? storeCommit(changes.empty() ? 0 : m.made, changes, m.key, kDone, &failed)
                          : changes.empty() || storeCommit(m.made, changes, std::string(), 0, &failed);
    responder_->sent(m.made, ok);
    refresh(m.made);
    if (!ok || !admitted || !marks) {
        if (why) *why = !ok ? failed : !admitted ? "its AI has no driver it can start." : "its record was not kept.";
        return false;
    }
    logQuiet(m.made, ai, "merge done: opened with a summary of " + std::to_string(summary.size()) + " bytes");
    return true;
}

// A failed merge gives each message it moved back to its source session (docs/merge.md): first the source holds it
// again (its moved counter even), then the new session's copy is marked given back, so a crash between leaves it held
// in both at most, which a restart settles (resumeMerges). Returns, per source, the messages given back.
std::map<SessionId, std::vector<Hub::HeldMail>> Hub::mergeGiveBack(MergeState& m) {
    std::map<SessionId, std::vector<HeldMail>> out;
    readHeld();
    for (const SessionId source : m.run.sources()) {
        const std::string prefix = "nexus:merge-moved:" + std::to_string(source) + ":";
        for (const auto& [key, count] : store_.appliedFrom(prefix)) {
            const std::string id = key.substr(prefix.size());
            if (count % 2 == 0 || !store_.applied(heldKey(m.made, id)) || store_.applied(mailKey(m.made, id)) ||
                    store_.applied(merge::mailBackKey(m.made, id)))
                continue;
            std::string failed;
            if (!storeCommit(0, {}, key, count + 1, &failed) ||
                    !storeCommit(0, {}, merge::mailBackKey(m.made, id), 1, &failed)) {
                logQuiet(m.made, std::string(), "merge: a held message was not given back: " + failed);
                continue;
            }
            const auto copy = std::find_if(held_.begin(), held_.end(), [&](const HeldMail& h) {
                return h.session == m.made && h.id == id;
            });
            if (copy != held_.end()) {
                out[source].push_back(HeldMail{source, id, copy->prompt});
                held_.erase(copy);
            }
        }
    }
    return out;
}

void Hub::mergeFailed(const std::string& ai, MergeState& m, const merge::Effects& effects) {
    mergeFailing_.insert(ai);
    // Messages it moved go back to their sessions, before anything closes or comes back.
    const auto givenBack = mergeGiveBack(m);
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
    std::vector<std::string> back, notBack, gone;
    SessionId firstBack = 0;
    for (const SessionId id : effects.load) {
        if (store_.find(id) != nullptr) {
            back.push_back(merge::label(ai, id));
            continue;
        }
        if (store_.closed(id) && !store_.archived(id)) {
            gone.push_back(merge::label(ai, id));       // closed for good meanwhile (/close): it cannot come back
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
    if (!gone.empty()) {
        text += " These were closed for good while it ran:";
        for (std::size_t i = 0; i < gone.size(); ++i) text += (i ? ", " : " ") + gone[i];
        text += ".";
    }
    // The work it stopped stays stopped (a stopped turn is not started again), so no session is said to be as it was;
    // the queue /merge's stop dropped is given back to each session that is open again (Johnny's review of #1293).
    if (!m.stopped.empty()) {
        text += " It had stopped the work in";
        std::size_t i = 0;
        for (const SessionId id : m.stopped) text += std::string(i++ ? ", " : " ") + merge::label(ai, id);
        text += "; that work does not start again by itself.";
    }
    // The failure is marked begun before the give-back, so a restart finishes a give-back cut short (resumeMerges).
    std::string failed;
    const bool begun = store_.applied(failedKey(ai, m.made)) || storeCommit(0, {}, failedKey(ai, m.made), 1, &failed);
    const bool whole = begun && mergeRequeue(ai, m.made, &text);
    // Prompts the person sent the new session before its opening: sent there now when it is open (below); when it is
    // not, never sent, and said here word for word, so nothing is lost silently.
    if (!madeOpen) {
        const auto unsent = mergeUnsent(m.made);
        if (!unsent.empty()) {
            text += " Not sent, as the new session is archived; send again any you still want:";
            for (const auto& prompt : unsent) text += "\n\u2022 " + prompt;
        }
    }
    // The messages given back wait in their sessions again once those are open (deliverHeld gives them when it can).
    std::vector<std::string> mailBack;
    for (const auto& [source, mails] : givenBack) mailBack.push_back(merge::label(ai, source));
    // Read again from the store as it stands: a session still archived holds them when it is loaded again.
    held_.clear();
    heldRead_ = false;
    if (!mailBack.empty()) {
        text += " Messages from other AIs held for these went back to them:";
        for (std::size_t i = 0; i < mailBack.size(); ++i) text += (i ? ", " : " ") + mailBack[i];
        text += ".";
    }
    logQuiet(m.made, ai, "merge failed: " + text);
    if (firstBack == 0 && m.typedIn != 0 && store_.find(m.typedIn) != nullptr) firstBack = m.typedIn;
    for (const SessionId id : m.run.sources())
        if (firstBack == 0 && store_.find(id) != nullptr) firstBack = id;
    const SessionId tell = madeOpen ? m.made : firstBack;
    if (tell != 0 && store_.find(tell) != nullptr) {
        std::string failed;
        if (storeCommit(tell, {{notice(text, true, false), {}}}, std::string(), 0, &failed)) refresh(tell);
    }
    if (whole) mergeRecord(m, kFailed);
    else logQuiet(m.made, ai, "merge failed: prompts its stop dropped are still owed; the next start gives them back");
    // What was held for the new session goes now, where it stands (its opening never came).
    if (madeOpen) mergeRelease(m.made);
    mergeFailing_.erase(ai);
    merges_.erase(ai);
}


// Read from the stop records, a restart's included; each prompt given back moves its record's counter in the same step,
// so a restart mid-way gives none twice.
bool Hub::mergeRequeue(const std::string& ai, SessionId made, std::string* text) {
    bool whole = true;
    std::set<SessionId> requeued;
    for (const auto& [key, count] : store_.appliedFrom(stopPrefix(made))) {
        const auto [id, prompts] = stopOf(key, made);
        if (store_.find(id) == nullptr || count > prompts.size()) continue;
        for (std::size_t i = count - 1; i < prompts.size(); ++i) {
            std::string failed;
            const auto changes = responder_ != nullptr ? responder_->queue(id, prompts[i])
                                                       : std::vector<SessionChange>{SessionChange{nullptr, prompts[i]}};
            const bool ok = storeCommit(id, changes, key, i + 2, &failed);
            if (responder_ != nullptr) responder_->sent(id, ok);
            if (!ok) {
                whole = false;
                break;
            }
            requeued.insert(id);        // said only once one of its prompts is queued
        }
    }
    for (const SessionId id : requeued) {
        refresh(id);
        *text += " The prompts queued in " + merge::label(ai, id) + " are queued there again.";
    }
    return whole;
}

// Every merge the store holds not done or failed, taken up again: called when the server starts (serverStarted) and
// at the first serveMerges. Its sessions already archived stay archived; a summary pass's session left open is archived
// and the pass starts again, once. One whose new session is gone fails, and its sessions come back.
void Hub::resumeMerges() {
    mergesResumed_ = true;
    // A message a crash left held both in a source and in its merge's new session (between the two steps of a move or
    // of a failure's give-back) is settled first: a merge not failed keeps it in the new session, a failed one gives
    // it back to the source. Never delivered twice.
    bool settled = false;
    for (const auto& [key, phase] : store_.appliedFrom(kMergePrefix)) {
        const auto parsed = parseKey(key);
        if (!parsed) continue;
        const bool failedMerge = store_.applied(failedKey(parsed->ai, parsed->made)) != 0;
        for (const SessionId source : parsed->sources) {
            const std::string prefix = "nexus:held:" + std::to_string(source) + ":";
            for (const auto& [heldKeyText, held] : store_.appliedFrom(prefix)) {
                const std::string id = heldKeyText.substr(prefix.size());
                if (!held || !store_.applied(heldKey(parsed->made, id)) || store_.applied(mailKey(parsed->made, id)))
                    continue;
                const std::string moved = merge::movedKey(source, id), back = merge::mailBackKey(parsed->made, id);
                std::string failed;
                if (!failedMerge && store_.applied(moved) % 2 == 0 && !store_.applied(back)) {
                    settled = storeCommit(0, {}, moved, store_.applied(moved) + 1, &failed) || settled;
                } else if (failedMerge && !store_.applied(back)) {
                    if (store_.applied(moved) % 2 == 1) (void)storeCommit(0, {}, moved, store_.applied(moved) + 1, &failed);
                    settled = storeCommit(0, {}, back, 1, &failed) || settled;
                }
            }
        }
    }
    if (settled) {
        held_.clear();
        heldRead_ = false;      // read again from the store as it stands now
    }
    for (const auto& [key, phase] : store_.appliedFrom(kMergePrefix)) {
        const auto parsed = parseKey(key);
        if (!parsed) continue;
        // An ended merge whose held prompts did not all go before the server stopped: they go now (each once).
        if (phase >= kDone) {
            // a stop record a restart left live: ended with its merge
            mergeStopsEnded(parsed->made, store_.applied(failedKey(parsed->ai, parsed->made)) != 0);
            // (Not while its opening still waits for the session to be loaded back: they go after it.)
            if (store_.find(parsed->made) != nullptr && store_.applied(pendingKey(parsed->ai, parsed->made)) != 1)
                mergeRelease(parsed->made);
            continue;
        }
        const bool cleared = store_.applied(freshKey(parsed->ai, parsed->made)) != 0;
        const bool fresh = parsed->closeAll || cleared;
        MergeState state{merge::Run(parsed->sources, fresh), parsed->made, 0, 0, {}, {}, key, 0, {}, {}, {}, false, {},
                         {}};
        // A failure begun and cut short (a crash, a step refused): its give-back finishes, each prompt once.
        if (std::string said; store_.applied(failedKey(parsed->ai, parsed->made))) {
            if (mergeRequeue(parsed->ai, parsed->made, &said)) mergeRecord(state, kFailed);
            logQuiet(parsed->made, parsed->ai, "merge failure finished after the server started." + said);
            continue;
        }
        if (merges_.contains(parsed->ai)) continue;
        for (const auto& [stop, n] : store_.appliedFrom(stopPrefix(parsed->made)))
            state.stopped.insert(stopOf(stop, parsed->made).first);
        for (const SessionId id : parsed->sources) state.labels.push_back(merge::label(parsed->ai, id));
        state.run.restarted();
        // Archived by the merge and open again: loaded back by the person, left out and never archived again.
        for (const SessionId id : parsed->sources) {
            if (store_.find(id) == nullptr) state.run.gone(id);
            else if (store_.applied(archKey(parsed->made, id))) state.run.loadedBack(id);
        }
        const std::string passes = passPrefix(parsed->ai, parsed->made);
        for (const auto& [passKey, n] : store_.appliedFrom(passes)) {
            const SessionId pass = std::strtoull(passKey.substr(passes.size()).c_str(), nullptr, 10);
            if (pass != 0 && store_.find(pass) != nullptr) {
                std::string refused;
                (void)closeSession(internal(ActionKind::Close, pass, std::string(kArchiveClose)), &refused, std::string());
            }
        }
        logQuiet(parsed->made, parsed->ai, "merge taken up again after the server started");
        state.cleared = cleared;
        merges_.emplace(parsed->ai, std::move(state));
    }
}

bool Hub::mergeKeeps(SessionId id) const {
    for (const auto& [ai, m] : merges_)
        if (m.made == id) return true;
    for (const auto& [key, n] : store_.appliedFrom("nexus:merge-pending:"))
        if (n == 1 && key.ends_with(":" + std::to_string(id))) return true;
    return false;
}

void Hub::mergeOpenWaiting(SessionId made) {
    for (const auto& [key, n] : store_.appliedFrom("nexus:merge-pending:")) {
        if (n != 1 || !key.ends_with(":" + std::to_string(made))) continue;
        const std::string rest = key.substr(std::string("nexus:merge-pending:").size());
        const std::string ai = rest.substr(0, rest.rfind(':'));
        // The summary: the archived summary pass's answer (the newest pass of this merge).
        SessionId pass = 0;
        const std::string passes = passPrefix(ai, made);
        for (const auto& [passKey, count] : store_.appliedFrom(passes))
            pass = std::max<SessionId>(pass, std::strtoull(passKey.substr(passes.size()).c_str(), nullptr, 10));
        const std::optional<StoredSession> t = store_.find(pass) ? std::optional<StoredSession>(*store_.find(pass))
                                                                 : store_.archivedSession(pass);
        std::string summary;
        if (t)
            for (const auto& e : t->transcript)
                if (e && e->kind == EntryKind::AI && e->closed) summary += (summary.empty() || e->continues ? "" : "\n\n") + e->text;
        std::string text;
        for (const auto& [notesKey, c] : store_.appliedFrom(notesPrefix(ai, made)))
            text = unhex(std::string_view(notesKey).substr(notesPrefix(ai, made).size()));
        if (const auto at = text.find(kSummaryMark); at != std::string::npos)
            text.replace(at, std::strlen(kSummaryMark), summary);
        if (text.empty() || responder_ == nullptr) continue;
        auto changes = responder_->send(made, text);
        const bool admitted = responder_->admitted();
        const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
            return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == text;
        });
        if (person != changes.end()) changes.erase(person);
        std::string failed;
        // The opening and the mark that it went: one step, so it goes once.
        const bool ok = admitted && storeCommit(changes.empty() ? 0 : made, changes, key, 2, &failed);
        responder_->sent(made, ok);
        refresh(made);
        if (ok) {
            logQuiet(made, ai, "merge: the waiting opening went, the session loaded back");
            mergeRelease(made);
        }
    }
}

std::string Hub::mergeToCloseAll(SessionId made) {
    std::string ai;
    for (const auto& [name, m] : merges_)
        if (m.made == made) ai = name;
    if (ai.empty()) return {};
    MergeState& m = merges_.at(ai);
    // Its held prompts go with the clear: the person chose it.
    std::size_t dropped = 0;
    for (const auto& [key, count] : store_.appliedFrom(heldPrefix(made))) {
        if (count != 1) continue;
        std::string failed;
        if (storeCommit(0, {}, key, 2, &failed)) ++dropped;
    }
    std::string failed;
    (void)storeCommit(0, {}, freshKey(ai, made), 1, &failed);
    if (m.summary != 0 && store_.find(m.summary) != nullptr) {
        std::string refused;
        (void)closeSession(internal(ActionKind::Close, m.summary, std::string(kArchiveClose)), &refused, std::string());
    }
    m.run.makeFresh();
    m.cleared = true;
    mergeStopsEnded(made, false);       // the queue its stops dropped went with the clear, whatever the phase
    logQuiet(made, ai, "merge ended as /close all by /clear; " + std::to_string(dropped) + " held prompt(s) dropped");
    if (m.run.phase() == merge::Phase::Done) {
        mergeRecord(m, kDone);
        merges_.erase(ai);
    }
    return "/clear ended the merge as /close all: its sessions stay archived; " + std::to_string(dropped) +
           (dropped == 1 ? " held prompt" : " held prompts") + " dropped.";
}

} // namespace nexus::sync
