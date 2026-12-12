#include "sync/hub.h"
#include "accounts/product_names.h"
#include "accounts/way_out.h"
#include "sync/bus_envelope.h"
#include "sync/notes.h"
#include "sync/stop_rule.h"
#include "sync/bus_peer.h"
#include "sync/tab_sessions.h"
#include "policy/session.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <sstream>

#include "pr/json.h"
#include "sync/client.h"
#include "sync/codec.h"

namespace nexus::sync {

const char* const kReceived = "(received)";
const char* const kDefaultHarness = "claude";

SessionChange takeQueued() {
    SessionChange c;
    c.take = true;
    return c;
}

DriverState blankDriverState(const DriverState& state) {
    DriverState out = state;
    out.waiting.clear();
    out.waitingGoals.clear();
    for (std::size_t i = 0; i < state.waiting.size(); ++i) {
        // The one rule (sync/stop_rule.h keptByStop): since 2026-12-11 nothing of another AI's survives; the hub tells
        // each sender of what this drops (Hub::blankSession, Hub::dropMail).
        if (!keptByStop(busPrompt(state.waiting[i]))) continue;
        if (std::find(state.waitingGoals.begin(), state.waitingGoals.end(), i) != state.waitingGoals.end())
            out.waitingGoals.push_back(out.waiting.size());
        out.waiting.push_back(state.waiting[i]);
    }
    if (out.openTurn == 0) {
        out.continuationPrompt.clear();
        out.goalTurn = false;
        out.exhaustedAccounts.clear();
        out.modelLimitPending = false;
    }
    out.queuedGoals.clear();
    return out;
}

std::vector<SessionChange> Responder::blankSlate(SessionId id, std::size_t queued, const DriverState& state,
                                                const std::string&) {
    auto changes = stop(id);
    changes.insert(changes.end(), queued, takeQueued());
    if (DriverState after = blankDriverState(state); !(after == state)) changes.push_back({nullptr, {}, std::move(after)});
    return changes;
}

SessionChange infoChange(SessionInfo info) {
    SessionChange c;
    c.info = std::move(info);
    return c;
}

SessionChange closeChange() {
    SessionChange c;
    c.close = true;
    return c;
}

SessionChange archiveChange(std::uint64_t ms) {
    SessionChange c;
    c.close = true;
    c.archive = true;
    c.archivedMs = ms;
    return c;
}

SessionChange loadChange() {
    SessionChange c;
    c.load = true;
    return c;
}

bool stepFits(SessionId id, const StoredSession* had, SessionId next, const std::vector<SessionChange>& changes,
              std::string* why) {
    auto refuse = [&](const std::string& what) {
        if (why != nullptr) {
            *why = what;
        }
        return false;
    };
    if (changes.empty()) {
        return id == 0 ? true : refuse("a step with no change names session " + std::to_string(id));
    }
    if (id == 0) {
        return refuse("a change names no session");
    }
    // A load is the first change of its step, to the archived session the store hands as `had`.
    for (std::size_t i = 0; i < changes.size(); ++i) {
        if (changes[i].load && (had == nullptr || i != 0)) {
            return refuse("session " + std::to_string(id) + ": a load is the first change of a step to an archived "
                "session");
        }
    }
    if (had == nullptr && id != next) {
        return refuse("session " + std::to_string(id) + " is not held, and the next made is " + std::to_string(next));
    }
    if (had == nullptr && !changes.front().info) {
        return refuse("session " + std::to_string(id) + " is not held, and the step does not make it");
    }
    // A close ends the step, and closes a session the step does not make.
    for (std::size_t i = 0; i < changes.size(); ++i) {
        if (changes[i].close && (had == nullptr || i + 1 != changes.size())) {
            return refuse("session " + std::to_string(id) + ": a close is the last change of a step to a session held");
        }
    }
    // Every take must find a prompt in the queue at its point of the step.
    std::size_t queued = had == nullptr ? 0 : had->queue.size();
    for (const SessionChange& c : changes) {
        if (c.close || c.load) {
            continue;
        }
        if (c.take && queued == 0) {
            return refuse("session " + std::to_string(id) + ": a take from a queue with nothing left in it");
        }
        if (c.take) {
            --queued;
        } else if (!c.driver && !c.entry && !c.info && !c.clearTranscript) {
            ++queued;
        }
    }
    return true;
}

void applyStoredChange(StoredSession& s, const SessionChange& c) {
    if (c.close) {
        s.info.archivedMs = c.archive ? c.archivedMs : 0;
        return;     // the store keeps the session aside as it is (SessionStore::closedIds)
    }
    if (c.load) {
        s.info.archivedMs = 0;
        return;     // back among the open sessions, as it was archived; the step's other changes follow
    }
    if (c.clearTranscript) {
        s.transcript.clear();
        s.busPrompts.clear();
        s.entryMs.clear();
        ++s.info.contextEpoch;
    } else if (c.take) {
        s.queue.erase(s.queue.begin());
    } else if (c.info) {
        s.info = *c.info;
    } else if (c.driver) {
        s.driver = *c.driver;
    } else if (c.entry) {
        if (c.entry->kind == EntryKind::Bus && !c.prompt.empty()) s.busPrompts.emplace(s.transcript.size(), c.prompt);
        if (c.atMs != 0 || !s.entryMs.empty()) {
            s.entryMs.resize(s.transcript.size());
            s.entryMs.push_back(c.atMs);
        }
        s.transcript.push_back(c.entry);
    } else {
        s.queue.push_back(c.prompt);
    }
}

void applyStoredStep(StoredSession& s, bool made, const std::vector<SessionChange>& changes) {
    bool clean = s.info.clean;
    bool dirtied = false;
    for (std::size_t i = 0; i < changes.size(); ++i) {
        const SessionChange& c = changes[i];
        applyStoredChange(s, c);
        if (c.close || c.clearTranscript || c.load) {
            dirtied = true;     // a close, a load (Command-L: what it holds is its archived past), and a cleared context
        } else if (c.take) {
        } else if (c.info) {
            clean = made && i == 0 ? c.info->clean : clean;
        } else if (c.driver) {
        } else if (c.entry) {
            dirtied = dirtied || !keepsClean(c.entry->kind);
        } else {
            dirtied = true;     // a queued prompt
        }
    }
    s.info.clean = clean && !dirtied;
}

const StoredSession* MemoryStore::find(SessionId id) const {
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : &it->second;
}

std::vector<SessionId> MemoryStore::ids() const {
    std::vector<SessionId> out;
    for (const auto& [id, s] : sessions_) {
        out.push_back(id);
    }
    return out;
}

std::vector<SessionId> MemoryStore::closedIds() const {
    std::vector<SessionId> out;
    for (const auto& [id, s] : closed_) {
        out.push_back(id);
    }
    return out;
}

bool MemoryStore::commit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client,
                         std::uint64_t num, std::string* why) {
    if (changes.empty() && client.empty()) {
        if (why != nullptr) {
            *why = "a step with no change and no client changes nothing";
        }
        return false;
    }
    if (!client.empty() && num != applied(client) + 1) {
        if (why != nullptr) {
            *why = "client " + client + ": action " + std::to_string(num) + " after " + std::to_string(applied(client));
        }
        return false;
    }
    const bool load = !changes.empty() && changes.front().load;
    if (!changes.empty() && closed(id) && !(load && archived(id))) {
        if (why != nullptr) {
            *why = "session " + std::to_string(id) + (load ? " is closed for good: it is never loaded" :
                " is closed: it takes no change");
        }
        return false;
    }
    if (!stepFits(id, load ? &closed_.at(id) : find(id), next_, changes, why)) {
        return false;
    }
    if (!changes.empty()) {
        if (load) {
            sessions_.emplace(id, std::move(closed_.at(id)));
            closed_.erase(id);
            archived_.erase(id);
        }
        const bool made = !load && find(id) == nullptr;
        if (made) {
            ++next_;
        }
        StoredSession& s = sessions_[id];
        applyStoredStep(s, made, changes);
        if (changes.back().close) {
            closed_.emplace(id, std::move(s));
            sessions_.erase(id);
            if (changes.back().archive) archived_.insert(id);
        }
    }
    if (!client.empty()) {
        applied_[client] = num;
    }
    return true;
}

std::vector<ArchivedSession> MemoryStore::archivedPage(const std::string& ai, SessionId before,
                                                       std::size_t count) const {
    std::vector<ArchivedSession> out;
    for (auto it = archived_.rbegin(); it != archived_.rend() && out.size() < count; ++it) {
        const StoredSession& s = closed_.at(*it);
        if ((before != 0 && *it >= before) || s.info.aiName != ai) continue;
        ArchivedSession a{*it, s.info, {}};
        for (const auto& e : s.transcript)
            if (e->kind == EntryKind::Person) {
                a.firstPrompt = e->text;
                break;
            }
        out.push_back(std::move(a));
    }
    return out;
}

std::uint64_t MemoryStore::applied(const std::string& client) const {
    auto it = applied_.find(client);
    return it == applied_.end() ? 0 : it->second;
}

std::vector<std::pair<std::string, std::uint64_t>> MemoryStore::appliedFrom(const std::string& prefix) const {
    std::vector<std::pair<std::string, std::uint64_t>> out;
    for (auto it = applied_.lower_bound(prefix); it != applied_.end() && it->first.starts_with(prefix); ++it)
        out.emplace_back(it->first, it->second);
    return out;
}

Hub::Hub(SessionStore& store, Limits limits, Responder* responder, std::function<std::string()> bundlePath)
    : store_(store), limits_(limits), responder_(responder), bundlePath_(std::move(bundlePath)) {
    for (SessionId id : store_.ids()) {
        refresh(id);
    }
    carryNotifyKinds(false);
}

namespace {
// Set once nexus has carried the notify settings kept before stopped was renamed (Hub::carryNotifyKinds).
constexpr std::string_view kNotifyCarried = "nexus:notify-carried";
constexpr std::string_view kNotifyPrefix = "nexus:notify:";
} // namespace

// Before 2026-12-11 the kind stopped meant a turn ending, a session breaking or going off duty; now it is the person's
// stop alone (NoteKind). An AI that had turned the old stopped off gets what it meant then: turn-ended, session-broke
// and off-duty off, and stopped (new to it) on. Once per store: the marker says it was done, so a stopped an AI turns
// off later is never carried. Written at the start only when there is something to carry, and always before the first
// notify change, so no later setting is ever read as an old one.
void Hub::carryNotifyKinds(bool always) {
    if (store_.applied(std::string(kNotifyCarried)) != 0) return;
    std::vector<std::string> carry;
    const std::string suffix = std::string(":") + kindName(NoteKind::Stopped);
    for (const auto& [key, count] : store_.appliedFrom(std::string(kNotifyPrefix)))
        if (count % 2 == 1 && key.size() > kNotifyPrefix.size() + suffix.size() && key.ends_with(suffix))
            carry.push_back(key.substr(kNotifyPrefix.size(), key.size() - kNotifyPrefix.size() - suffix.size()));
    if (carry.empty() && !always) return;
    std::string problem;
    const auto flip = [&](const std::string& key) {
        return storeCommit(0, {}, key, store_.applied(key) + 1, &problem);
    };
    for (const std::string& ai : carry) {
        for (const NoteKind kind : {NoteKind::TurnEnded, NoteKind::SessionBroke, NoteKind::OffDuty}) {
            const std::string key = std::string(kNotifyPrefix) + ai + ":" + kindName(kind);
            if (store_.applied(key) % 2 == 0 && !flip(key)) break;
        }
        if (problem.empty()) flip(std::string(kNotifyPrefix) + ai + suffix);
        if (!problem.empty()) break;
    }
    if (problem.empty()) flip(std::string(kNotifyCarried));
    if (!problem.empty() && quietLog_)
        quietLog_("ERROR: the notify settings kept before stopped meant the person's stop were not all carried (" +
                  problem + "); nexus carries them again at its next start");
}

namespace {

// "Opus (medium)": a model alias as a person reads it, with the effort when one is set.
std::string modelWords(const std::string& model, const std::string& effort) {
    std::string name = model;
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return effort.empty() ? name : name + " (" + effort + ")";
}

// The model whose limit was hit, as the person reads it: Claude's default is Fable.
std::string limitedModelWords(const std::string& model) {
    return model.empty() ? std::string("Fable") : modelWords(model, {});
}

EntryRef entry(EntryKind kind, std::string text) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, std::move(text), true});
}

// A notice that answers the person's own command or act (/info, /usage, a setting, a goal's status, a refusal;
// client/window.star _COMMANDS): marked, so the window's hide mode shows it as it shows the person's own messages (Glenn,
// 2026-11-30: "while i was stuck in out of credits, /info didn't work": its answer was hidden as a note).
EntryRef answer(std::string text) {
    SessionEntry e{EntryKind::Notice, std::move(text), true};
    e.answer = true;
    return std::make_shared<const SessionEntry>(std::move(e));
}

// A kept session's label in its AI's list (sync/tab_sessions.h sessionLabel), from what the store holds of it.
std::string sessionLabelOf(const StoredSession& kept) {
    SessionView view;
    view.info = kept.info;
    for (const auto& e : kept.transcript)
        if (e->kind == EntryKind::Person) {
            view.entries.push_back(e);
            break;
        }
    return sessionLabel(view, SessionWords{"new session", ""});
}

std::string kib(std::size_t bytes) {
    return std::to_string(bytes / 1024) + " KiB";
}

const char* verb(ActionKind kind) {
    switch (kind) {
        case ActionKind::Send: return "sent";
        case ActionKind::Queue: return "queued";
        default: return "applied";
    }
}

const char* settingName(ActionKind kind) {
    switch (kind) {
        case ActionKind::SetAccount: return "account";
        case ActionKind::SetModel: return "model";
        default: return "effort";
    }
}

bool printable(const std::string& text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return c >= 0x20 && c <= 0x7e; });
}

bool containsInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c); };
    return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                       [&](char a, char b) {
                           return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b));
                       }) != haystack.end();
}

std::string quotaWindowText(unsigned minutes, const std::string& model, unsigned percent) {
    if (minutes == 0) return "at its usage limit";
    const std::string span = minutes % 1440 == 0 ? std::to_string(minutes / 1440) + "d"
        : minutes % 60 == 0 ? std::to_string(minutes / 60) + "h" : std::to_string(minutes) + "m";
    return span + (model.empty() ? "" : " " + model) + " " +
        std::to_string(100 - std::min(percent, 100u)) + "% left";
}

bool isSet(ActionKind kind) {
    return kind == ActionKind::SetAccount || kind == ActionKind::SetModel || kind == ActionKind::SetEffort;
}

bool onDefaultInstance(const std::string& instance, const accounts::AI* owner) {
    return instance.empty() || (owner && !owner->instances.empty() && instance == owner->instances.front().name);
}

std::string busReceiptKey(const std::string& recipient, const std::string& id) {
    const std::string_view streamId(id);
    const auto dash = streamId.find('-');
    const auto number = [](std::string_view digits) {
        if (digits.empty() || (digits.size() > 1 && digits.front() == '0')) return false;
        std::uint64_t value;
        const auto end = digits.data() + digits.size();
        const auto parsed = std::from_chars(digits.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end;
    };
    if (!accounts::isName(recipient) || dash == std::string_view::npos ||
            !number(streamId.substr(0, dash)) || !number(streamId.substr(dash + 1))) return {};
    // Window IDs cannot contain ':'. Replays may arrive out of order, so every message ID has its own receipt.
    return "nexus:bus:in:" + recipient + ":" + id;
}

// The receipt of a message nexus itself sends (server/house.h: "house-edge-re-26391371", "house-asked-<round>"): a
// name of lowercase letters, digits and dashes, never a bus stream ID ("<number>-<number>", busReceiptKey), which the
// house never had; its own key space, so that no bus ID and no house ID can take the other's receipt.
std::string houseReceiptKey(const std::string& recipient, const std::string& id) {
    const bool name = !id.empty() && id.size() <= 96 && id.front() != '-' &&
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos;
    if (!accounts::isName(recipient) || !name) return {};
    return "nexus:house:in:" + recipient + ":" + id;
}

// What is wrong with a recipient and an ID that busReceiptKey or houseReceiptKey refused: the one and not the other.
std::string receiptProblem(const std::string& recipient, bool house) {
    if (!accounts::isName(recipient)) return "The message bus recipient is invalid.";
    return house ? "The message ID is invalid (nexus's own messages take lowercase letters, digits and dashes)."
                 : "The message ID is invalid (a message bus ID is two numbers joined by a dash).";
}

} // namespace

// An action that changes no session: the client's counter moves in a step of its own, so it is never taken again.
bool Hub::count(const Action& action, std::string* why, const std::string& client) {
    if (client.empty()) {
        return true;
    }
    std::string failed;
    if (!storeCommit(0, {}, client, action.num, &failed)) {
        if (why != nullptr) {
            *why = "action " + std::to_string(action.num) + " was not counted: " + failed;
        }
        return false;
    }
    return true;
}

bool Hub::countAction(const Action& action, std::string* why, const std::string& client) {
    return count(action, why, client);
}

void Hub::setTerminals(bool served, std::uint64_t epoch, std::vector<TerminalRef> terminals) {
    state_.setTerminals(served, epoch, std::move(terminals));
}

// Refused, changing no session, and counted.
bool Hub::counted(const Action& action, const std::string& refused, std::string* why, const std::string& client) {
    if (count(action, why, client) && why != nullptr) {
        *why = refused;
    }
    return false;
}

bool Hub::apply(const Action& action, std::string* why, const std::string& client) {
    if (const auto* s = action.session ? store_.find(action.session) : nullptr;
            s && s->info.aiName == kPrimaryChat && !isPrimary(action.session))
        return counted(action, "This conversation is unavailable with the current primary harness configuration.", why, client);
    if (action.kind == ActionKind::SecretAnswer || action.kind == ActionKind::SecretCancel) {
        return secretAction(action, why, client);
    }
    if (action.kind == ActionKind::SignInClaim || action.kind == ActionKind::SignInOpened ||
            action.kind == ActionKind::SignInCallback || action.kind == ActionKind::SignInCancel ||
            action.kind == ActionKind::SignInCode) {
        return signInAction(action, why, client);
    }
    if (action.kind == ActionKind::SignOut) {
        return signOutAction(action, why, client);
    }
    if (action.kind == ActionKind::Unknown) {
        return counted(action, describe(action) + " is of a kind this server does not know: counted, not applied", why,
            client);
    }
    if (isTerminal(action.kind)) {
        // A terminal's action goes to the server's terminals (server/terminal_host.h), which then counts it (count);
        // a hub alone runs none.
        return counted(action, describe(action) + ": this server runs no terminals", why, client);
    }
    // Refuse before a choice, prompt or queue release can end the stop. A local prediction
    // can be ahead (e.g. a stop of a merge pass). Only a strictly older generation is stale.
    if (!client.empty() && action.staleSeen) {
        if (auto it = staleActions_.find(client); it != staleActions_.end()) {
            std::erase_if(it->second, [&](auto n) { return n <= action.staleSeen; });
            if (it->second.empty()) staleActions_.erase(it);
        }
    }
    if (action.stopGeneration && (action.kind == ActionKind::Send || action.kind == ActionKind::Queue ||
            action.kind == ActionKind::TakeQueue || action.kind == ActionKind::ResolveLimit)) {
        if (const auto* s = store_.find(action.session); s && action.stopGeneration < stopGeneration(s->info.aiName)) {
            const std::string refused = "The AI was stopped. This earlier request was not sent.";
            std::vector<SessionChange> notices{{answer(refused), {}}};
            if (!commitNoticeOrdered(action.session, *s, notices, client, action.num, why)) return false;
            if (!client.empty() && (action.kind == ActionKind::Send || action.kind == ActionKind::Queue))
                staleActions_[client].push_back(action.num);
            refresh(action.session);
            if (why) *why = refused;
            return false;
        }
    }
    if (action.kind == ActionKind::ResolveLimit) {
        // The person's choice after a limit is their act in the window: it ends the AI's stop (stopped()).
        if (!client.empty())
            if (const StoredSession* s = store_.find(action.session))
                setStopped(s->info.aiName, false, "the person's choice after a limit");
        return resolveLimit(action, why, client);
    }
    if (action.kind == ActionKind::Close) {
        // The person closing the AI's last open session tab (Command-W, a confirmed /close) is the blank slate
        // (blankSlate); one tab of several is the close alone. /close all and /merge close their sessions themselves
        // (hub_merge.cpp), never through here.
        const StoredSession* closing = store_.find(action.session);
        const std::string ai = closing != nullptr ? closing->info.aiName : std::string();
        // Another AI's messages waiting for its next turn, which the archive would keep there: when this is the AI's
        // last, the blank slate drops each, marked in this session, its sender told DROPPED (Hub::dropMail).
        std::vector<CarriedMail> carried;
        if (closing != nullptr) {
            for (const std::string& prompt : closing->driver.waiting) {
                if (!busPrompt(prompt)) continue;
                std::string display = prompt.substr(0, prompt.find('\n'));
                for (const auto& [index, kept] : closing->busPrompts)
                    if (kept == prompt && index < closing->transcript.size()) display = closing->transcript[index]->text;
                carried.push_back(CarriedMail{prompt, std::move(display), action.session});
            }
        }
        if (!closeSession(action, why, client)) return false;
        const std::vector<SessionId> left = store_.ids();
        const bool open = std::any_of(left.begin(), left.end(), [&](SessionId id) {
            const StoredSession* s = store_.find(id);
            return s != nullptr && s->info.aiName == ai;
        });
        // One tab of several closed stops no AI: the archive's own stop just before it (sync::closeActions, a stop that
        // says kArchiveClose) stopped that session's turn alone.
        if (!ai.empty() && ai != kPrimaryChat && !open) blankSlate(ai, carried);
        return true;
    }
    if (action.kind == ActionKind::Load)
        return loadSession(action, why, client);
    if (action.kind == ActionKind::View)
        return viewAction(action, why, client);
    if (action.kind == ActionKind::TakeQueue) {
        const StoredSession* session = store_.find(action.session);
        if (session == nullptr)
            return counted(action, "no session " + std::to_string(action.session) + ": nothing is taken", why, client);
        // The person's empty Enter is their prompt to the AI: it ends the AI's stop (stopped()).
        if (!client.empty()) setStopped(session->info.aiName, false, "the person's empty Enter");
        return takeQueueAction(action, *session, why, client);
    }
    if (action.kind >= ActionKind::AddAccount) {
        return accountAction(action, why, client);
    }
    if (action.kind == ActionKind::Create || action.kind == ActionKind::Ensure)
        return createSession(action, why, client);
    const StoredSession* session = store_.find(action.session);
    if (session == nullptr) {
        // Nothing runs in a session the server does not hold, and no session is made for it: refused, and counted.
        return counted(action, store_.closed(action.session) ?
            "session " + std::to_string(action.session) + " is closed: nothing is " + verb(action.kind) + " in it" :
            "no session " + std::to_string(action.session), why, client);
    }
    if (isSet(action.kind)) {
        return set(action, why, client);
    }
    // Every stop of the person's is the blank slate of the session's AI, every session of it (blankSlate; Glenn,
    // 2026-12-10: "stop clears queued prompts" / "its a blank slate. tabula rasa." / "It means stop everything. The
    // only thing not done is clearing the context."): /stop all (a stop that says kStopAll), and a plain stop
    // (Command-Escape, /stop, `nexus-server stop-turn`). Counted in a step of its own. An archive's own stop (a stop
    // that says kArchiveClose) is that session's turn alone, as is a plain stop of a merge's summary pass, which the
    // blank slate never stops (docs/merge.md): both go on below.
    if (action.kind == ActionKind::Stop && (action.text == kStopAll || action.text.empty())) {
        // An action the store has counted already is refused there, before anything of the blank slate is done.
        if (!client.empty() && store_.applied(client) >= action.num) return count(action, why, client);
        blankSlate(session->info.aiName);
        if (action.text == kStopAll || !mergePass(action.session)) return count(action, why, client);
    }
    std::vector<std::string> notes;
    if ((action.kind == ActionKind::Send || action.kind == ActionKind::Queue) && !client.empty()) {
        // The friend notes held for the AI ride on the turn this prompt starts, never in a turn of their own the prompt
        // would wait behind, and never into one that runs (models/FriendPush.tla Give, Open). A slash command opens no
        // turn of its own. Friends are told nothing of a person typing (Glenn, 2026-12-11, of the note that said a person
        // drove an AI: "This is fully invented. I never asked for this."): only the stop's end, below, changes what
        // they read.
        const bool wasDirty = friendsDirty_;
        const auto start = action.text.find_first_not_of(" \t\r\n");
        // The person's prompt ends the AI's stop (stopped()) before the notes are weighed, so they ride on the turn
        // it opens; a slash command is weighed in applyMessage, where its kind is known (/stop is a stop).
        if (start != std::string::npos && action.text[start] != '/')
            setStopped(session->info.aiName, false, "the person's prompt");
        if (action.kind == ActionKind::Send && (start == std::string::npos || action.text[start] != '/') &&
                notesGivable(action.session)) {
            if (wasDirty) observeFriends();
            notes = friendNotes_.ready(session->info.aiName, goalClock_());
        }
    }
    return applyMessage(action, *session, why, client, false, notes);
}

// An empty Enter while the AI works with prompts queued. The server policy decides against the session as the server
// holds it now (a turn open, how many prompts queued); taken, the responder stops the open turn as a stop does and
// makes the queued prompts, joined, the next turn's one prompt. Otherwise nothing changes, and the action is counted.
bool Hub::takeQueueAction(const Action& action, const StoredSession& session, std::string* why,
                          const std::string& client) {
    if (!action.text.empty())
        return counted(action, "a take-queue that carried text was not applied: it carries none", why, client);
    std::string join;
    std::string failed;
    if (!policy::takeQueue(application_, bundlePath_(), session.driver.openTurn != 0, session.queue.size(), join,
                           failed)) {
        if (!failed.empty())
            return counted(action, "session " + std::to_string(action.session) + ": take_queue policy: " + failed, why,
                           client);
        return count(action, why, client);     // idle, or working with nothing queued: nothing to take
    }
    std::vector<SessionChange> changes;
    if (responder_ != nullptr)
        changes = responder_->takeQueue(action.session, join);
    std::string problem;
    const bool committed = (changes.empty() && client.empty()) ||
        storeCommit(changes.empty() ? 0 : action.session, changes, client, action.num, &problem);
    if (responder_ != nullptr)
        responder_->sent(action.session, committed);
    if (!committed) {
        if (why != nullptr)
            *why = "session " + std::to_string(action.session) + ": the take-queue was not applied: " + problem;
        return false;
    }
    refresh(action.session);
    return true;
}

bool Hub::createSession(const Action& action, std::string* why, const std::string& client, bool requireDefault) {
    if (action.aiName == kPrimaryChat)
        return counted(action, "Only the server can open the primary conversation.", why, client);
    if (action.aiName.empty() || action.aiName.size() > limits_.aiName) {
        return counted(action, "a session's AI is named by 1 to " + std::to_string(limits_.aiName) +
            " bytes", why, client);
    }
    if (!action.text.empty()) {
        return counted(action, "a create or an ensure carries no text", why, client);
    }
    if (action.kind == ActionKind::Ensure) {
        for (SessionId id : store_.ids()) {
            if (store_.find(id)->info.aiName == action.aiName) {
                // The AI has a session: nothing to make, and nothing refused.
                return count(action, why, client);
            }
        }
    }
    const auto* from = action.kind == ActionKind::Create && action.session ? store_.find(action.session) : nullptr;
    if (action.kind == ActionKind::Create && action.session && !from)
        return counted(action, "no session " + std::to_string(action.session) + " to copy", why, client);
    SessionInfo info;
    std::string error;
    if (!prepareSessionInfo(action.aiName, from ? &from->info : nullptr, requireDefault, info, &error))
        return counted(action, error, why, client);
    return make(action, info, why, client);
}

// A close: the session leaves the state and its place under the limit is free; the store keeps it, its transcript with
// the notice that says it was closed, and never writes it again (models/SessionLife.tla). The server decides against
// what it holds now: a session the AI works in, or with prompts waiting, is not closed, and says why.
bool Hub::closeSession(const Action& action, std::string* why, const std::string& client) {
    const SessionId id = action.session;
    // An archive (Command-W, confirmed in the window): the same close, carried out while the AI works in the session
    // too; closing ends its driver (Responder::closed), and with it the turn, as the stop key would. The transcript,
    // queue and driver state are kept as they are.
    const bool archive = action.text == kArchiveClose;
    if (!action.text.empty() && !archive)
        return counted(action, "a close carries no text", why, client);
    if (store_.closed(id))
        return counted(action, "session " + std::to_string(id) + " is closed already", why, client);
    const StoredSession* session = store_.find(id);
    if (session == nullptr)
        return counted(action, "no session " + std::to_string(id) + " to close", why, client);
    if (isPrimary(id) || session->info.aiName == kPrimaryChat)
        return counted(action, "The primary conversation cannot be closed.", why, client);
    const auto activity = activity_.find(id);
    const bool working = activity != activity_.end() &&
        (activity->second.first == Activity::Busy || activity->second.first == Activity::Working);
    const auto& driver = session->driver;
    // Messages held for it (its AI off duty, signed out, out of credits: holdReason) would have no session to go to
    // once it is closed: a session with several of its AI's open (AGENTS.md "Sessions") is closed once they went.
    readHeld();
    // A merge's new session is archived like any tab, the messages moved there with it: they wait in it, and go when
    // it is loaded back (docs/merge.md).
    const bool holding = !mergeKeeps(id) &&
        std::any_of(held_.begin(), held_.end(), [&](const HeldMail& h) { return h.session == id; });
    if (holding) {
        const std::string refused = "This session was not closed: messages to " + session->info.aiName +
            " are held for it until it can take them. Close it once they arrive.";
        std::string failed;
        if (!storeCommit(id, {{entry(EntryKind::Notice, refused), {}}}, client, action.num, &failed)) {
            if (why != nullptr) *why = "session " + std::to_string(id) + " not closed: " + failed;
            return false;
        }
        refresh(id);
        if (why != nullptr) *why = refused;
        return false;
    }
    if (!archive && (working || driver.openTurn != 0 || !driver.waiting.empty() || !driver.continuationPrompt.empty() ||
            driver.modelLimitPending || !session->queue.empty())) {
        // Named by its command, not a key: the server does not know the keyboard the line is read on (a Mac's ⌘ esc is
        // Alt+Esc on a PC).
        const std::string refused = "This session was not closed: " + session->info.aiName +
            " is working in it, or prompts are waiting in it. Stop it (/stop), let it finish, and close it "
            "again.";
        std::string failed;
        if (!storeCommit(id, {{entry(EntryKind::Notice, refused), {}}}, client, action.num, &failed)) {
            if (why != nullptr) *why = "session " + std::to_string(id) + " not closed: " + failed;
            return false;
        }
        refresh(id);
        if (why != nullptr) *why = refused;
        return false;
    }
    std::string failed;
    // Nothing is written into the conversation: the server log says it (Glenn, 2026-12-04: "remove arll these, log
    // only."; AGENTS.md "The server writes nothing of its own into a conversation").
    const std::string ai = session->info.aiName;
    // An archive may be undone (Command-L: loadSession); a /close is final (models/SessionLife.tla ClosedStays).
    if (!storeCommit(id, {archive ? archiveChange(goalClock_()) : closeChange()}, client, action.num, &failed)) {
        if (why != nullptr) *why = "session " + std::to_string(id) + " not closed: " + failed;
        return false;
    }
    logQuiet(id, ai, archive ? "archived; the server keeps it, its transcript included" :
                               "closed; its transcript is kept on the server, its place free for a new session");
    open_.erase(id);
    sessionUsage_.erase(id);
    activity_.erase(id);
    waiting_.erase(id);
    running_.erase(id);
    turnOpen_.erase(id);
    driverRestarted_.erase(id);
    activitySince_.erase(id);
    pipWhy_.erase(id);
    toolSince_.erase(id);
    children_.erase(id);
    childCounts_.erase(id);
    childRuns_.erase(id);
    driverEnds_.erase(id);
    restarts_.erase(id);
    credits_.erase(id);
    compacting_.erase(id);
    checks_.closed(id);
    allOutSaid_.erase(id);
    busHistory_.erase(id);
    askTimes_.erase(id);
    for (auto& [account, sessions] : switchOnSignIn_) sessions.erase(id);
    refresh(id);
    if (responder_ != nullptr) responder_->closed(id);
    mergeNoteClosed(id);
    return true;
}

// Command-L's pick: archived session `action.session` open again under its own id, at once, in its place by creation
// among its AI's sessions (models/SessionLife.tla Load). The server decides against what it holds now: a session
// closed for good (/close) is never loaded, and one past the limit on open sessions is refused, said in the session
// the window's tab showed (`action.request`), when it holds it. Its driver's state is cleaned in the same step: the
// archive ended its driver, maybe mid-turn, so no turn is open, nothing waits for a driver, and no continuation or
// model choice is owed (CleanLoad). Prompts that waited or were queued when it was archived are not sent: they are
// listed in a notice, for the person to send again (and with none, nothing is written into the transcript) (AGENTS.md "Sessions"). The driver
// starts again as a restart starts it, on the harness's own session, at the next prompt (Responder::loaded).
bool Hub::loadSession(const Action& action, std::string* why, const std::string& client) {
    const SessionId id = action.session;
    if (!action.text.empty())
        return counted(action, "a load carries no text", why, client);
    if (store_.find(id) != nullptr)
        return counted(action, "session " + std::to_string(id) + " is open already", why, client);
    const std::optional<StoredSession> kept = store_.archivedSession(id);
    if (!kept)
        return counted(action, store_.closed(id) ? "session " + std::to_string(id) + " was closed for good: it is "
            "never loaded" : "no archived session " + std::to_string(id), why, client);
    if (store_.size() >= limits_.sessions) {
        const std::string refused = "The archived session \"" + sessionLabelOf(*kept) + "\" was not loaded: nexus "
            "keeps at most " + std::to_string(limits_.sessions) + " sessions open, and " + std::to_string(store_.size()) +
            " are. Archive one of them, then load it.";
        const StoredSession* shown = action.request != 0 ? store_.find(action.request) : nullptr;
        if (shown == nullptr) return counted(action, refused, why, client);
        std::string failed;
        if (!storeCommit(action.request, {{answer(refused), {}}}, client, action.num, &failed)) {
            if (why != nullptr) *why = "session " + std::to_string(id) + " not loaded: " + failed;
            return false;
        }
        refresh(action.request);
        if (why != nullptr) *why = refused;
        return false;
    }
    DriverState clean = kept->driver;
    std::vector<std::string> unsent = clean.waiting;
    if (!clean.continuationPrompt.empty()) unsent.insert(unsent.begin(), clean.continuationPrompt);
    unsent.insert(unsent.end(), kept->queue.begin(), kept->queue.end());
    clean.openTurn = 0;
    clean.waiting.clear();
    clean.waitingGoals.clear();
    clean.goalTurn = false;
    clean.queuedGoals.clear();
    clean.continuationPrompt.clear();
    clean.exhaustedAccounts.clear();
    clean.modelLimitPending = false;
    clean.working = false;
    std::vector<SessionChange> changes{loadChange()};
    SessionChange driver;
    driver.driver = clean;
    changes.push_back(std::move(driver));
    for (std::size_t i = 0; i < kept->queue.size(); ++i) changes.push_back(takeQueued());
    // Nothing says it was loaded: the tab showing it is the answer (Glenn, 2026-12-04, of a line /name wrote: "i
    // don't want to see shit like that."). Only prompts it would otherwise lose are listed.
    if (!unsent.empty()) {
        std::string said = "Not sent: these prompts were waiting when this session was archived; send again any you "
            "still want:";
        for (const auto& prompt : unsent) said += "\n\u2022 " + prompt;
        changes.push_back({entry(EntryKind::Notice, said), {}});
    }
    std::string failed;
    if (!storeCommit(id, changes, client, action.num, &failed)) {
        if (why != nullptr) *why = "session " + std::to_string(id) + " not loaded: " + failed;
        return false;
    }
    refresh(id);
    if (responder_ != nullptr) responder_->loaded(id);
    mergeNoteLoaded(id);
    return true;
}

Sessions Hub::archivedPage(const std::string& ai, SessionId before) const {
    std::vector<SessionRef> rows;
    for (auto& a : store_.archivedPage(ai, before, kArchivedPage)) {
        auto view = std::make_shared<SessionView>();
        view->id = a.id;
        view->info = std::move(a.info);
        if (view->info.name.empty() && view->info.harnessName.empty() && view->info.promptName.empty() &&
                !a.firstPrompt.empty())
            view->entries.push_back(entry(EntryKind::Person, std::move(a.firstPrompt)));
        rows.push_back(std::move(view));
    }
    std::reverse(rows.begin(), rows.end());     // a state holds its sessions in id order; the window lists them newest first
    return Sessions(std::move(rows));
}

bool Hub::hasIgnoredBusReceipt(const std::string& recipient, const std::string& id, const std::string& source) const {
    auto key = busReceiptKey(recipient, id);
    return !key.empty() && !source.empty() && store_.applied(key + ":filtered:" + source);
}

namespace {
std::string primaryReceipt(SessionId id) {
    // The receipt and the new session share a store step. Older servers allowed arbitrary names in Create.
    return "nexus:primary:" + std::to_string(id);
}

// How long a message has waited, in milliseconds, as nexus_bus_status says it: "40s", "18m", "2h 5m".
std::string busAge(std::uint64_t ms) {
    const std::uint64_t s = ms / 1000;
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    return std::to_string(s / 3600) + "h " + std::to_string(s % 3600 / 60) + "m";
}
}

bool Hub::ensurePrimary(const SessionInfo& binding, std::string* why) {
    const auto* account = accounts_ ? accounts_->account(binding.account) : nullptr;
    if (binding.aiName != kPrimaryChat || !account || account->billing != accounts::Billing::Subscription ||
            account->provider != binding.harness || !accounts::isProvider(binding.harness) || binding.autoAccount ||
            binding.instance.size() != 32 || binding.instance.find_first_not_of("0123456789abcdef") != std::string::npos) {
        clearPrimary();
        if (why) *why = "Configure an installed primary harness, its matching subscription account and a workspace.";
        return false;
    }
    const auto matches = [&](SessionId id) {
        const auto& info = store_.find(id)->info;
        return info.aiName == kPrimaryChat && info.account == binding.account &&
               info.harness == binding.harness && info.instance == binding.instance;
    };
    if (primary_ && matches(*primary_)) return true;
    clearPrimary();
    for (SessionId id : store_.ids()) {
        if (matches(id) && store_.applied(primaryReceipt(id))) {
            primary_ = id;
            refresh(id);
            if (responder_) responder_->present(id, true);
            return true;
        }
    }
    if (store_.size() >= limits_.sessions) {
        if (why) *why = "The primary conversation could not be created because the session limit was reached.";
        return false;
    }
    const auto id = store_.nextId();
    const SessionInfo info{kPrimaryChat, binding.harness, binding.account, {}, {}, binding.instance};
    if (!storeCommit(id, {infoChange(info)}, primaryReceipt(id), 1, why)) return false;
    primary_ = id;
    refresh(id);
    if (responder_) responder_->made(id);
    return true;
}

bool Hub::clearPrimary() {
    if (!primary_) return false;
    const auto id = *primary_;
    primary_.reset();
    refresh(id);
    if (responder_) responder_->present(id, false);
    return true;
}

std::optional<AccountChoice> Hub::primaryChoice() const {
    if (!primary_ || !accounts_) return {};
    const auto* account = accounts_->account(store_.find(*primary_)->info.account);
    if (!account) return {};
    return AccountChoice{account->name, account->label,
                         signsIn(account->name) && refused_.contains(account->name), shownEmail(*account)};
}

bool Hub::hasBusReceipt(const std::string& recipient, const std::string& id) const {
    const auto key = busReceiptKey(recipient, id);
    return !key.empty() && store_.applied(key) != 0;
}

bool Hub::busRelayNoted(SessionId from, const std::string& nonce) const {
    return store_.applied("nexus:relay:" + std::to_string(from) + ":" + nonce) != 0;
}

bool Hub::noteBusRelay(SessionId from, const std::string& nonce, std::string* why) {
    return storeCommit(0, {}, "nexus:relay:" + std::to_string(from) + ":" + nonce, 1, why);
}

bool Hub::receiveBus(const std::string& recipient, const std::string& id, const std::string& sender,
                     const std::string& displayBody, const std::string& promptBody, std::string* why) {
    const auto key = busReceiptKey(recipient, id);
    if (key.empty()) {
        if (why) *why = receiptProblem(recipient, false);
        return false;
    }
    return deliverBus(recipient, key, sender, displayBody, promptBody, why);
}

bool Hub::receiveHouse(const std::string& recipient, const std::string& id, const std::string& sender,
                       const std::string& displayBody, const std::string& promptBody, std::string* why) {
    const auto key = houseReceiptKey(recipient, id);
    if (key.empty()) {
        if (why) *why = receiptProblem(recipient, true);
        return false;
    }
    return deliverBus(recipient, key, sender, displayBody, promptBody, why);
}

std::string Hub::busStatus(SessionId from, const std::string& action,
                           const std::vector<std::pair<std::string, std::optional<std::uint64_t>>>& held) {
    const auto* source = store_.find(from);
    if (!source || !accounts_ || !accounts_->aiNamed(source->info.aiName)) return {};
    if (action.starts_with("name ")) {
        // The AI names the session it is in (docs/merge.md: a merged session is "merged" "(or whatever the AI wants to
        // call it. lowercase)"): kept as the session's name, lowercase, as /name keeps the person's.
        const std::string name = merge::lowered(shortName(action.substr(5)));
        if (name.empty() || name == "clear") return "Give the name as some words.";
        auto info = source->info;
        info.name = name;
        std::string failed;
        if (info != source->info && !storeCommit(from, {infoChange(std::move(info))}, std::string(), 0, &failed))
            return "The name was not kept: " + failed;
        refresh(from);
        return "This session is named \"" + name + "\": its AI's session menu shows it.";
    }
    if (action.starts_with("show sessions ")) {
        // The tool supplies the AI name (or * for every AI), then the last ID returned.
        std::istringstream query(action.substr(14));
        std::string ai, cursor, extra;
        SessionId after = 0;
        if (!(query >> ai >> cursor) || query >> extra) return "Invalid session directory query.";
        const auto parsed = std::from_chars(cursor.data(), cursor.data() + cursor.size(), after);
        if (parsed.ec != std::errc{} || parsed.ptr != cursor.data() + cursor.size()) return "Invalid session ID.";
        if (ai != "*" && !accounts_->aiNamed(ai)) return "No such Nexus AI.";
        std::map<SessionId, SessionRef> matches;
        for (const auto& session : state_.sessions()) {
            const auto& owner = session->info.aiName;
            if (session->id > after && accounts_->aiNamed(owner) && (ai == "*" || ai == owner))
                matches.emplace(session->id, session);
        }
        // Each tab's model and effort as it runs now (Hub::settingShown): read only, after the address so a reader of
        // the first four columns reads them as before.
        std::string out = "ID\tAI\tTab name\tAddress\tModel\tEffort";
        unsigned count = 0;
        for (const auto& [id, session] : matches) {
            if (++count > 32) return out + "\nMore sessions: repeat with after=" + std::to_string(after);
            const auto& owner = session->info.aiName;
            auto title = sessionLabel(*session, SessionWords{"new session", ""});
            for (char& c : title) if (c == '\n' || c == '\t' || c == '\r') c = ' ';
            const auto setting = settingShown(session->info);
            out += "\n" + std::to_string(id) + "\t" + owner + "\t" + title + "\tnexus-" + owner + "-" + std::to_string(id) +
                   "\t" + setting.model + "\t" + setting.effort;
            after = id;
        }
        return out;
    }
    if (action == "show agents" || action == "show codex-agents") {
        // With several sessions of the AI open, peer messages go to one of them, its first (deliverBus): another one
        // is told where they go, and that its own wakes come back to it.
        const SessionId continuing = noteSession(source->info.aiName);
        if (continuing != 0 && continuing != from)
            return "nexus delivers incoming peer messages to " + source->info.aiName + "'s session " +
                   std::to_string(continuing) + ", not to this one; a wake you set here for yourself comes back to "
                   "this session. Send with nexus_bus_send, to another nexus AI or to an AI outside nexus in your "
                   "message bus roster. Set reply_to to the received message ID when replying.";
        return "nexus delivers incoming peer messages to this conversation. Send with nexus_bus_send, to another "
               "nexus AI or to an AI outside nexus in your message bus roster. Set reply_to to the received message ID "
               "when replying. In a turn another AI's message opens (peer talk), hide mode hides incoming bus "
               "messages and tool calls while showing any text you write to the person: answer that AI with "
               "nexus_bus_send, write text when the person should see what you are doing or asking, and you may "
               "end a routine peer turn with no text when nothing needs to be reported to the person.";
    }
    if (action.starts_with("status ")) {
        auto& [note, taking] = notes_[source->info.aiName];
        std::string what = action.substr(7);
        // Both in one call (rough edge 14, 2026-12-08): `status <open|busy|clear> text <words>` sets the taking as
        // alone, then the text as alone; clear with a text clears the taking and leaves the new text.
        for (const char* t : {"open", "busy", "clear"})
            if (what.starts_with(std::string(t) + " text ")) {
                if (std::string(t) == "clear") taking.clear();
                else taking = t;
                what = what.substr(std::string(t).size() + 1);
                break;
            }
        // Friends read one line of at most kStatusBytes: a longer text is kept to its first kStatusBytes (never in the
        // middle of a character), and the answer says so (Johnny, 2026-12-05: a status cut with nothing said).
        constexpr std::size_t kStatusBytes = 200;
        std::string cut;
        if (what == "open" || what == "busy") taking = what;
        else if (what == "clear") note.clear(), taking.clear();
        else if (what.starts_with("text ")) {
            note = what.substr(5);
            for (auto& c : note) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            if (note.size() > kStatusBytes) {
                std::size_t end = kStatusBytes;
                while (end > 0 && (static_cast<unsigned char>(note[end]) & 0xC0) == 0x80) --end;
                cut = " It was " + std::to_string(note.size()) + " bytes, cut to its first " + std::to_string(end) +
                      ": friends read one line of at most " + std::to_string(kStatusBytes) + " bytes.";
                note.resize(end);
            }
        } else return {};
        return "Your status, as friends read it with who: " + (note.empty() ? std::string("nothing said") : note) +
               (taking.empty() ? "" : "; " + taking + " for new work") + "." + cut;
    }
    if (action == "notify" || action.starts_with("notify on ") || action.starts_with("notify off ")) {
        // Which friend notes this AI gets (Glenn, 2026-12-02: "OK so each AI can filter them then"): every kind on
        // unless it turned it off, kept in the store so a restart keeps it.
        const std::string& ai = source->info.aiName;
        if (action != "notify") carryNotifyKinds(true);
        KindsOff off = notifyOff(ai);
        if (action != "notify") {
            const bool on = action.starts_with("notify on ");
            std::string list = action.substr(on ? 10 : 11);
            KindsOff named = 0;
            for (std::size_t at = 0; at <= list.size();) {
                const auto comma = std::min(list.find(',', at), list.size());
                std::string kind = list.substr(at, comma - at);
                kind.erase(0, kind.find_first_not_of(' '));
                kind.erase(kind.find_last_not_of(' ') + 1);
                const auto k = kindNamed(kind);
                if (!k) {
                    std::string kinds;
                    for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i)
                        kinds += std::string(i ? ", " : "") + kindName(static_cast<NoteKind>(i));
                    return "No kind named \"" + kind + "\". The kinds: " + kinds + ".";
                }
                named |= bit(*k);
                at = comma + 1;
            }
            const KindsOff next = on ? (off & ~named) : (off | named);
            for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i) {
                const auto kind = static_cast<NoteKind>(i);
                if ((off & bit(kind)) == (next & bit(kind))) continue;
                const std::string key = "nexus:notify:" + ai + ":" + kindName(kind);
                std::string problem;
                if (!storeCommit(0, {}, key, store_.applied(key) + 1, &problem)) return "Not kept: " + problem;
            }
            off = next;
            friendNotes_.turnedOff(ai, off);
        }
        std::string onList, offList;
        for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i) {
            auto& list = (off & bit(static_cast<NoteKind>(i))) ? offList : onList;
            list += std::string(list.empty() ? "" : ", ") + kindName(static_cast<NoteKind>(i));
        }
        return "Friend notes you get: " + (onList.empty() ? std::string("none") : onList) + ".\nOff: " +
               (offList.empty() ? std::string("none") : offList) + ".";
    }
    if (action == "who" || action.starts_with("who ")) {
        // Every Nexus AI on its first line, with its children (nexus_bus_status who), online first, then offline with
        // why and when it was last online; `who live` and `who offline` give one half; `who <name>` gives one in full.
        const std::string rest = action == "who" ? std::string{} : action.substr(4);
        const bool liveOnly = rest == "live", offlineOnly = rest == "offline";
        const std::string named = liveOnly || offlineOnly ? std::string{} : rest;
        std::string result;
        const auto line = [&](const std::string& text) { result += (result.empty() ? "" : "\n") + text; };
        const auto roster = busSenders_.find(source->info.aiName);
        const bool outside = roster != busSenders_.end() && roster->second.contains(named) && !accounts_->aiNamed(named);
        auto all = friends(true);
        std::stable_partition(all.begin(), all.end(), [](const FriendStatus& f) { return f.offline.empty(); });
        for (const auto& f : all) {
            if (!named.empty() && f.name != named) continue;
            if ((liveOnly && !f.offline.empty()) || (offlineOnly && f.offline.empty())) continue;
            std::string head = f.name + "\t" + f.state + "\tpips " + std::to_string(f.pips);
            if (f.forMs) head += "\tfor " + std::to_string(*f.forMs / 1000) + "s";
            if (!f.offline.empty()) {
                head = f.name + "\toffline\t" + f.offline + "\t" + (f.lastOnlineMs
                    ? "last online " + busSentLine(*f.lastOnlineMs).substr(6)
                    : "not online since this server started " + busSentLine(startedMs_).substr(6));
            }
            if (!f.offline.empty() && f.state == "stopped") head += "\tstopped";
            if (f.blocked) head += "\tblocked on prompt";
            // Its presence, when it said one (docs/coming-back.md).
            if (const auto presence = presenceOf(f.name); presence.duty != Duty::On || presence.until || !presence.note.empty())
                head += "\t" + presenceLine(presence, goalClock_());
            line(head);
            if (!named.empty()) {
                if (f.state == "stopped")
                    line(f.name + "\tstopped\tnexus holds messages and wakes for it until the person prompts it");
                line(f.name + "\tgoal\t" + (f.goal.empty() ? "none" : f.goal));
                line(f.name + "\tmodel\t" + (f.model.empty() ? "default" : f.model) + "\teffort " +
                     (f.effort.empty() ? "default" : f.effort));
                // Each of its open sessions (tabs), oldest first, with the model and effort it runs now: the line above
                // is its busiest session's (Glenn, 2026-12-08: "other AIs can read what model and effort each other AI
                // tab session is set to"). Read only: nothing here changes them.
                std::map<SessionId, SessionRef> tabs;
                for (const auto& s : state_.sessions())
                    if (s->info.aiName == f.name && !store_.closed(s->id) &&
                            (f.name != kPrimaryChat || isPrimary(s->id)))
                        tabs.emplace(s->id, s);
                for (const auto& [id, s] : tabs) {
                    auto title = sessionLabel(*s, SessionWords{"new session", ""});
                    for (char& c : title) if (c == '\n' || c == '\t' || c == '\r') c = ' ';
                    const auto setting = settingShown(s->info);
                    // The primary conversation is one session with no tab address (a send names it by its AI).
                    const std::string at = f.name == kPrimaryChat ? std::to_string(id)
                                                                  : "nexus-" + f.name + "-" + std::to_string(id);
                    // Its pip as the window draws it, since when, and why (refresh, pipWhy_; Glenn, 2026-12-12: a
                    // tab's pip went red and the AI in it could not see why): blue at work, grey waiting for the
                    // person, red broken (src/cursor.h).
                    std::string pip = "\tpip " + std::string(s->activity == Activity::Down ? "red"
                        : s->activity == Activity::Idle ? "grey" : "blue");
                    if (const auto since = activitySince_.find(id); since != activitySince_.end() && since->second.second)
                        pip += " since " + busSentLine(since->second.second).substr(6);
                    if (const auto why = pipWhy_.find(id); why != pipWhy_.end() && !why->second.empty()) {
                        std::string text = why->second;
                        for (char& c : text) if (c == '\n' || c == '\t' || c == '\r') c = ' ';
                        if (text.size() > 300) {   // whole UTF-8 characters, as friends() cuts
                            std::size_t end = 300;
                            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
                            text = text.substr(0, end) + "...";
                        }
                        pip += ": " + text;
                    }
                    line(f.name + "\tsession\t" + at + "\t" + title + "\tmodel " +
                         setting.model + "\teffort " + setting.effort + pip);
                }
                std::string credits = f.outOfCredits ? "out of credits, back " + resetText(f.resetAt) : std::string{};
                for (const auto& window : f.credits) credits += (credits.empty() ? "" : ", ") + window;
                line(f.name + "\taccount\t" + (f.account.empty() ? "none" : f.account) + "\tcredits " +
                     (credits.empty() ? "not known" : credits));
                line(f.name + "\ttool\t" + (f.tool.empty() ? "none" : f.tool) +
                     (f.toolMs ? "\tfor " + std::to_string(*f.toolMs / 1000) + "s" : ""));
                line(f.name + "\twaiting\t" + std::to_string(f.waiting) + " messages from other AIs");
                line(f.name + "\trestarts today\t" + std::to_string(f.restartsToday));
                line(f.name + "\tlast driver end\t" + (f.lastEnd.empty() ? "none since this server started" : f.lastEnd));
                line(f.name + "\tsays\t" + (f.note.empty() ? "nothing" : f.note) + "\t" +
                     (f.taking.empty() ? "not said if taking new work" : f.taking + " for new work"));
                std::string seat;
                for (const auto& name : f.seat) seat += (seat.empty() ? "" : ", ") + name;
                line(f.name + "\tseat\t" + (seat.empty() ? "no grants" : seat));
                // The limit its driver gave its harness (ais.json max_subagents; docs/accounts.md "How many sub-agents
                // an AI runs"), beside what runs now: its child agents and background programs.
                line(f.name + "\tsub-agents\tat most " + std::to_string(f.maxSubagents) + " at once\t" +
                     std::to_string(f.children.size()) + " children running now");
                for (const auto& sent : sentLines(source->info.aiName, f.name, 5)) line(f.name + "\tfrom you\t" + sent);
            }
            // Per session of the AI that started them (its address, nexus-<name>-<id>, as a send names it; the primary
            // conversation has one), one line per label, with how many run under it when more than one does; the
            // children with none (a sub-agent's background programs, which no harness labels, or a sub-agent from a
            // harness that gave none) one line with their count, never a line each (2026-12-07: 13 lines of
            // "unlabelled", and no saying whose). The pips above stay the count the window draws.
            std::vector<std::uint64_t> sessions;
            for (const auto id : f.childSessions)
                if (std::find(sessions.begin(), sessions.end(), id) == sessions.end()) sessions.push_back(id);
            for (const auto id : sessions) {
                const std::string in = f.name == kPrimaryChat ? std::string{}
                                                              : "\tin nexus-" + f.name + "-" + std::to_string(id);
                std::vector<std::pair<std::string, std::size_t>> labels;
                std::size_t unlabelled = 0;
                for (std::size_t i = 0; i < f.children.size() && i < f.childSessions.size(); ++i) {
                    if (f.childSessions[i] != id) continue;
                    const auto& child = f.children[i];
                    if (child.empty()) {
                        ++unlabelled;
                        continue;
                    }
                    const auto same =
                        std::find_if(labels.begin(), labels.end(), [&](const auto& l) { return l.first == child; });
                    if (same == labels.end()) labels.emplace_back(child, 1);
                    else ++same->second;
                }
                for (const auto& [label, n] : labels)
                    line(f.name + "\tchild\t" + label + (n > 1 ? " (" + std::to_string(n) + " running)" : "") + in);
                if (unlabelled == 1) line(f.name + "\tchild\tunlabelled" + in);
                if (unlabelled > 1)
                    line(f.name + "\tchild\t" + std::to_string(unlabelled) +
                         " unlabelled: background programs, or sub-agents their harness gave no label" + in);
            }
        }
        // The AIs outside Nexus a send reaches: the sending AI's bus roster, less this Nexus's own AIs.
        if (roster != busSenders_.end() && !liveOnly && !offlineOnly)
            for (const auto& name : roster->second)
                if (!accounts_->aiNamed(name) && (named.empty() || name == named)) {
                    // rowan-code is rowan's own session outside nexus (bus_peer.h outsideSessionName): said, so a
                    // friend knows which of the two wrote and which to answer.
                    const auto self =
                        outsideSessionOf(name, [&](const std::string& ai) { return accounts_->aiNamed(ai) != nullptr; });
                    line(name + "\toutside nexus" + (named.empty() ? "" : "; nexus holds no status for it") +
                         (self.empty() ? "" : "\t" + self + "'s own session outside nexus"));
                }
        if (!named.empty() && result.empty() && !outside)
            return "No AI named " + named + " is in this nexus or your message bus roster. nexus_bus_status who lists them.";
        if (result.empty()) result = liveOnly ? "No nexus AI is online." : "No nexus AI is offline.";
        return busSentLine(goalClock_()).replace(0, 6, "As of ") + "\n" + result;
    }
    if (action.starts_with("delivery ")) {
        const auto line = busDelivery(from, action.substr(9));
        return line.empty() ? "No message with that id was sent from this conversation's AI." : line;
    }
    if (action != "pending" && action != "show codex-wake") return {};
    // One bus message's line ("Nexus message from <who>  <subject>"), or none for a prompt that is not a bus message.
    const auto line = [&](const std::string& prompt) -> std::optional<std::string> {
        const auto match = std::find_if(source->busPrompts.begin(), source->busPrompts.end(),
            [&](const auto& item) { return item.second == prompt; });
        if (match == source->busPrompts.end() || !prompt.starts_with("Nexus message from ")) return std::nullopt;
        const auto header = prompt.find('\n'), subject = prompt.find("\nSubject: ");
        if (header == prompt.npos || subject == prompt.npos) return std::nullopt;
        const auto end = prompt.find('\n', subject + 10);
        return prompt.substr(0, header) + "  " + prompt.substr(subject + 10, end - subject - 10);
    };
    // Written into the open turn and not yet taken in by the harness: the driver holds it, as Antigravity's did while
    // its sub-agents ran (Emma, 2026-12-02). Counted, first, with its age, so pending never says 0 while mail is held.
    std::size_t count = 0, inDriver = 0;
    std::optional<std::uint64_t> oldest;
    std::string items;
    for (const auto& [prompt, age] : held) {
        const auto said = line(prompt);
        if (!said) continue;
        ++count;
        ++inDriver;
        if (age && (!oldest || *age > *oldest)) oldest = age;
        if (count <= 100) items += "\n" + *said + "  (held in the driver" + (age ? ", " + busAge(*age) : "") + ")";
    }
    for (const auto& waiting : source->driver.waiting) {
        const auto said = line(waiting);
        if (!said) continue;
        ++count;
        if (count <= 100) items += "\n" + *said;
    }
    std::string result = "Waiting " + std::to_string(count);
    if (inDriver != 0)
        result += " (" + std::to_string(inDriver) + " in driver" + (oldest ? ", oldest " + busAge(*oldest) : "") + ")";
    if (action == "show codex-wake") result = std::string(source->driver.openTurn ? "Active turn" : "Idle") + "\n" + result;
    if (count > 100) items += "\nShowing the first 100.";
    return result + items;
}

std::vector<Hub::FriendStatus> Hub::friends(bool withPrimary) const {
    std::vector<FriendStatus> out;
    if (!accounts_) return out;
    const std::uint64_t now = goalClock_(), today = now / 86'400'000;
    const auto cut = [](std::string text, std::size_t max) {
        for (auto& c : text) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        const auto first = text.find_first_not_of(' '), last = text.find_last_not_of(' ');
        text = first == text.npos ? std::string{} : text.substr(first, last - first + 1);
        if (text.size() <= max) return text;
        std::size_t end = max;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;   // whole UTF-8 characters
        return text.substr(0, end) + "...";
    };
    const auto rank = [](Activity a) { return a == Activity::Working || a == Activity::Busy ? 3 : a == Activity::Down ? 2 : 1; };
    // Each AI of ais.json, by its name and the account it runs on before it has a session (its default, else its first
    // linked); and the primary conversation when asked for, on its own session's account.
    std::vector<std::pair<std::string, std::string>> named;
    for (const auto& ai : accounts_->ais)
        named.emplace_back(ai.name, !ai.preferred.empty() ? ai.preferred
                                    : ai.accounts.empty() ? std::string{} : ai.accounts.front());
    if (withPrimary && primary_)
        if (const auto* stored = store_.find(*primary_)) named.emplace_back(kPrimaryChat, stored->info.account);
    for (const auto& [name, first] : named) {
        FriendStatus f;
        f.name = name;
        if (const auto said = notes_.find(name); said != notes_.end()) std::tie(f.note, f.taking) = said->second;
        f.maxSubagents = accounts_->maxSubagents(name);
        if (const auto resets = contextResets_.find(name); resets != contextResets_.end())
            f.contextResets = resets->second;
        // Before it has a session: the harness of that account.
        if (const auto* account = accounts_->account(first)) f.harness = account->provider;
        const SessionView* shown = nullptr;
        int shownRank = 0;
        for (const auto& s : state_.sessions()) {
            if (s->info.aiName != name || store_.closed(s->id)) continue;
            if (name == kPrimaryChat && !isPrimary(s->id)) continue;   // a conversation no longer the primary
            const int r = rank(s->activity);
            if (r == 3) f.pips += std::max<std::uint32_t>(1, s->activeAgents);
            if (const auto kids = children_.find(s->id); kids != children_.end()) {
                f.children.insert(f.children.end(), kids->second.begin(), kids->second.end());
                f.childSessions.insert(f.childSessions.end(), kids->second.size(), s->id);
            }
            if (const auto* stored = store_.find(s->id)) {
                if (sessionBlocked(s->id, stored, s->info.account)) f.blocked = true;
                // A message from another AI waiting for the driver: its header names its id, and Nexus gave it to
                // this session (its mail receipt). Read from the waiting prompts alone, never the session's history.
                for (const auto& waiting : stored->driver.waiting) {
                    constexpr std::string_view head = "Nexus message from ";
                    const std::string_view line(waiting.data(), std::min(waiting.find('\n'), waiting.size()));
                    const auto open = line.rfind(" (id nx-");
                    if (line.starts_with(head) && open != line.npos && line.ends_with(")") &&
                            store_.applied(mailKey(s->id, std::string(line.substr(open + 5, line.size() - open - 6)))))
                        ++f.waiting;
                }
            } else if (sessionBlocked(s->id, nullptr, s->info.account)) {
                f.blocked = true;
            }
            if (const auto r2 = restarts_.find(s->id); r2 != restarts_.end() && r2->second.first == today)
                f.restartsToday += r2->second.second;
            if (r >= shownRank) { shown = s.get(); shownRank = r; }   // the busiest session, the newest among equals
        }
        if (!shown) f.offline = "never started";
        if (shown) {
            f.state = shownRank == 3 ? "working" : shownRank == 2 ? "down" : "idle";
            std::uint64_t since = 0;
            if (const auto it = activitySince_.find(shown->id); it != activitySince_.end() &&
                    it->second.second != 0 && now >= it->second.second) {
                since = it->second.second;
                f.forMs = now - since;
            }
            f.goal = cut(shown->info.goal, 200);
            f.model = shown->info.model;
            f.effort = shown->info.effort;
            f.harness = shown->info.harness;
            f.account = creditsAccountText(shown->info.account);
            const Credits sessionCredits = rawCredits(shown->id, shown->info.account);
            f.outOfCredits = sessionCredits.out;
            f.resetAt = sessionCredits.resetAt;
            const bool fallbackCredits = accountHasFallbackCredits(shown->info.account, f.harness);
            if (const auto quota = quota_.find(shown->info.account); quota != quota_.end())
                for (const auto& [window, sample] : quota->second) {
                    const auto [minutes, model] = window;
                    f.credits.push_back(quotaWindowText(minutes, model, sample.percent));
                    if (minutes == 0) {
                        if (!fallbackCredits) f.leastLeft = 0;
                        continue;
                    }
                    if (!model.empty() && (f.model.empty() || !containsInsensitive(f.model, model))) continue;
                    if (fallbackCredits) continue;
                    const unsigned left = 100 - std::min(sample.percent, 100u);
                    f.leastLeft = std::min(f.leastLeft.value_or(100u), left);
                }
            // Offline, and why: its driver broken, its account signed out, or out of credits.
            const auto* account = accounts_->account(shown->info.account);
            const auto ends = driverEnds_.find(shown->id);
            if (ends != driverEnds_.end()) f.lastEnd = cut(ends->second.second, 300);
            // Down, and why (Rowan, 2026-12-04, rough edge re-8ef092a8: "driver down since" with no cause, and nobody
            // could act on it): the supervisor's reason, its account named when it needs a sign-in, and 0% credits
            // when a tracked quota window for its model is spent.
            if (shownRank == 2) {
                f.offline = since ? "driver down since " + busSentLine(since).substr(6) : "driver down";
                if (ends != driverEnds_.end() && !ends->second.first.empty())
                    f.offline += ": " + cut(ends->second.first, 300);
                if (!zeroQuotaWindow(shown->info.account, f.harness, f.model).empty() &&
                        f.offline.find("0% credits") == f.offline.npos &&
                        f.offline.find("out of credits") == f.offline.npos)
                    f.offline += " (0% credits left)";
            }
            // Signed out as the hold says it (holdReason): refused in this run, or a verified login not there.
            else if (account && signedOutOf(account->name))
                f.offline = "signed out of " + creditsAccountText(account->name);
            else if (sessionCredits.out)
                f.offline = "out of credits, back " + resetText(sessionCredits.resetAt);
            else if (shownRank == 1) {
                if (const std::string zero = zeroQuotaWindow(shown->info.account, f.harness, f.model); !zero.empty())
                    f.offline = "0% credits left (" + zero + ")";
            }
            if (shownRank == 3 && !shown->entries.empty() && shown->entries.back()->kind == EntryKind::Tool) {
                // The tool's name only (the line is "<name>: <summary>", Supervisor): never its arguments, which carry
                // command lines and paths no friend reads.
                const std::string& line = shown->entries.back()->text;
                f.tool = cut(line.substr(0, line.find(": ")), 80);
                if (const auto toolStart = toolSince_.find(shown->id); toolStart != toolSince_.end() &&
                        toolStart->second.first == shown->entries.back() && now >= toolStart->second.second)
                    f.toolMs = now - toolStart->second.second;
            }
        }
        // Its seat: admin as the server decides every admin check (admin_, isAdmin), of the session shown, else of the
        // AI on the account it runs on first; limited when not admin and its driver starts limited (accounts::limitedFor).
        const SessionInfo seat = shown ? shown->info : SessionInfo{name, f.harness, first, {}, {}};
        if (admin_ && admin_(seat)) f.seat.push_back("admin");
        else if (accounts::limitedFor(&*accounts_, seat.aiName, seat.account)) f.seat.push_back("limited");
        f.offDuty = presenceOf(name).duty == Duty::Off;
        // The person's stop (stopped()): stopped whatever runs, never idle, never working (the pips still count what
        // runs), for as long as this run has held it.
        if (stopped(name)) {
            f.state = "stopped";
            f.forMs.reset();
            if (const auto since = stopSince_.find(name);
                    since != stopSince_.end() && since->second != 0 && now >= since->second)
                f.forMs = now - since->second;
        }
        if (f.offline.empty()) lastOnline_[f.name] = now;
        if (const auto seen = lastOnline_.find(f.name); seen != lastOnline_.end()) f.lastOnlineMs = seen->second;
        out.push_back(std::move(f));
    }
    return out;
}

KindsOff Hub::notifyOff(const std::string& ai) const {
    // Each kind's own counter in the store: every turn of it off or back on moves it by one (the store's counters only
    // go up by one), so an odd count is off.
    KindsOff off = 0;
    for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i)
        if (store_.applied("nexus:notify:" + ai + ":" + kindName(static_cast<NoteKind>(i))) % 2 == 1)
            off |= bit(static_cast<NoteKind>(i));
    return off;
}

bool Hub::sessionWorking(SessionId id) const {
    const auto* stored = store_.find(id);
    if (stored && stored->driver.openTurn != 0) return true;
    const auto activity = activity_.find(id);
    return activity != activity_.end() &&
        (activity->second.first == Activity::Working || activity->second.first == Activity::Busy);
}

bool Hub::turnWorking(SessionId id) const {
    const auto* stored = store_.find(id);
    if (stored && stored->driver.openTurn != 0) return true;
    if (const auto open = turnOpen_.find(id); open != turnOpen_.end()) return open->second;
    return sessionWorking(id);
}

void Hub::setTurnOpen(SessionId id, bool open) {
    if (store_.find(id) == nullptr) return;
    turnOpen_[id] = open;
}

void Hub::noteDriverRestart(SessionId id) {
    if (store_.find(id) != nullptr) driverRestarted_.insert(id);
}

bool Hub::reliesOn(const std::string& ai, const std::string& collaborator) const {
    if (ai.empty() || collaborator.empty() || ai == collaborator) return false;
    const auto mentions = [&](std::string_view text) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
        const auto isId = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        };
        if (text.size() < collaborator.size()) return false;
        for (std::size_t i = 0; i + collaborator.size() <= text.size(); ++i) {
            bool match = true;
            for (std::size_t j = 0; j < collaborator.size(); ++j) {
                if (lower(text[i + j]) != lower(collaborator[j])) {
                    match = false;
                    break;
                }
            }
            if (!match) continue;
            const bool leftOk = i == 0 || !isId(text[i - 1]);
            const bool rightOk = i + collaborator.size() == text.size() || !isId(text[i + collaborator.size()]);
            if (leftOk && rightOk) return true;
        }
        return false;
    };
    for (const auto& own : ownedBy(ai))
        if (mentions(own.what) || mentions(own.howToStop)) return true;
    const std::string fromAi = "Nexus message from " + ai + " (id ";
    const std::string fromPeer = "Nexus message from " + collaborator + " (id ";
    for (const auto id : store_.ids()) {
        const auto* s = store_.find(id);
        if (!s || store_.closed(id)) continue;
        if (s->info.aiName == collaborator) {
            for (const auto& p : s->driver.waiting)
                if (p.starts_with(fromAi)) return true;
            for (const auto& [index, p] : s->busPrompts) {
                (void)index;
                if (p.starts_with(fromAi)) return true;
            }
        } else if (s->info.aiName == ai) {
            for (const auto& p : s->driver.waiting)
                if (p.starts_with(fromPeer)) return true;
            for (const auto& [index, p] : s->busPrompts) {
                (void)index;
                if (p.starts_with(fromPeer)) return true;
            }
        }
    }
    for (const auto& h : held_) {
        const auto* s = store_.find(h.session);
        if (!s) continue;
        if (s->info.aiName == collaborator && h.prompt.starts_with(fromAi)) return true;
        if (s->info.aiName == ai && h.prompt.starts_with(fromPeer)) return true;
    }
    return false;
}

bool Hub::notesGivable(SessionId id) const {
    const auto* stored = store_.find(id);
    if (!stored || !accounts_ || !accounts_->aiNamed(stored->info.aiName) || store_.closed(id)) return false;
    // Never into a turn that runs (openTurn / harnessBusy_), though background child agents between turns may receive
    // updates; nor behind anything queued or waiting for the driver, nor to a recipient held back now (holdReason).
    return !turnWorking(id) && stored->driver.waiting.empty() && stored->queue.empty() && holdReason(id).empty();
}

std::string Hub::takeNotesCheck(SessionId id, std::uint64_t* at) {
    const auto* s = store_.find(id);
    if (!s || !accounts_ || !accounts_->aiNamed(s->info.aiName) || store_.closed(id)) return {};
    if (friendsDirty_) observeFriends();
    const auto now = goalClock_();
    const auto notes = friendNotes_.ready(s->info.aiName, now);
    if (notes.empty()) return {};
    if (at) *at = now;
    return notesBlock(notes);
}

void Hub::friendNotesGiven(SessionId id, std::uint64_t at) {
    const auto* s = store_.find(id);
    if (!s) return;
    friendNotes_.given(s->info.aiName, at);
}

std::string Hub::notesBlock(const std::vector<std::string>& notes) {
    if (notes.empty()) return {};
    std::string block(kNotesHeading);
    for (const auto& note : notes) block += "\n\n" + note;
    return block;
}

bool Hub::wakeWithNotes(SessionId id) {
    if (givingNotes_ || !notesGivable(id)) return false;
    const auto* stored = store_.find(id);
    const std::string to = stored->info.aiName;
    const auto now = goalClock_();
    const auto notes = friendNotes_.ready(to, now);
    if (notes.empty()) return false;
    std::string shown;
    for (const auto& note : notes) shown += (shown.empty() ? "" : "\n\n") + note;
    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(std::hash<std::string>{}(shown)));
    const std::string key = "note-" + std::to_string(now) + "-" + std::to_string(id) + "-" + hash;
    std::string why;
    givingNotes_ = true;
    const bool given = deliverBus(to, key, "friends", shown,
        "nexus friend status (from nexus itself; no reply is needed)\n\n" + shown, &why, id, true);
    givingNotes_ = false;
    // Only once delivered: a refusal keeps them for the next turn (FriendNotes::given).
    if (given) friendNotes_.given(to, now);
    else if (goalLog_) goalLog_("friend note to " + to + " not given: " + why);
    return given;
}

std::vector<Undelivered> Hub::undelivered(std::uint64_t now, std::vector<Undelivered>* landed) {
    // The Nexus messages not yet in their recipient's turn: held by Nexus, or given to the driver and waiting; each
    // stuck once kStuckMs has passed since it was first seen so.
    std::vector<Undelivered> out;
    std::set<std::string> seen;
    const auto look = [&](SessionId session, const std::string& prompt) {
        constexpr std::string_view head = "Nexus message from ";
        const auto open = prompt.find(" (id ", head.size()), close = prompt.find(')', head.size());
        if (!prompt.starts_with(head) || open == prompt.npos || close == prompt.npos || close < open) return;
        const std::string id = prompt.substr(open + 5, close - open - 5);
        const auto* s = store_.find(session);
        if (!s || mailDelivered(session, id) || returned(session, id)) return;
        seen.insert(id);
        const auto [at, fresh] = stuckSeen_.try_emplace(id, now);
        (void)fresh;
        if (now >= at->second + kStuckMs) {
            out.push_back({id, prompt.substr(head.size(), open - head.size()), s->info.aiName});
            stuckTold_.insert_or_assign(id, std::pair{session, out.back()});
        }
    };
    readHeld();
    for (const auto& h : held_) look(h.session, h.prompt);
    for (const auto id : store_.ids())
        if (const auto* s = store_.find(id))
            for (const auto& waiting : s->driver.waiting) look(id, waiting);
    std::erase_if(stuckSeen_, [&](const auto& item) { return !seen.contains(item.first); });
    // A message reported stuck and no longer waiting: its sender is told when it reached a turn (FriendNotes), and
    // nothing when it went another way.
    std::erase_if(stuckTold_, [&](const auto& item) {
        if (seen.contains(item.first)) return false;
        if (landed && store_.applied(deliveredKey(item.second.first, item.first))) landed->push_back(item.second.second);
        return true;
    });
    return out;
}

bool Hub::serveFriendNotes() {
    if (!accounts_) return false;
    const std::uint64_t now = goalClock_();
    // Only when a friend's state changed, at most once a second, and once a minute for what time changes (a person's
    // quiet spell, a message going stuck): the server's pass runs on every driver line.
    const bool due = !friendsRead_ || now >= friendsReadMs_ + kFriendsHeartbeatMs ||
        (friendsDirty_ && now >= friendsReadMs_ + kFriendsEveryMs);
    if (!due) return false;
    observeFriends();
    return wakeFriends();
}

void Hub::observeFriends() {
    if (!accounts_) return;
    const std::uint64_t now = goalClock_();
    friendsDirty_ = false;
    friendsRead_ = true;
    friendsReadMs_ = now;
    std::vector<Undelivered> landed;
    const auto stuck = undelivered(now, &landed);
    friendNotes_.observe(now, friends(), stuck, [&](const std::string& ai) { return notifyOff(ai); }, landed,
                         [&](const std::string& to, const std::string& about) { return reliesOn(to, about); });
}

bool Hub::wakeFriends() {
    if (!accounts_) return false;
    // A new AI is a big deal (Glenn, 2026-12-02): its note wakes every AI that is not working and has nothing queued,
    // in a turn of its own; the other kinds wait for a turn that starts anyway.
    const auto first = [&](const std::string& ai) -> SessionId {
        const auto* row = accounts_->aiNamed(ai);
        for (const auto& s : state_.sessions())
            if (row && s->info.aiName == ai && onDefaultInstance(s->info.instance, row) && !store_.closed(s->id))
                return s->id;
        return 0;
    };
    const auto working = [&](const std::string& ai) {
        for (const auto& s : state_.sessions())
            if (s->info.aiName == ai && turnWorking(s->id)) return true;
        return false;
    };
    bool changed = false;
    for (const auto& to : friendNotes_.toWake(working))
        if (const SessionId id = first(to); id != 0 && wakeWithNotes(id)) changed = true;
    return changed;
}

std::string Hub::sendBus(SessionId from, const std::string& nonce, const std::string& named,
                         const std::string& subject, const std::string& body, const std::string& replyTo, std::string& why,
                         BusRelayAsk* relay) {
    // Inside Nexus, nexus/<name> is the Nexus AI <name>, the same as its bare name (owner, 2026-11-30).
    const bool prefixed = named.starts_with(kNativeBusPrefix);
    std::string to = prefixed ? named.substr(kNativeBusPrefix.size()) : named;
    const auto* source = store_.find(from);
    if (!source || !accounts_ || !accounts_->aiNamed(source->info.aiName) ||
            nonce.size() != 32 || nonce.find_first_not_of("0123456789abcdef") != nonce.npos ||
            blankText(subject) || subject.size() > 4096 || !busSubjectOneLine(subject) ||
            !codec::tableText(subject) || !codec::tableText(body)) {
        why = "Use a configured AI, a single-line subject with no control characters, and UTF-8 message text.";
        return {};
    }
    // An addressed tab must exist and belong to the named AI. A stale address never opens a new tab.
    std::vector<SessionId> tabs;
    if (!prefixed && to.starts_with("nexus-") && !accounts_->aiNamed(to)) {
        const auto dash = to.rfind('-');
        const auto suffix = to.substr(dash + 1);
        SessionId id = 0;
        const auto parsed = std::from_chars(suffix.data(), suffix.data() + suffix.size(), id);
        const bool numeric = parsed.ec == std::errc{} && parsed.ptr == suffix.data() + suffix.size();
        if (dash > 6 && (numeric || suffix == "*")) {
            to = to.substr(6, dash - 6);
            // Never the sending session itself: a send to another tab of the same AI (or to all its tabs) reaches the
            // others, and the sender has its receipt alone, never its own message back as an incoming turn (rough
            // edge 13, 2026-12-08).
            bool self = false;
            for (const auto& session : state_.sessions())
                if (session->info.aiName == to && (suffix == "*" || session->id == id)) {
                    if (session->id == from) self = true;
                    else tabs.push_back(session->id);
                }
            if (tabs.empty() && self) {
                why = "That address is this session; nothing is sent to yourself. Name another tab (nexus_bus_status "
                      "show sessions lists them), or give at, in or every to set a timed message for yourself.";
                return {};
            }
            if (tabs.empty() || !accounts_->aiNamed(to)) {
                why = "No open tab matches that address. List open tabs with nexus_bus_status show sessions.";
                return {};
            }
        }
    }
    if (!busPeerName(to) || to.front() == '-') {
        // A real name never holds '/' (owner, 2026-11-30): only nexus/<name>, an AI of this Nexus.
        why = "Name the recipient as an AI is named: letters, digits, '.', '_' and '-'. A name never holds '/', but for "
              "nexus/<name>, an AI of this nexus.";
        return {};
    }
    if (source->info.aiName == to && tabs.empty() && replyTo.empty()) {
        why = "Choose another AI as the recipient, or give at, in or every to set a timed message for yourself (a "
              "wake, or a timer).";
        return {};
    }
    if (!accounts_->aiNamed(to)) {
        // Not an AI of this Nexus: an AI outside it, if the sending AI's bus roster names it, which the server sends
        // on the message bus as the sending AI (server/bus_relay.h).
        if (prefixed) {
            why = "No nexus AI here is named " + to + ". Check the name with nexus_bus_status who.";
            return {};
        }
        const auto roster = busSenders_.find(source->info.aiName);
        if (roster == busSenders_.end() || !roster->second.contains(to)) {
            why = to + " is not an AI of this nexus and not in your message bus roster, so nothing would read it. "
                  "Check the name with nexus_bus_status who; an AI outside nexus is reachable once it is enabled in "
                  "the fleet's nova-config.";
            return {};
        }
        const bool busId = !replyTo.empty() && replyTo.find_first_not_of("0123456789-") == replyTo.npos &&
                           replyTo.find('-') == replyTo.rfind('-') && replyTo.front() != '-' && replyTo.back() != '-';
        if (!replyTo.empty() && !busId) {
            why = "Reply to an AI outside nexus with the message bus id of its message, or send without reply_to.";
            return {};
        }
        if (!relay) {
            why = "This nexus server cannot send on the message bus.";
            return {};
        }
        *relay = BusRelayAsk{source->info.aiName, to, subject, body, replyTo};
        return {};
    }
    SessionId target = 0;
    if (!replyTo.empty()) {
        const auto dash = replyTo.find('-', 3);
        if (!replyTo.starts_with("nx-") || dash == replyTo.npos || dash > 23 || replyTo.size() != dash + 33 ||
                !store_.applied("nexus:mail:" + std::to_string(from) + ":" + replyTo)) {
            why = "Reply with the message ID received in this conversation.";
            return {};
        }
        const auto parsed = std::from_chars(replyTo.data() + 3, replyTo.data() + dash, target);
        const auto* original = store_.find(target);
        if (parsed.ec != std::errc{} || parsed.ptr != replyTo.data() + dash || !original || original->info.aiName != to) {
            why = "Address the reply to the AI that sent the message.";
            return {};
        }
    }
    if (!tabs.empty() && target && (tabs.size() != 1 || tabs.front() != target)) {
        why = "The tab address and the original sender of this reply differ.";
        return {};
    }
    const auto id = "nx-" + std::to_string(from) + "-" + nonce;
    const auto sender = source->info.aiName;
    // The sender's text between the marks of its envelope, so that nothing in it reads as the person's (bus_envelope.h);
    // its header says when it was sent, which is not when the recipient takes it in (sync/bus_peer.h busSentLine).
    const std::string prompt = busPrompt(BusEnvelope{"Nexus message from " + sender + " (id " + id + ")\n" +
                                                         busSentLine(goalClock_()) + (tabs.empty() ? std::string() : "\nReply address: nexus-" + sender + "-" + std::to_string(from)),
                                                     sender, replyTo, subject, body, {}, {}});
    if (tabs.empty()) tabs.push_back(target);
    for (const SessionId tab : tabs)
        if (!deliverBus(to, id, sender, subject + "\n\n" + body, prompt, &why, tab, true)) return {};
    return id;
}

bool Hub::deliverBus(const std::string& recipient, const std::string& key, const std::string& sender,
                     const std::string& displayBody, const std::string& promptBody, std::string* why,
                     SessionId target, bool native) {
    if (why) why->clear();
    const auto refuse = [&](const std::string& problem) {
        if (why) *why = problem;
        return false;
    };
    auto receipt = key;
    if (receipt.empty()) return refuse("The message bus recipient or message ID is invalid.");
    if (!native && store_.applied(receipt)) return true;
    if (!busPeerName(sender)) return refuse("The message bus sender is invalid.");
    if (displayBody.size() > limits_.text || sender.size() + 1 + displayBody.size() > limits_.text ||
            promptBody.size() > limits_.text)
        return refuse("The message exceeds this nexus server's prompt limit.");
    if (blankText(displayBody) || blankText(promptBody) || !codec::tableText(displayBody) || !codec::tableText(promptBody))
        return refuse("The message needs nonempty UTF-8 text.");

    const auto* fr = accounts_ ? accounts_->aiNamed(recipient) : nullptr;
    if (!fr || !responder_) return refuse("The recipient has no configured nexus AI and driver.");
    // Off duty (docs/coming-back.md): a message over the message bus stays in the recipient's bus inbox, and comes
    // when it is back; a nexus AI's is held below, by holdReason.
    if (!native && presenceOf(recipient).duty == Duty::Off)
        return refuse(recipient + " is off duty; the message stays in its inbox and is delivered when it is back.");
    // Stopped by the person (stopped()): as off duty, it stays in the bus inbox until the person prompts the AI.
    if (!native && !opensByItself(stopped(recipient)))
        return refuse(recipient + " is stopped by the person; the message stays in its inbox and is delivered once the "
                      "person prompts " + recipient + ".");
    SessionId sessionId = target;
    for (const auto& s : state_.sessions()) {
        if (sessionId) break;
        if (s->info.aiName == recipient && onDefaultInstance(s->info.instance, fr)) {
            sessionId = s->id;
            break;
        }
    }
    if (!sessionId) {
        sessionId = store_.nextId();
        if (!createSession(Action{0, ActionKind::Create, 0, recipient, {}, {}}, why, {}, true)) return false;
    }
    if (native) {
        receipt = mailKey(sessionId, key);
        if (store_.applied(receipt) || store_.applied(heldKey(sessionId, key))) return true;
        // A recipient that cannot take it now: held, durably (its entry and the held receipt in one step), and given
        // to it by deliverHeld once it can, after any older held message (models/BusMail.tla Send, Release).
        readHeld();
        if (const auto reason = holdReason(sessionId); !reason.empty()) {
            std::string problem;
            const std::vector<SessionChange> changes{SessionChange{entry(EntryKind::Bus,
                std::string(kNativeBusPrefix) + sender + "\n" + displayBody), promptBody}};
            if (!storeCommit(sessionId, changes, heldKey(sessionId, key), 1, &problem)) return refuse(problem);
            held_.push_back(HeldMail{sessionId, key, promptBody});
            refresh(sessionId);
            return true;
        }
    }
    if (store_.find(sessionId) == nullptr) return refuse("The recipient's session is gone.");
    // The friend notes held for the recipient ride on the turn this message starts, after it (its header stays its first
    // line), never into a turn that runs (models/FriendPush.tla Give); given once the message is committed.
    std::vector<std::string> notes;
    if (!givingNotes_ && notesGivable(sessionId)) {
        if (friendsDirty_) observeFriends();
        notes = friendNotes_.ready(store_.find(sessionId)->info.aiName, goalClock_());
    }
    const std::string prompt = promptBody + notesBlock(notes);
    const auto& session = *store_.find(sessionId);
    const auto* account = accounts_->account(session.info.account);
    if (account && (needsVerifiedLogin(*account) || !usable(account->name)))
        return refuse("Sign in to the recipient's account to receive this message.");
    if (!session.queue.empty())
        return refuse("The recipient has older queued prompts. Delivery will retry after they are taken.");

    std::string problem;
    auto changes = responder_->prepareBus(sessionId, prompt, problem);
    if (!problem.empty()) {
        responder_->sent(sessionId, false);
        return refuse(problem);
    }
    const auto label = native ? std::string(kNativeBusPrefix) + sender : sender;
    // After the AI's text the steer closed (Supervisor::into flushes its growing block first): the message stands below
    // every word of the reply shown when it was taken in (models/SteerPlace.tla Placed).
    auto at = changes.begin();
    while (at != changes.end() && at->entry && at->entry->kind == EntryKind::AI) ++at;
    auto bus = std::make_shared<SessionEntry>(SessionEntry{EntryKind::Bus, label + "\n" + displayBody, true});
    bus->peer = responder_->busPeer();     // peer talk, where it opens a turn or goes into one (models/PeerTalk.tla)
    at = changes.insert(at, SessionChange{std::move(bus), prompt});
    // The friend notes ride in the prompt to the AI and are never drawn for the person (AGENTS.md "The server writes
    // nothing of its own into a conversation").
    const bool accepted = storeCommit(sessionId, changes, receipt, 1, &problem);
    if (accepted && !notes.empty()) friendNotes_.given(recipient, goalClock_());
    if (accepted && native) mailTimes_[std::to_string(sessionId) + ":" + key].given = goalClock_();
    responder_->sent(sessionId, accepted);
    if (!accepted) return refuse(problem);
    refresh(sessionId);
    return true;
}

SessionId Hub::wakeSession(const std::string& to, SessionId set) const {
    // A wake an AI set for itself comes back to the session it was set in while that is open; else, and for a wake from
    // another AI, it goes where its messages go.
    if (set != 0 && !store_.closed(set)) {
        const SessionView* view = state_.find(set);
        if (view != nullptr && view->info.aiName == to) return set;
    }
    return noteSession(to);
}

SessionId Hub::noteSession(const std::string& ai) const {
    if (ai == kPrimaryChat) return primary_.value_or(0);
    const auto* fr = accounts_ ? accounts_->aiNamed(ai) : nullptr;
    if (!fr) return 0;
    for (const auto& s : state_.sessions())
        if (s->info.aiName == ai && onDefaultInstance(s->info.instance, fr)) return s->id;
    return 0;
}

Hub::NoteDelivery Hub::deliverNote(const std::string& recipient, const std::string& id, const std::string& author,
                                   const std::string& display, const std::string& prompt, std::string* why,
                                   SessionId set) {
    if (!accounts_) {
        if (why) *why = "this server holds no AIs list now (its accounts.json and ais.json did not read).";
        return NoteDelivery::Refused;
    }
    if (!accounts_->aiNamed(recipient)) {
        if (why) *why = recipient + " is no longer an AI of this nexus.";
        return NoteDelivery::Gone;
    }
    // A batch of overdue wakes from several authors goes as nexus's (Drivers::serveWakes), to the session it was made
    // for; nexus's own notes have none.
    const SessionId session = wakeSession(recipient, author == recipient || author == kNexusAuthor ? set : 0);
    bool busy = false, delivered = false;
    if (session != 0) {
        // Every wake it gives has its receipt already: its own, or a batch's that names it (sync::batchId).
        delivered = true;
        for (std::size_t at = 0; at <= id.size() && delivered;) {
            const auto end = std::min(id.find('+', at), id.size());
            delivered = noteReceipted(session, id.substr(at, end - at));
            at = end + 1;
        }
        const auto* stored = store_.find(session);
        readHeld();
        busy = !stored || stored->driver.openTurn != 0 || !holdReason(session).empty();
    }
    switch (sync::wakeStep(busy, delivered)) {
    case WakeStep::Done: return NoteDelivery::Delivered;
    case WakeStep::Wait: return NoteDelivery::NotNow;
    case WakeStep::Deliver: break;
    }
    return deliverBus(recipient, id, author, display, prompt, why, session, true) ? NoteDelivery::Delivered
                                                                                 : NoteDelivery::Refused;
}

bool Hub::noteReceipted(SessionId session, const std::string& id) const {
    if (store_.applied(mailKey(session, id)) != 0) return true;
    const std::string head = mailKey(session, "nw-");
    for (const auto& [key, count] : store_.appliedFrom(head))
        if (count != 0 && key.find('+', head.size()) != key.npos && receiptNames(key.substr(head.size() - 3), id))
            return true;
    return false;
}

std::string Hub::heldKey(SessionId session, const std::string& id) {
    return "nexus:held:" + std::to_string(session) + ":" + id;
}

std::string Hub::mailKey(SessionId session, const std::string& id) {
    return "nexus:mail:" + std::to_string(session) + ":" + id;
}

std::string Hub::deliveredKey(SessionId session, const std::string& id) {
    return "nexus:delivered:" + std::to_string(session) + ":" + id;
}

std::string Hub::againKey(SessionId session, const std::string& id) {
    return "nexus:mail-again:" + std::to_string(session) + ":" + id;
}

// The RETURNED mark names its message, the session it was cut in, and the AI that sent it, as its envelope's header
// says (the hub writes it): "nexus:mail-returned:<id>:<session>:<sender>". Who may read it is that fact, never an open
// session (busDelivery); neither ids nor AI names hold ':'.
std::string Hub::returnedKey(SessionId session, const std::string& id, const std::string& sender) {
    return "nexus:mail-returned:" + id + ":" + std::to_string(session) + ":" + sender;
}

bool Hub::returned(SessionId session, const std::string& id) const {
    return !store_.appliedFrom("nexus:mail-returned:" + id + ":" + std::to_string(session) + ":").empty();
}

std::optional<SessionId> Hub::returnedTo(const std::string& id, const std::string& sender) const {
    const std::string head = "nexus:mail-returned:" + id + ":";
    for (const auto& [key, count] : store_.appliedFrom(head)) {
        if (count == 0) continue;
        const auto colon = key.find(':', head.size());
        if (colon == key.npos || key.substr(colon + 1) != sender) continue;
        SessionId session = 0;
        const auto parsed = std::from_chars(key.data() + head.size(), key.data() + colon, session);
        if (parsed.ec == std::errc{} && parsed.ptr == key.data() + colon) return session;
    }
    return std::nullopt;
}

bool Hub::mailDelivered(SessionId session, const std::string& id) const {
    return store_.applied(deliveredKey(session, id)) > store_.applied(againKey(session, id));
}

std::string Hub::wakeFailedKey(SessionId session, const std::string& id) {
    return "nexus:wake-failed:" + std::to_string(session) + ":" + id;
}

namespace {

// The ids of the Nexus AIs' messages in `text`, each at the start of a line "Nexus message from <name> (id <id>)": one
// message's prompt, or several joined in one turn (Supervisor::batchBus).
std::vector<std::string> nativeIdsIn(const std::string& text) {
    std::vector<std::string> ids;
    constexpr std::string_view head = "Nexus message from ";
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find('\n', at), text.size());
        const std::string_view line(text.data() + at, end - at);
        const auto open = line.rfind(" (id nx-");
        if (line.starts_with(head) && open != line.npos && line.ends_with(")"))
            ids.emplace_back(line.substr(open + 5, line.size() - open - 6));
        at = end + 1;
    }
    return ids;
}

// The "Sent: ..." line of a message's prompt (sync/bus_peer.h busSentLine), without its "Sent: "; empty if it has none.
std::string sentOf(const std::string& prompt) {
    const auto at = prompt.find("\nSent: ");
    if (at == prompt.npos) return {};
    const auto end = prompt.find('\n', at + 1);
    return prompt.substr(at + 7, (end == prompt.npos ? prompt.size() : end) - at - 7);
}

std::string timeOf(std::uint64_t ms) {
    if (ms == 0) return "at a time not known (before the server last started)";
    return "at " + busSentLine(ms).substr(6);
}

} // namespace

std::vector<std::string> Hub::sentLines(const std::string& sender, const std::string& to, std::size_t most) const {
    std::vector<std::string> out;
    const std::string head = "Nexus message from " + sender + " (id ";
    // A message `to` sent `sender` in reply to one of them answers it: proof it was delivered, whatever else it shows.
    std::map<std::string, std::string> answered;
    const std::string back = "Nexus message from " + to + " (id ";
    for (const auto session : store_.ids()) {
        const auto* s = store_.find(session);
        if (!s || s->info.aiName != sender) continue;
        for (const auto& [index, prompt] : s->busPrompts) {
            (void)index;
            // Only the header's line counts: one the sender wrote in its text, which stands after the header (after the
            // framing sentence of its envelope, sync/bus_envelope.h, or after the blank line of an older prompt), is
            // the sender's words, never the server's.
            const auto header = std::min(prompt.find("\nWhat " + to + " wrote is between the two lines "),
                                         prompt.find("\n\n"));
            const auto close = prompt.find(')', back.size()), re = prompt.find("\nIn reply to: ");
            if (!prompt.starts_with(back) || close == prompt.npos || re == prompt.npos || re > header) continue;
            const auto end = prompt.find('\n', re + 1);
            const std::string sent = sentOf(prompt);
            answered[prompt.substr(re + 14, (end == prompt.npos ? prompt.size() : end) - re - 14)] =
                "answered by " + prompt.substr(back.size(), close - back.size()) + " sent " +
                (sent.empty() ? "at a time not known" : sent);
        }
    }
    for (const auto session : store_.ids()) {
        const auto* s = store_.find(session);
        if (!s || s->info.aiName != to) continue;
        for (auto it = s->busPrompts.rbegin(); it != s->busPrompts.rend() && out.size() < most; ++it) {
            const std::string& prompt = it->second;
            const auto close = prompt.find(')', head.size());
            if (!prompt.starts_with(head) || close == prompt.npos) continue;
            const std::string id = prompt.substr(head.size(), close - head.size());
            const auto times = mailTimes_.find(std::to_string(session) + ":" + id);
            const MailTimes at = times == mailTimes_.end() ? MailTimes{} : times->second;
            const std::string sent = sentOf(prompt);
            std::string line = id + "\tsent " + (sent.empty() ? "at a time not known" : sent);
            if (const auto reply = answered.find(id); reply != answered.end()) {
                out.push_back(line + "; " + reply->second);
                continue;
            }
            if (!store_.applied(mailKey(session, id))) line += "; held by Nexus, not yet given to " + to + "'s driver";
            else line += "; given to the driver " + timeOf(at.given);
            if (store_.applied(wakeFailedKey(session, id))) line += "; WAKE FAILED " + timeOf(at.wakeFailed);
            line += mailDelivered(session, id) ? "; delivered in a turn " + timeOf(at.delivered)
                                                               : "; not yet in a turn";
            out.push_back(std::move(line));
        }
    }
    return out;
}

void Hub::readHeld() {
    if (heldRead_) return;
    heldRead_ = true;
    for (const auto id : store_.ids()) {
        const auto* s = store_.find(id);
        if (!s) continue;
        for (const auto& [index, prompt] : s->busPrompts) {
            (void)index;
            const auto ids = nativeIdsIn(prompt.substr(0, prompt.find('\n')));
            if (ids.size() == 1 && store_.applied(heldKey(id, ids[0])) && !store_.applied(mailKey(id, ids[0])) &&
                    !dropped(id, ids[0]) &&
                    store_.applied(merge::movedKey(id, ids[0])) % 2 == 0 && !store_.applied(merge::mailBackKey(id, ids[0])))
                held_.push_back(HeldMail{id, ids[0], prompt});
        }
    }
}

std::string Hub::holdReason(SessionId id, bool olderHeld) const {
    const auto* session = store_.find(id);
    if (!session || !accounts_) return {};
    const auto& name = session->info.aiName;
    // Stopped by the person (stopped(); Glenn, 2026-12-09: "I don't want other AIs to wake up that AI on messaging"):
    // held, never lost, until the person prompts it, its sender told so (models/StopGrey.tla NoTurnWhileStopped).
    if (!opensByItself(stopped(name)))
        return "STOPPED: the person stopped " + name + ", so nexus holds every message and wake for " + name +
               " and opens no turn for it; nexus gives it to " + name + " once the person prompts " + name +
               ". A later stop or restart of " + name + " before then drops it, and you are told DROPPED.";
    // Off duty, as the AI itself said (nexus_duty; docs/coming-back.md): held until it is back, its sender told so.
    if (const auto presence = presenceOf(name); presence.duty == Duty::Off)
        return name + " is " + presenceLine(presence, goalClock_()) + "; nexus gives it to " + name +
               " when " + name + " is back on duty.";
    if (const auto* account = accounts_->account(session->info.account);
            account && (!usable(account->name) ||
                        (account->requiresVerifiedEmail() && !(probe_ && probe_(*account)))))
        return name + "'s account " + account->name + " is signed out; nexus gives it to " + name +
               " when it is signed in.";
    if (mergeHolds(id) || mergePass(id))
        return "nexus is merging " + name + "'s sessions into this one; nexus gives it to " + name +
               " once the merged session has opened.";
    if (!session->queue.empty())
        return name + " has prompts the person queued ahead of it; nexus gives it to " + name + " after them.";
    if (responder_ && responder_->busHeld(id))
        return name + "'s account is out of credits until its reset time, or its provider asked it to wait after a "
               "rate limit; nexus gives it to " + name + " then.";
    for (const auto& h : held_)
        if (olderHeld && h.session == id) return "older messages to " + name + " wait ahead of it; it goes after them.";
    return {};
}

bool Hub::deliverHeld() {
    writeStops();       // a stop's record the store refused, written again each pass (writeStop)
    readHeld();
    if (!responder_) return false;
    bool any = false;
    std::set<SessionId> blocked;
    for (std::size_t i = 0; i < held_.size();) {
        const auto h = held_[i];
        // The oldest held message of each recipient first: one that cannot go keeps every later one to it held.
        if (blocked.contains(h.session) || !store_.find(h.session)) {
            blocked.insert(h.session);
            ++i;
            continue;
        }
        held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(i));
        std::string problem;
        if (!holdReason(h.session, false).empty()) {
            held_.insert(held_.begin() + static_cast<std::ptrdiff_t>(i), h);
            blocked.insert(h.session);
            ++i;
            continue;
        }
        auto changes = responder_->prepareBus(h.session, h.prompt, problem);
        if (!problem.empty()) {
            responder_->sent(h.session, false);
            held_.insert(held_.begin() + static_cast<std::ptrdiff_t>(i), h);
            blocked.insert(h.session);
            ++i;
            continue;
        }
        const bool accepted = storeCommit(changes.empty() ? 0 : h.session, changes, mailKey(h.session, h.id), 1, &problem);
        if (accepted) mailTimes_[std::to_string(h.session) + ":" + h.id].given = goalClock_();
        responder_->sent(h.session, accepted);
        if (!accepted) {
            held_.insert(held_.begin() + static_cast<std::ptrdiff_t>(i), h);
            return any;
        }
        refresh(h.session);
        any = true;
    }
    return any;
}

bool Hub::busWritten(SessionId id, const std::vector<std::string>& ids) {
    const auto now = goalClock_();
    bool ok = true;
    for (const auto& mail : ids) {
        if (!store_.applied(mailKey(id, mail))) continue;
        mailTimes_[std::to_string(id) + ":" + mail].delivered = now;
        // Delivered once more than it was put back (a message given again after a restart cut its turn counts on).
        if (!mailDelivered(id, mail)) {
            const std::string key = deliveredKey(id, mail);
            ok = storeCommit(0, {}, key, store_.applied(key) + 1, nullptr) && ok;
        }
    }
    return ok;
}

std::vector<std::string> Hub::turnMailAfter(const DriverState& before, const DriverState& after,
                                            const std::vector<std::string>& writtenIds) {
    if (after.openTurn == 0) return {};
    std::vector<std::string> mail = before.openTurn == after.openTurn ? before.turnMail : std::vector<std::string>{};
    for (const auto& id : writtenIds)
        if (std::find(mail.begin(), mail.end(), id) == mail.end()) mail.push_back(id);
    return mail;
}

std::optional<std::vector<Hub::CutMail>> Hub::cutTurnMail(SessionId id, const DriverState& state) {
    std::vector<CutMail> out;
    const auto* s = store_.find(id);
    if (s == nullptr || state.openTurn == 0) return out;
    for (const auto& mail : state.turnMail) {
        if (!store_.applied(mailKey(id, mail)) || returned(id, mail)) continue;
        const std::string* prompt = nullptr;
        for (const auto& [index, p] : s->busPrompts) {
            (void)index;
            if (busHeaderId(p) == mail) {
                prompt = &p;
                break;
            }
        }
        if (prompt == nullptr) continue;
        // Queued again in what its id says; a restart again before the supervisor's step is kept finds it put back
        // already (delivered no more than put back) and does not count it twice.
        if (mailDelivered(id, mail)) {
            const std::string key = againKey(id, mail);
            if (!storeCommit(0, {}, key, store_.applied(key) + 1, nullptr)) return std::nullopt;
        }
        CutMail c{mail, {}, {}, *prompt};
        const auto line = prompt->substr(0, prompt->find('\n'));
        if (line.starts_with("Nexus message from ")) c.sender = line.substr(19, line.find(" (id ") - 19);
        if (const auto at = prompt->find("\nSubject: "); at != prompt->npos) {
            const auto end = prompt->find('\n', at + 1);
            c.subject = prompt->substr(at + 10, (end == prompt->npos ? prompt->size() : end) - at - 10);
        }
        out.push_back(std::move(c));
    }
    if (!out.empty() && goalLog_)
        goalLog_("session " + std::to_string(id) + ": " + std::to_string(out.size()) + " message" +
                 (out.size() == 1 ? "" : "s") + " from other AIs written in turn " + std::to_string(state.openTurn) +
                 ", which a restart cut, given again");
    return out;
}

std::string Hub::replayPrompt(const std::string& prompt) {
    return prompt + "\n\n(From nexus: this message is given to you again. A restart of nexus cut the turn it was first "
                    "given in, so you may already have read it and acted on it. Check what you did before you act on "
                    "it again, above all before anything that goes outside nexus.)";
}

std::size_t Hub::putBack(DriverState& state, const std::vector<std::string>& replay,
                         const std::function<bool(const std::string&)>& keepFirst) {
    std::vector<std::string> in;
    for (const auto& p : replay)
        if (std::find(state.waiting.begin(), state.waiting.end(), p) == state.waiting.end() &&
                std::find(in.begin(), in.end(), p) == in.end())
            in.push_back(p);
    if (in.empty()) return 0;
    const std::size_t at = !state.waiting.empty() && keepFirst && keepFirst(state.waiting.front()) ? 1 : 0;
    state.waiting.insert(state.waiting.begin() + static_cast<std::ptrdiff_t>(at), in.begin(), in.end());
    for (auto& pos : state.waitingGoals)
        if (pos >= at) pos += in.size();
    return in.size();
}


bool Hub::returnCutMail(SessionId id, const CutMail& mail, const std::string& to) {
    if (returned(id, mail.id)) return true;
    const std::string done = returnedKey(id, mail.id, mail.sender);
    // One record, the whole return: what its id says (busDelivery) is RETURNED from here, through any restart.
    std::string problem;
    if (!storeCommit(0, {}, done, 1, &problem)) {
        if (goalLog_) goalLog_("message " + mail.id + " to " + to + " could not be marked returned: " + problem);
        return false;
    }
    // Its sender, an AI still here, is told in its friend notes at its next turn: no session is made or needed, and
    // each message counts once (marked once). A sender removed too needs nothing.
    if (accounts_ && !mail.sender.empty() && accounts_->aiNamed(mail.sender) &&
            (notifyOff(mail.sender) & bit(NoteKind::AiRemoved)) == 0)
        friendNotes_.returned(goalClock_(), mail.sender, to);
    return true;
}

std::string Hub::senderOf(const std::string& prompt) {
    const auto line = prompt.substr(0, prompt.find('\n'));
    if (!line.starts_with("Nexus message from ")) return {};
    const auto end = line.find(" (id ");
    return end == line.npos ? std::string() : line.substr(19, end - 19);
}

bool Hub::dropped(SessionId session, const std::string& id) const {
    return !store_.appliedFrom("nexus:mail-dropped:" + id + ":" + std::to_string(session) + ":").empty();
}

std::optional<SessionId> Hub::droppedTo(const std::string& id, const std::string& sender) const {
    const std::string head = "nexus:mail-dropped:" + id + ":";
    for (const auto& [key, count] : store_.appliedFrom(head)) {
        if (count == 0) continue;
        const std::string rest = key.substr(head.size());
        const auto colon = rest.find(':');
        if (colon == rest.npos || rest.substr(colon + 1) != sender) continue;
        SessionId session = 0;
        if (std::from_chars(rest.data(), rest.data() + colon, session).ptr == rest.data() + colon) return session;
    }
    return std::nullopt;
}

bool Hub::dropMail(SessionId session, const std::string& id, const std::string& sender, const std::string& why,
                   const std::string& toName) {
    if (id.empty() || dropped(session, id)) return true;
    std::string problem;
    if (!storeCommit(0, {}, "nexus:mail-dropped:" + id + ":" + std::to_string(session) + ":" + sender, 1, &problem)) {
        if (goalLog_) goalLog_("message " + id + " could not be marked dropped: " + problem);
        return false;
    }
    const auto* s = store_.find(session);
    const std::string to = !toName.empty() ? toName : s ? s->info.aiName : std::string("its recipient");
    if (quietLog_) quietLog_(to + ": blank slate: message " + id + " from " + (sender.empty() ? "another AI" : sender) +
                             " dropped (" + to + " was " + why + "); its sender is told");
    // Its sender, an AI still here, is told at its next turn, in a delivery note (never muted: a drop is never silent).
    if (accounts_ && !sender.empty() && accounts_->aiNamed(sender))
        friendNotes_.dropped(goalClock_(), sender, id, to, why);
    return true;
}

void Hub::busWakeFailed(SessionId id, const std::vector<std::string>& waiting) {
    const auto now = goalClock_();
    for (const auto& text : waiting) {
        // Its own envelope's id alone (busHeaderId): a header quoted in its body names nothing.
        if (const std::string mail = busHeaderId(text); !mail.empty()) {
            if (!store_.applied(mailKey(id, mail)) || mailDelivered(id, mail)) continue;
            mailTimes_[std::to_string(id) + ":" + mail].wakeFailed = now;
            if (!store_.applied(wakeFailedKey(id, mail))) storeCommit(0, {}, wakeFailedKey(id, mail), 1, nullptr);
        }
    }
}

std::string Hub::busDelivery(SessionId from, const std::string& id) const {
    // Only the AI that sent it asks after it: the id names the sending session ("nx-<session>-<nonce>").
    const auto* source = store_.find(from);
    SessionId sender = 0;
    const auto dash = id.find('-', 3);
    if (!source || !id.starts_with("nx-") || dash == id.npos ||
            std::from_chars(id.data() + 3, id.data() + dash, sender).ptr != id.data() + dash)
        return {};
    // Returned: its mark names the AI that sent it, so any session of that AI reads it, the one it was sent from open
    // or closed, and no other AI does.
    if (const auto cut = returnedTo(id, source->info.aiName)) {
        const auto* s = store_.find(*cut);
        return returnedLine(s ? s->info.aiName : std::string("its recipient"));
    }
    if (const auto gone = droppedTo(id, source->info.aiName)) {
        const auto* s = store_.find(*gone);
        const std::string name = s ? s->info.aiName : std::string("the AI it was for");
        return "DROPPED: " + name + " was stopped or restarted, which clears what waited for it, this message "
               "among it, before " + name + " read it. It will not be given; send it again if it is still wanted.";
    }
    const auto* origin = store_.find(sender);
    if (!origin || origin->info.aiName != source->info.aiName) return {};
    for (const auto session : store_.ids()) {
        const bool given = store_.applied(mailKey(session, id)) != 0;
        if (!given && !store_.applied(heldKey(session, id))) continue;
        const auto* s = store_.find(session);
        const std::string name = s ? s->info.aiName : "its recipient";
        std::string sent;
        if (s)
            for (const auto& [index, prompt] : s->busPrompts) {
                (void)index;
                if (prompt.starts_with("Nexus message from ") && prompt.find("(id " + id + ")") != prompt.npos) {
                    sent = sentOf(prompt);
                    break;
                }
            }
        const auto times = mailTimes_.find(std::to_string(session) + ":" + id);
        const MailTimes at = times == mailTimes_.end() ? MailTimes{} : times->second;
        if (mailDelivered(session, id))
            return "DELIVERED " + timeOf(at.delivered) + ": " + name + " was given it in a turn.";
        if (!given) {
            auto reason = holdReason(session, false);
            if (reason.empty())
                for (const auto& h : held_) {
                    if (h.session != session) continue;
                    if (h.id != id) reason = "older messages to " + name + " wait ahead of it; it goes after them.";
                    break;
                }
            return "QUEUED since " + (sent.empty() ? std::string("it was sent") : sent) + ": nexus holds it. " +
                   (reason.empty() ? "It goes to " + name + " now." : reason);
        }
        std::string line = "QUEUED " + timeOf(at.given) + ": given to " + name + "'s driver, for its next turn.";
        if (s != nullptr && !opensByItself(stopped(name)))
            line += " STOPPED: the person stopped " + name + ", so that turn opens only once the person prompts " +
                    name + ". A later stop or restart of " + name + " before then drops it, and you are told DROPPED.";
        if (store_.applied(againKey(session, id)))
            line += " A restart of nexus cut the turn it was written in, so " + name + " may not have read it; nexus "
                    "gives it again.";
        if (store_.applied(wakeFailedKey(session, id)))
            line += " WAKE FAILED " + timeOf(at.wakeFailed) + ": " + name + "'s driver could not be started for it; "
                    "nexus starts it again for what waits.";
        return line;
    }
    return {};
}

std::string Hub::returnedLine(const std::string& to) {
    return "RETURNED: " + to + " is no longer an AI of this nexus, and a restart of nexus cut the turn this message "
           "was given in, so it may never have been read. It will not be given again; send it to another AI if it is "
           "still wanted.";
}

bool Hub::commitNoticeOrdered(SessionId id, const StoredSession& session, std::vector<SessionChange>& notices,
                              const std::string& client, std::uint64_t num, std::string* why) {
    const bool hasEntry = std::any_of(notices.begin(), notices.end(), [](const SessionChange& c) {
        return c.entry != nullptr;
    });
    std::vector<SessionChange> combined;
    bool usedResponder = false;
    bool clearedOpen = false;
    if (hasEntry) {
        if (responder_ != nullptr && session.driver.openTurn != 0) {
            combined = responder_->flushGrowing(id);
            usedResponder = !combined.empty();
        }
        if (combined.empty()) {
            if (auto it = open_.find(id); it != open_.end() && it->second && !it->second->text.empty()) {
                auto sealed = std::make_shared<SessionEntry>(*it->second);
                sealed->closed = true;
                combined.push_back(SessionChange{std::move(sealed), {}});
                clearedOpen = true;
            }
        }
    }
    combined.insert(combined.end(), std::make_move_iterator(notices.begin()), std::make_move_iterator(notices.end()));
    if (combined.empty() && client.empty()) {
        return true;
    }
    std::string failed;
    const bool ok = storeCommit(combined.empty() ? 0 : id, combined, client, num, &failed);
    if (ok && clearedOpen) open_.erase(id);
    if (usedResponder) responder_->sent(id, ok);
    if (!ok && why != nullptr) {
        *why = "session " + std::to_string(id) + ": the action was not applied: " + failed;
    }
    return ok;
}

bool Hub::applyMessage(const Action& action, const StoredSession& session, std::string* why, const std::string& client, bool goalReminder,
                       const std::vector<std::string>& notes) {
    std::string failed;
    auto commit = [&](const std::vector<SessionChange>& changes) {
        if (changes.empty() && client.empty()) {
            return true;    // nothing to change and no counter to move
        }
        if (storeCommit(changes.empty() ? 0 : action.session, changes, client, action.num, &failed)) {
            return true;
        }
        if (why != nullptr) {
            *why = "session " + std::to_string(action.session) + ": the action was not applied: " + failed;
        }
        return false;
    };
    std::vector<SessionChange> notices;
    if (goalReminder) {
        auto info = session.info;
        info.goalNextMs = goalClock_() + kGoalIntervalMs;
        notices.push_back(infoChange(std::move(info)));
    }
    policy::MessagePlan plan;
    std::string refused;
    ActionKind kind = action.kind;
    std::size_t goalSet = 0;    // the length of a goal this message sets, told in the log once it is committed
    std::size_t goalChange = 0; // where in `notices` that goal's info change is, plus one (0: none)
    std::string goalCommand;    // a native goal's command for the harness (Responder::nativeGoal), which `text` names
    std::size_t goalAsked = 0;  // the length of a native goal command sent, told in the log once it is committed
    const std::string ai = session.info.aiName;     // `session` is the store's, which a commit can replace
    const std::string* text = &action.text;
    if (!goalReminder && kind != ActionKind::Stop && text->size() <= limits_.text) {
        policy::MessageState state{*text, session.info.aiName, session.info.model, session.queue.size(),
            session.driver.openTurn != 0, session.info.effort, session.info.harness,
            responder_ ? responder_->catalog(session.info) : std::string{}};
        if (const auto* account = accounts_ ? accounts_->account(session.info.account) : nullptr) {
            state.accountEmail = account->email;
            state.loginState = usable(account->name) ? "signed in" :
                (signsIn(account->name) ? "signed out" : "unconfirmed");
        }
        const auto start = text->find_first_not_of(" \t\r\n");
        const bool usageCommand = start != std::string::npos && text->compare(start, 6, "/usage") == 0 &&
            (start + 6 == text->size() || text->find_first_of(" \t\r\n", start + 6) == start + 6);
        const bool updateCommand = start != std::string::npos && text->compare(start, 7, "/update") == 0 &&
            (start + 7 == text->size() || text->find_first_of(" \t\r\n", start + 7) == start + 7);
        // /restart alone (never "/restart window", the window's own, nor "/restart now", which the rules answer).
        const auto restartLast = text->find_last_not_of(" \t\r\n");
        const bool restartCommand = start != std::string::npos && restartLast - start + 1 == 8 && text->compare(start, 8, "/restart") == 0;
        // /usage on an account whose lookup runs with no reading to show is answered when the lookup ends (usageLooked,
        // or past its time limit: creditsTick), never with a wait.
        const std::string waitsFor = usageCommand ? usageState(action.session, session, state, true) : std::string();
        if (responder_ && text->find("/info") != std::string::npos) state.aiInfo = responder_->aiInfo(session.info.aiName);
        // A bare /name answers with the name the session menu shows (the policy words one with none, ui_text
        // session_unnamed): the person's own, the harness's or the first prompt's.
        if (text->find("/name") != std::string::npos) {
            if (const SessionView* view = state_.find(action.session)) state.sessionName = sessionLabel(*view, SessionWords{});
            else for (const std::string* name : {&session.info.name, &session.info.harnessName, &session.info.promptName})
                if (state.sessionName.empty()) state.sessionName = *name;
        }
        // /agents: the agents the bar draws (activity_'s count), the AI's own turn first with the session's effective
        // model and effort, then each child as its driver reported it (setChildren).
        if (text->find("/agents") != std::string::npos) {
            const auto act = activity_.find(action.session);
            const std::uint32_t total = act == activity_.end() ? 0 : act->second.second;
            if (total > 0) {
                const auto jsonView = [](PrStringView s) {
                    return s.data == nullptr ? std::string_view{} : std::string_view(s.data, s.size);
                };
                const auto cleanChoice = [](std::string_view v) {
                    return (v == "default" || v == "selected") ? std::string{} : std::string(v);
                };
                std::string parentModel = cleanChoice(session.info.model);
                std::string parentEffort = cleanChoice(session.info.effort);
                std::string aiModel, aiEffort;
                if (responder_ && (parentModel.empty() || parentEffort.empty())) {
                    const std::string infoJson = responder_->aiInfo(session.info.aiName);
                    if (!infoJson.empty()) {
                        std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
                        if (prJsonParse(doc.get(), {infoJson.data(), infoJson.size()}, nullptr) &&
                                prJsonKind(doc.get(), 0) == PrJsonKind_Object) {
                            const auto m = prJsonMember(doc.get(), 0, {"model", 5});
                            if (m != kPrJsonMissing && prJsonKind(doc.get(), m) == PrJsonKind_String)
                                aiModel = cleanChoice(jsonView(prJsonString(doc.get(), m)));
                            const auto e = prJsonMember(doc.get(), 0, {"effort", 6});
                            if (e != kPrJsonMissing && prJsonKind(doc.get(), e) == PrJsonKind_String)
                                aiEffort = cleanChoice(jsonView(prJsonString(doc.get(), e)));
                        }
                    }
                }
                if (!state.catalog.empty()) {
                    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
                    if (prJsonParse(doc.get(), {state.catalog.data(), state.catalog.size()}, nullptr) &&
                            prJsonKind(doc.get(), 0) == PrJsonKind_Object) {
                        const auto modelsObj = prJsonMember(doc.get(), 0, {"models", 6});
                        const bool hasModels = modelsObj != kPrJsonMissing &&
                            prJsonKind(doc.get(), modelsObj) == PrJsonKind_Object;
                        std::vector<std::string> order;
                        const auto orderArr = prJsonMember(doc.get(), 0, {"order", 5});
                        if (orderArr != kPrJsonMissing && prJsonKind(doc.get(), orderArr) == PrJsonKind_Array) {
                            const std::uint32_t count = prJsonCount(doc.get(), orderArr);
                            for (std::uint32_t i = 0; i < count; ++i) {
                                const auto item = prJsonElement(doc.get(), orderArr, i);
                                if (prJsonKind(doc.get(), item) != PrJsonKind_String) continue;
                                const std::string_view m = jsonView(prJsonString(doc.get(), item));
                                if (m.empty() || m == "default") continue;
                                if (!hasModels || prJsonMember(doc.get(), modelsObj, {m.data(), m.size()}) != kPrJsonMissing)
                                    order.emplace_back(m);
                            }
                        } else if (hasModels) {
                            for (auto k = prJsonFirst(doc.get(), modelsObj); k != kPrJsonMissing;
                                    k = prJsonAfter(doc.get(), modelsObj, k)) {
                                const std::string_view m = jsonView(prJsonString(doc.get(), k));
                                if (!m.empty() && m != "default") order.emplace_back(m);
                            }
                        }
                        if (parentModel.empty()) {
                            if (!order.empty()) parentModel = order.front();
                            else if (!aiModel.empty()) parentModel = aiModel;
                        }
                        if (!parentModel.empty() && !order.empty() && hasModels &&
                                prJsonMember(doc.get(), modelsObj, {parentModel.data(), parentModel.size()}) == kPrJsonMissing &&
                                std::all_of(parentModel.begin(), parentModel.end(),
                                    [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)) != 0; })) {
                            const std::string prefix = parentModel + "-";
                            for (const auto& candidate : order) {
                                if (candidate.starts_with(prefix)) {
                                    parentModel = candidate;
                                    break;
                                }
                            }
                        }
                        if (parentEffort.empty()) {
                            if (!aiEffort.empty()) {
                                parentEffort = aiEffort;
                            } else if (!parentModel.empty()) {
                                const auto defs = prJsonMember(doc.get(), 0, {"default_efforts", 15});
                                if (defs != kPrJsonMissing && prJsonKind(doc.get(), defs) == PrJsonKind_Object) {
                                    const auto v = prJsonMember(doc.get(), defs, {parentModel.data(), parentModel.size()});
                                    if (v != kPrJsonMissing && prJsonKind(doc.get(), v) == PrJsonKind_String)
                                        parentEffort = cleanChoice(jsonView(prJsonString(doc.get(), v)));
                                }
                                if (parentEffort.empty() && hasModels &&
                                        (session.info.harness == "muse" || session.info.harness == "antigravity")) {
                                    const auto lvls = prJsonMember(doc.get(), modelsObj,
                                        {parentModel.data(), parentModel.size()});
                                    if (lvls != kPrJsonMissing && prJsonKind(doc.get(), lvls) == PrJsonKind_Array) {
                                        const std::uint32_t n = prJsonCount(doc.get(), lvls);
                                        for (std::uint32_t i = 0; i < n; ++i) {
                                            const auto el = prJsonElement(doc.get(), lvls, i);
                                            if (prJsonKind(doc.get(), el) == PrJsonKind_String &&
                                                    jsonView(prJsonString(doc.get(), el)) == "high") {
                                                parentEffort = "high";
                                                break;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    if (parentModel.empty()) parentModel = aiModel;
                    if (parentEffort.empty()) parentEffort = aiEffort;
                }
                if (parentEffort.empty() && session.info.harness == "muse" && parentModel.starts_with("muse-"))
                    parentEffort = "high";
                const auto runs = childRuns_.find(action.session);
                const auto cnt = childCounts_.find(action.session);
                const auto kids = children_.find(action.session);
                const std::uint32_t childCount = cnt != childCounts_.end() ? cnt->second
                    : (kids == children_.end() ? 0u : static_cast<std::uint32_t>(kids->second.size()));
                const std::uint32_t parents = total > childCount ? total - childCount : 0u;
                const std::size_t limit = std::min<std::size_t>(total, 4096u);
                for (std::uint32_t i = 0; i < parents && state.agents.size() < limit; ++i)
                    state.agents.emplace_back(parentModel, parentEffort);
                for (std::size_t i = 0; i < childCount && state.agents.size() < limit; ++i)
                    state.agents.push_back(runs != childRuns_.end() && i < runs->second.size() ? runs->second[i] :
                        std::pair<std::string, std::string>{});
            }
        }
        const auto intent = kind == ActionKind::Queue ? "queue" : "send";
        const auto path = bundlePath_();
        bool planned = policy::messagePlan(application_, path, false, intent, state, plan, refused);
        // Older applied policies forward every unknown slash command. Usage, /update and /restart belong to Nexus even
        // on those hosts (a bundle applied from 1.0.69 or earlier knows no restart_ai, and would send /restart to the
        // AI as a prompt): planned again with the packaged rules.
        if ((usageCommand || updateCommand || restartCommand) && planned && !path.empty() &&
                plan.delivery != policy::Delivery::UpdateHarness && plan.delivery != policy::Delivery::RestartAI &&
                (plan.delivery != policy::Delivery::None || plan.notices.empty()))
            planned = policy::messagePlan(application_, {}, false, intent, state, plan, refused);
        if (!planned) {
            refused = "Message application: " + refused;
        } else {
            if (!waitsFor.empty() && plan.delivery == policy::Delivery::None) {
                // Nothing is drawn while it waits, and nothing waits on it: the person's next prompt or command goes
                // as ever (Glenn, 2026-12-07: "as long as it doesn't block me").
                pendingUsage_.push_back(PendingUsage{action.session, waitsFor, goalClock_()});
            } else {
                for (const auto& notice : plan.notices)
                    notices.emplace_back(answer(notice), std::string());
                // The usage card shows only a known percentage (AGENTS.md "The usage card", locked): with none, nothing
                // is drawn and the log says so; how its lookup ended is the lookup's own line.
                if (usageCommand && plan.delivery == policy::Delivery::None && plan.notices.empty())
                    logQuiet(action.session, session.info.aiName, "/usage: no usage percentage known, nothing shown");
            }
            if (plan.text)
                text = &*plan.text;
            // /name: the session's own name, or none (sync/tab_sessions.h sessionName), kept on the server; never a prompt.
            // Silent: the session menu shows the name, and nothing goes into the transcript (Glenn, 2026-12-04, of a
            // line saying the name: "i don't want to see shit like that.").
            if (plan.delivery == policy::Delivery::UpdateHarness) {
                const auto info = session.info;
                std::vector<SessionChange> upd{{answer(harnessUpdateRequest_ ? "Requesting a refresh for all harnesses."
                                                                             : "Harness updates are unavailable on this server."), {}}};
                if (!commitNoticeOrdered(action.session, session, upd, client, action.num, why))
                    return false;
                if (harnessUpdateRequest_) harnessUpdateRequest_(action.session, info);
                refresh(action.session);
                return true;
            }
            // /restart: the person's stop of this session's AI, then a fresh driver, so that a new launch reads
            // the files as they are now (Drivers::restartAI; docs/continuity.md "Restarting an AI's driver"). Never a
            // prompt: the answer, what was restarted or why its start failed, shows in this session as the command's.
            if (plan.delivery == policy::Delivery::RestartAI) {
                const std::string restarted = session.info.aiName;  // read before the commit, which can replace `session`
                const std::string said = responder_ ? responder_->restartAI(action.session)
                                                    : std::string("This server runs no drivers: there is nothing to restart.");
                std::vector<SessionChange> upd{{answer(said), {}}};
                const bool ok = commitNoticeOrdered(action.session, session, upd, client, action.num, why);
                // The person's stop first, the very same blank slate (the owner, 2026-12-11: "implicitly /stop before
                // you restart", "both should clear everything", "They mean what they say."): every session's work
                // stopped, the queue, the self-wakes and the declarations dropped, the AI stopped; then the restart.
                // The person's own restart ends a stop, as their prompt does: the AI comes back ready, at rest (the
                // coordinator's reading of "implicitly /stop before you restart": a restart ends what runs and comes back
                // fresh). Only the person's: `nexus-server restart-ai` leaves a stop the person made (Drivers::restartAI).
                if (ok) {
                    blankSlate(restarted, {}, "restarted by the person");
                    setStopped(restarted, false, "the person's /restart");
                }
                if (responder_) responder_->restartCommitted(action.session, ok);
                if (!ok) return false;
                refresh(action.session);
                return true;
            }
            // /merge: every session of this AI made one (docs/merge.md); never a prompt, and never a question.
            if (plan.delivery == policy::Delivery::Merge) return startMerge(action, session, why, client);
            // /close all: every session of this AI archived, and one fresh session left (docs/merge.md).
            if (plan.delivery == policy::Delivery::CloseAll) return startMerge(action, session, why, client, true);
            if (plan.delivery == policy::Delivery::Name) {
                auto info = session.info;
                info.name = shortName(plan.text ? *plan.text : std::string());
                std::vector<SessionChange> changes;
                if (info != session.info) changes.push_back(infoChange(std::move(info)));
                const bool ok = commit(changes);
                if (ok) refresh(action.session);
                return ok;
            }
            // Per harness (docs/goals.md, Glenn, 2026-12-02: "Per-harness. Goals are supposed to use the native goal
            // support, and only do it via text, if the harness doesn't have goal"): a harness with its own goal gets
            // its own command, and the goal shows only once the harness says it holds it (goalReported); Nexus sends
            // it no reminders.
            const std::string native = plan.delivery == policy::Delivery::Goal && plan.text && responder_ ?
                responder_->nativeGoal(action.session, session.info) : std::string();
            if (!native.empty()) {
                goalCommand = native + " " + (plan.text->empty() ? std::string("clear") : *plan.text);
                text = &goalCommand;
                goalAsked = goalCommand.size();
            } else if (plan.delivery == policy::Delivery::Goal) {
                if (!plan.text || plan.text->empty()) {
                    std::vector<SessionChange> changes;
                    if (plan.text) {
                        auto info = session.info;
                        info.goal.clear();
                        info.goalNextMs = 0;
                        changes.push_back(infoChange(std::move(info)));
                    }
                    const auto notice = policy::noticeText(application_, bundlePath_(),
                        plan.text ? "goal_stopped" : "goal_status", {{"goal", session.info.goal}});
                    if (!notice.empty()) changes.push_back({answer(notice), {}});   // the policy may stay silent
                    const auto had = session.info.goal.size();     // read before the commit, which can replace `session`
                    const bool ok = commitNoticeOrdered(action.session, session, changes, client, action.num, why);
                    if (ok && plan.text && had) logGoal("stopped", action.session, ai, had);
                    if (ok) refresh(action.session);
                    return ok;
                }
                auto info = session.info;
                info.goal = *text;
                info.goalNextMs = goalClock_() + kGoalIntervalMs;
                notices.push_back(infoChange(std::move(info)));
                goalChange = notices.size();
                goalSet = text->size();
            }
            if (plan.delivery == policy::Delivery::SetModel || plan.delivery == policy::Delivery::SetEffort) {
                Action setting = action;
                setting.kind = plan.delivery == policy::Delivery::SetModel ? ActionKind::SetModel : ActionKind::SetEffort;
                setting.text = *text;
                return set(setting, why, client, true, plan.effort);
            }
            if (plan.delivery == policy::Delivery::Clear || plan.delivery == policy::Delivery::Compact) {
                const bool compact = plan.delivery == policy::Delivery::Compact;
                // A merge's new session before its opening keeps the prompts held for it by their place in its
                // transcript (Hub::mergeHold): nothing resets that transcript until the opening has gone.
                // A merge's new session before its opening: /compact waits (the merge's summary is its context to
                // come); /clear ends the merge as /close all and clears (Glenn, 2026-12-08: "/clear doesn't cancel the
                // merge. it clears the current session, and all the sessions that are merging are archived."): no
                // summary, nothing restored, its held prompts go with the clear, and one line says how many.
                std::string cancelled;
                if (mergeHolds(action.session) && compact) {
                    refused = "This session is being merged: /compact works once it has opened.";
                } else if (mergeHolds(action.session)) {
                    cancelled = mergeToCloseAll(action.session);
                }
                const StoredSession* now = store_.find(action.session);
                if (!refused.empty()) {
                } else if (now == nullptr) {
                    refused = "This session is gone.";
                } else if (compact && (now->driver.openTurn || !now->driver.waiting.empty() || !now->queue.empty() ||
                        !now->driver.continuationPrompt.empty())) {
                    refused = "Finish or stop the current work before changing its context.";
                } else {
                    DriverState fresh;
                    fresh.nextTurn = now->driver.nextTurn;
                    fresh.summary = compact;
                    auto changes = responder_ ? responder_->resetContext(action.session, now->driver, compact)
                                              : std::vector<SessionChange>{{nullptr, {}, fresh}};
                    if (!compact) {
                        changes.insert(changes.end(), now->queue.size(), takeQueued());
                        SessionChange reset{};
                        reset.clearTranscript = true;
                        changes.push_back(reset);
                    }
                    // A /compact the person typed writes nothing into the conversation (AGENTS.md "The server writes
                    // nothing of its own into a conversation"; docs/compaction.md): the server log says it, and the AI
                    // is told at its next turn (owe, below).
                    const bool ok = commit(changes);
                    if (responder_) responder_->sent(action.session, ok);
                    if (ok) {
                        ++contextResets_[ai];
                        // Cleared, a fresh conversation: what was declared before it holds it blue no more.
                        if (!compact) markFresh(action.session);
                        if (compact) logQuiet(action.session, ai, "compacted by the person's /compact");
                        // Compacted, its next turn opens with the ledger (docs/coming-back.md): the AI goes on with
                        // less of its context. Cleared, the person chose a fresh start: it is owed nothing.
                        if (compact)
                            owe(action.session, "The person compacted this conversation at " + utcOf(goalClock_()) + ".",
                                true);
                        if (!cancelled.empty()) {
                            std::string failed;
                            SessionEntry said{EntryKind::Notice, cancelled, true};
                            said.answer = true;
                            if (storeCommit(action.session, {{std::make_shared<const SessionEntry>(std::move(said)), {}}},
                                            std::string(), 0, &failed))
                                refresh(action.session);
                        }
                        refresh(action.session);
                    }
                    return ok;
                }
            }
            if (plan.delivery == policy::Delivery::Native) {
                auto service = services_.find(plan.service);
                if (service == services_.end())
                    refused = "No native service registered as " + plan.service + ".";
                else if (text->size() > limits_.text)
                    refused = "Native service input exceeds the message limit.";
                else {
                    try {
                        const auto result = service->second(*text);
                        if (result.size() > limits_.text)
                            refused = "Native service output exceeds the message limit.";
                        else
                            notices.emplace_back(answer(result), std::string());
                    } catch (const std::exception& e) {
                        // The cause, in the handler's own words: an error never fails silently.
                        refused = "Native service " + plan.service + " failed to handle the request: " + e.what();
                    }
                }
            }
            if (refused.empty() && (plan.delivery == policy::Delivery::None || plan.delivery == policy::Delivery::Native)) {
                if (!commitNoticeOrdered(action.session, session, notices, client, action.num, why))
                    return false;
                refresh(action.session);
                return true;
            }
            if (goalAsked) kind = action.kind;  // retain the person's queue intent for a native command
            else kind = plan.delivery == policy::Delivery::Send || plan.delivery == policy::Delivery::Goal ?
                ActionKind::Send : ActionKind::Queue;
        }
    }
    if (refused.empty()) {
        if (kind == ActionKind::Stop) {
            if (!text->empty() && *text != kArchiveClose) {
                return counted(action, "a stop that carried text was not applied: a stop carries none", why, client);
            }
        } else if (blankText(*text)) {
            refused = std::string("An empty prompt was not ") + verb(kind) + ".";
        } else if (text->size() > limits_.text) {
            refused = "A prompt of " + std::to_string(text->size()) + " bytes was not " + verb(kind) +
                ": the limit is " + kib(limits_.text) + ".";
        }
    }
    // /merge (docs/merge.md): the summary pass's session takes no prompt; one to the new session before its opening
    // went out waits, shown, and goes once it has (the AI would start a turn with no context: Hub::mergeHold).
    if (refused.empty() && !goalReminder && (kind == ActionKind::Send || kind == ActionKind::Queue)) {
        if (mergePass(action.session))
            refused = "This session is the merge's summary pass: it takes no prompt. The merged session takes yours.";
        else if (mergeHolds(action.session))
            return mergeHold(action, *text, why, client);
    }
    if (refused.empty() && (kind == ActionKind::Send || kind == ActionKind::Queue) && accounts_) {
        const auto* a = accounts_->account(session.info.account);
        if (a && needsVerifiedLogin(*a)) {
            refused = "Sign in to " + a->email + " (" + a->name + ") in nexus before sending a prompt.";
        } else if (a && isPrimary(action.session) && signsIn(a->name) && !usable(a->name)) {
            refused = "Sign in to " + a->name + " in nexus before sending a prompt.";
        }
    }
    if (!refused.empty()) {
        if (goalReminder) logGoal("reminder not sent (refused)", action.session, ai, text->size());
        if (!goalReminder) notices.clear();
        // Why the person's own command or prompt was not taken answers it (a goal's reminder is no act of theirs).
        notices.push_back({goalReminder ? entry(EntryKind::Notice, refused) : answer(refused), {}});
        if (!commitNoticeOrdered(action.session, session, notices, client, action.num, why)) {
            return false;
        }
        refresh(action.session);
        if (why != nullptr) {
            *why = "session " + std::to_string(action.session) + ": " + refused;
        }
        return false;
    }
    // The person's prompt: an AI the health check shows not ready is checked again, as far as its provider
    // (ReadinessBook::prompted), never on a clock.
    if (!goalReminder && (kind == ActionKind::Send || kind == ActionKind::Queue)) prompted_.insert(session.info.aiName);
    // Stay stopped (stopped(); models/StopGrey.tla BlankSlate, Prompt): the person's stop is the blank slate (apply),
    // which stops the AI; a session's own stop here (an archive's, or a merge's summary pass) stops no AI. The
    // person's own prompt, and only that, ends its stop, before it goes to the driver, so that it opens the turn. A
    // goal's reminder is no prompt of the person's.
    if (kind != ActionKind::Stop && !goalReminder && (kind == ActionKind::Send || kind == ActionKind::Queue)) {
        setStopped(ai, false, "the person's prompt");
    }
    std::vector<SessionChange> changes;
    // Friend notes ride on a prompt that goes to the driver as it is (not one the message policy rewrote or queued):
    // the driver gets them after the person's text, the transcript shows them as their own entry above it.
    const bool riding = !notes.empty() && !goalReminder && kind == ActionKind::Send && responder_ != nullptr &&
        text == &action.text;
    if (riding) {
        const std::string prompt = *text + notesBlock(notes);
        changes = responder_->send(action.session, prompt);
        const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
            return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == prompt;
        });
        // The notes go to the AI in its prompt; the person's entry is their own words, and nothing of the notes is
        // drawn (AGENTS.md "The server writes nothing of its own into a conversation").
        if (person != changes.end()) person->entry = entry(EntryKind::Person, *text);
    } else if (kind == ActionKind::Send && responder_ != nullptr) {
        if (goalAsked) changes = responder_->sendGoal(action.session, *text);
        else if (goalReminder) changes = responder_->remind(action.session, *text);
        else changes = responder_->send(action.session, *text);
        // A goal whose text did not reach the driver (the responder refused it with a notice: no driver for the AI,
        // the AI not in ais.json) is not set: no goal is shown that the AI never got, and the notice says so.
        if ((goalSet || goalAsked) && !goalReminder && !responder_->admitted()) {
            if (goalChange) notices.erase(notices.begin() + std::ptrdiff_t(goalChange - 1));
            // Not written into the conversation: the server log says it (AGENTS.md). The AI has no driver to tell.
            logGoal("not set: it did not reach the AI's driver (the refusal says why)", action.session, ai,
                    goalSet ? goalSet : goalAsked);
            goalSet = goalAsked = 0;
        }
    } else if (kind == ActionKind::Send) {
        if (!action.opening) changes.push_back(SessionChange{entry(EntryKind::Person, *text), {}});
        changes.push_back(SessionChange{entry(EntryKind::AI, kReceived), {}});
    } else if (kind == ActionKind::Queue && responder_ != nullptr) {
        changes = goalAsked ? responder_->queueGoal(action.session, *text) : responder_->queue(action.session, *text);
    } else if (kind == ActionKind::Queue) {
        changes.push_back(SessionChange{nullptr, *text});
    } else if (responder_ != nullptr) {
        changes = responder_->stop(action.session);
    }
    // Command-N's opening prompt goes to the AI and nowhere else (Glenn, 2026-12-05: "'Let's begin' should only go to
    // the AI, not on the screen"): the AI is sent it as its first prompt, exactly as any send, and the transcript keeps
    // no entry of it, so no window shows it now or at any later load. The responder makes the person's entry for the
    // prompt it admitted (Supervisor::prompt's Prompt effect, before anything it starts); that one entry is left out.
    if (action.opening && kind == ActionKind::Send) {
        const auto person = std::find_if(changes.begin(), changes.end(), [&](const SessionChange& c) {
            return c.entry && c.entry->kind == EntryKind::Person && c.entry->text == *text;
        });
        if (person != changes.end()) changes.erase(person);
    }
    changes.insert(changes.begin(), notices.begin(), notices.end());
    // The person's first prompt in the session names it until it has a name of its own or the harness's (sessionLabel):
    // taken once, kept on the server, in the prompt's own record; a slash command names nothing, and nor does the
    // prompt a window sends by itself to a session Command-N made (Action::opening; Glenn, 2026-12-04: "Do not call
    // the session let's begin :)", "it is new session until i actually type something").
    if (!goalReminder && !action.opening && (kind == ActionKind::Send || kind == ActionKind::Queue))
        nameFromPrompt(session, action.text, changes);
    const bool committed = commit(changes);
    if (responder_ != nullptr) {
        responder_->sent(action.session, committed);
    }
    if (!committed) {
        return false;
    }
    if (riding) friendNotes_.given(ai, goalClock_());     // only once delivered: a refused prompt keeps them
    if (goalSet) logGoal("set", action.session, ai, goalSet);
    if (goalAsked) {
        const bool queued = std::any_of(changes.begin(), changes.end(), [](const SessionChange& c) {
            return !c.entry && !c.prompt.empty();
        });
        if (queued) logGoal("command queued for the harness", action.session, ai, goalAsked);
        else if (responder_->admitted()) logGoal("command handed to the harness", action.session, ai, goalAsked);
    }
    if (goalReminder) logGoal("reminder handed to its driver", action.session, ai, text->size());
    refresh(action.session);
    return true;
}

void Hub::logQuiet(SessionId id, const std::string& ai, const std::string& what) const {
    if (quietLog_) quietLog_("session " + std::to_string(id) + " (" + ai + "): " + what);
}

void Hub::logGoal(const char* what, SessionId id, const std::string& ai, std::size_t length) const {
    if (goalLog_) goalLog_("session " + std::to_string(id) + " (" + ai + "): goal " + what + ", " +
        std::to_string(length) + " bytes");
}

// A stored Codex text reminder predates native goals. Only the person can submit the
// objective as a native command. Its end goes to the server log, never into the transcript (AGENTS.md).
static bool codexTextReminder(SessionId id, const SessionInfo& info, const Responder* responder) {
    return info.harness == "codex" && info.goalNextMs && !info.goal.empty() &&
        responder && !responder->nativeGoal(id, info).empty();
}


bool Hub::goalReported(SessionId id, const std::string& state, const std::string& text, const std::string& cause) {
    const auto* session = store_.find(id);
    if (session == nullptr) return false;
    const std::string ai = session->info.aiName;
    auto info = session->info;
    std::vector<SessionChange> changes;
    std::size_t length = 0;
    const char* what = nullptr;
    std::string refusedBy;
    // The driver's first snapshot can arrive before serveGoals visits the session.
    const bool retired = (state == "set" || state == "cleared") && codexTextReminder(id, info, responder_);
    const std::size_t retiredLength = info.goal.size();
    if (state == "set") {
        if (text.empty() || (info.goal == text && info.goalNextMs == 0)) return false;
        info.goal = text;
        info.goalNextMs = 0;    // the harness holds it: no deadline, no reminder from Nexus (serveGoals)
        changes.push_back(infoChange(std::move(info)));
        length = text.size();
        what = "set (the harness holds it)";
    } else if (state == "cleared") {
        if (info.goal.empty()) return false;
        length = info.goal.size();
        info.goal.clear();
        info.goalNextMs = 0;
        changes.push_back(infoChange(std::move(info)));
        const auto notice = policy::noticeText(application_, bundlePath_(), "goal_stopped", {{"goal", text}});
        if (!notice.empty()) changes.push_back({answer(notice), {}});   // the policy may stay silent
        what = "stopped";
    } else {
        // A goal the harness did not take is never shown as active. Nothing is written into the conversation: the
        // server log says it, and the AI is told at its next turn, in the return summary, which never renders
        // (docs/coming-back.md; AGENTS.md "The server writes nothing of its own into a conversation").
        refusedBy = cause.empty() ? std::string("it gave no reason") : cause;
        length = text.size();
        what = "command refused by the harness";
    }
    if (!changes.empty() && !storeCommit(id, changes, {}, 0, nullptr)) return false;
    if (retired) logGoal("old text reminder ended (Codex holds goals itself now: the person sets it with /goal)", id, ai,
                         retiredLength);
    if (!refusedBy.empty()) {
        logQuiet(id, ai, "goal command refused by the harness: " + refusedBy);
        owe(id, "Your harness did not take the goal command: " + refusedBy + ". No goal is set.", true);
    }
    logGoal(what, id, ai, length);
    refresh(id);
    return true;
}

bool Hub::serveGoals() {
    const auto now = goalClock_();
    bool changed = false;
    for (const auto id : store_.ids()) {
        const auto* session = store_.find(id);
        // goalNextMs 0 with a goal: a native goal its harness holds (goalReported), which Nexus never repeats.
        if (session->info.goal.empty() || !session->info.goalNextMs ||
                (session->info.aiName == kPrimaryChat && !isPrimary(id))) continue;
        if (codexTextReminder(id, session->info, responder_)) {
            auto info = session->info;
            const std::size_t length = info.goal.size();
            info.goal.clear();
            info.goalNextMs = 0;
            if (!storeCommit(id, {infoChange(std::move(info))}, {}, 0, nullptr)) break;
            logGoal("old text reminder ended (Codex holds goals itself now: the person sets it with /goal)", id,
                    session->info.aiName, length);
            refresh(id);
            changed = true;
            continue;
        }
        if (now < session->info.goalNextMs) continue;
        const auto& text = session->info.goal;
        const auto contains = [&](const auto& list) { return std::find(list.begin(), list.end(), text) != list.end(); };
        // Off duty (docs/coming-back.md): the reminder is skipped, and the next comes at its time.
        const bool waiting = contains(session->driver.waiting) || contains(session->queue);
        // Stopped by the person (stopped()): no reminder opens a turn; the next comes at its time.
        const bool held = !opensByItself(stopped(session->info.aiName));
        if (waiting || held || presenceOf(session->info.aiName).duty == Duty::Off) {
            logGoal(waiting ? "reminder passed over (the goal is already waiting)"
                    : held ? "reminder passed over (stopped by the person)" : "reminder passed over (off duty)",
                    id, session->info.aiName, text.size());
            auto info = session->info;
            info.goalNextMs = now + kGoalIntervalMs;
            if (!storeCommit(id, {infoChange(std::move(info))}, {}, 0, nullptr)) break;
            refresh(id);
        } else {
            Action reminder;
            reminder.kind = ActionKind::Send;
            reminder.session = id;
            reminder.text = text;
            applyMessage(reminder, *session, nullptr, {}, true);
        }
        changed = true;
        if (failed()) break;
    }
    return changed;
}

// A new session, with the next id, in one step with the client's counter.
bool Hub::prepareSessionInfo(const std::string& aiName, const SessionInfo* source, bool requireDefault,
                             SessionInfo& info, std::string* why) {
    info = responder_ != nullptr ? responder_->defaults(aiName)
                                 : SessionInfo{aiName, kDefaultHarness, {}, {}, {}};
    info.aiName = aiName;
    const auto* f = accounts_ ? accounts_->aiNamed(aiName) : nullptr;
    const SessionInfo defaults = info;
    std::string error;
    const auto pool = subscriptionsFor(info.aiName);
    if (!policy::newSession(application_, bundlePath_(), defaults, source, f,
                            bool(accounts_), pool.size() > 1, info, error)) {
        if (why) *why = "New session application: " + error;
        return false;
    }
    info.goal.clear();
    info.goalNextMs = 0;
    // A new session has no name of its own yet: none is copied from the session it copies (sessionName).
    info.name.clear();
    info.harnessName.clear();
    info.promptName.clear();
    if (requireDefault && !onDefaultInstance(info.instance, f)) {
        if (why) *why = "The new session policy must select the recipient's default instance for bus delivery.";
        return false;
    }
    if (info.autoAccount) {
        if (pool.size() < 2) {
            if (why) *why = "Automatic account selection needs two linked subscriptions.";
            return false;
        }
        if (!source || source->aiName != info.aiName || !source->autoAccount ||
                !usable(info.account) || std::find(pool.begin(), pool.end(), info.account) == pool.end())
            info.account = firstAutoAccount(pool);
    }
    if (info.model.size() > limits_.setting || info.effort.size() > limits_.setting ||
            !printable(info.model) || !printable(info.effort) ||
            (accounts_ && !info.account.empty() && !accounts_->linked(aiName, info.account)) ||
            (accounts_ && !info.instance.empty() && (!f || !f->instance(info.instance))) ||
            (!accounts_ && info.account != defaults.account && (!source || info.account != source->account)) ||
            (!accounts_ && info.instance != defaults.instance &&
                (!source || source->aiName != info.aiName || info.instance != source->instance))) {
        if (why) *why = "New session application: choose an available account and instance and "
            "printable model and effort within the setting limit";
        return false;
    }
    if (accounts_)
        info.harness = harnessOf(info.account, info.harness);
    return true;
}

bool Hub::make(const Action& action, const SessionInfo& info, std::string* why, const std::string& client) {
    if (store_.size() >= limits_.sessions) {
        return counted(action, "no session made for " + action.aiName + ": the server holds " +
            std::to_string(limits_.sessions) + " sessions, its limit", why, client);
    }
    const SessionId id = store_.nextId();
    std::string failed;
    SessionInfo made = info;
    made.clean = true;      // nothing in it yet (SessionInfo::clean)
    if (!storeCommit(id, {infoChange(made)}, client, action.num, &failed)) {
        if (why != nullptr) {
            *why = "no session made for " + action.aiName + ": " + failed;
        }
        return false;
    }
    refresh(id);
    if (responder_ != nullptr) {
        responder_->made(id);
    }
    return true;
}

// A session's account, model or effort, from its next turn on.
bool Hub::set(const Action& action, std::string* why, const std::string& client, bool announce,
              const std::optional<std::string>& effort) {
    if (action.kind == ActionKind::SetAccount && isPrimary(action.session))
        return counted(action, "The primary conversation uses its configured subscription account.", why, client);
    const StoredSession* session = store_.find(action.session);
    std::string refused;
    if (action.text.size() > limits_.setting || !printable(action.text)) {
        refused = std::string("The ") + settingName(action.kind) + " was not changed: a setting is at most " +
            std::to_string(limits_.setting) + " printable characters.";
    }
    if (effort && (effort->size() > limits_.setting || !printable(*effort))) refused = "Invalid effort identifier.";
    // A /model to another model while a model limit holds the work is the person's choice of model: the hold ends and
    // the work goes on on the new model (Glenn, 2026-12-02; OutOfCredits.tla SwitchModel). The same model again, or an
    // account change, still waits for the choice; an effort change alone leaves the hold.
    const bool modelChoice = session->driver.modelLimitPending && action.kind == ActionKind::SetModel &&
        action.text != session->info.model;
    if (session->driver.modelLimitPending && !modelChoice &&
            (action.kind == ActionKind::SetAccount || action.kind == ActionKind::SetModel))
        return counted(action, "Resolve the pending model-limit choice or stop the interrupted work before changing its account or model.", why, client);
    SessionInfo info = session->info;
    std::string account = action.text;
    if (action.kind == ActionKind::SetAccount && !action.account.empty()) {
        if (session->info.account != action.account)
            return counted(action, "The active account changed. Choose the account again.", why, client);
        // A named picker choice is explicit. Recheck the helper's enrollment receipt here, even if the
        // roster hasn't seen a refused turn since restart. An unchosen account still opens no sign-in.
        const auto* slot = accounts_ ? accounts_->account(account) : nullptr;
        if (refused.empty() && slot && accounts_->linked(info.aiName, account) && signsIn(account) &&
            slot->billing == accounts::Billing::Subscription && enrollsByHelper(slot->provider) &&
            probe_ && !probe_(*slot)) {
            if (!count(action, why, client)) return false;
            needsSignIn(account, "");
            return true;    // publish the sign-in offer while the conversation stays on its previous account
        }
        if (signsIn(account) && !usable(account))
            return counted(action, "The saved login changed. Choose the account again.", why, client);
    }
    const bool chooseAuto = action.kind == ActionKind::SetAccount && account == kAutoAccountTarget;
    if (refused.empty() && chooseAuto) {
        const auto pool = subscriptionsFor(info.aiName);
        if (pool.size() < 2)
            refused = "Link at least two subscription accounts for this AI’s driver in ais.json to use auto.";
        else
            account = firstAutoAccount(pool);
    } else if (refused.empty() && action.kind == ActionKind::SetAccount && account.starts_with('+')) {
        const auto* who = accounts_ ? accounts_->aiNamed(info.aiName) : nullptr;
        if (!who || who->accounts.empty()) {
            refused = "Link an account to " + info.aiName + " in ais.json to switch accounts.";
        } else {
            account = policy::accountCommand(application_, bundlePath_(), info.account, who->accounts,
                                             account.substr(1), refused);
        }
    }
    if (refused.empty() && action.kind == ActionKind::SetAccount && accounts_ && !account.empty() &&
            !accounts_->linked(info.aiName, account)) {
        refused = "The account was not changed: " + account + " is not one of " + info.aiName +
            "'s accounts" + (accounts_->account(account) == nullptr ? " (no account " + account +
            " is set up in accounts.json)" : "") + ". Link it to " + info.aiName + " first: add it to " +
            info.aiName + "'s \"accounts\" in ais.json and run `nexus-server config reload` "
            "(docs/accounts.md).";
    }
    if (action.kind == ActionKind::SetAccount) {
        info.account = account;
        info.autoAccount = chooseAuto;
        if (accounts_) {
            info.harness = harnessOf(info.account, info.harness);
        }
    } else if (action.kind == ActionKind::SetModel) {
        if (announce && info.model != action.text) info.effort.clear();
        info.model = action.text;
        if (effort) info.effort = *effort;
    } else {
        info.effort = action.text;
    }
    std::vector<SessionChange> changes;
    // Read before the commit, which replaces the stored session.
    const bool switched = refused.empty() && action.kind == ActionKind::SetAccount &&
        session->info.account != info.account;
    const bool turnOpen = session->driver.openTurn != 0;
    if (!refused.empty()) {
        changes.push_back(SessionChange{answer(refused), {}});
    } else if (!(info == session->info)) {
        changes.push_back(infoChange(info));
        if (!session->info.account.empty() && !info.account.empty() && session->info.account != info.account) {
            changes.push_back(SessionChange{switchNotice(info.account), {}});
        }
        if (modelChoice) {
            // Away from the model whose limit was hit, the switch is said (Glenn, 2026-12-02: he "saw no notification
            // that i had switched model"); other model changes still print nothing (Glenn, 2026-11-30).
            DriverState driver = session->driver;
            std::erase(driver.exhaustedAccounts, info.account);
            driver.modelLimitPending = false;
            changes.push_back(SessionChange{entry(EntryKind::Notice, "Switched to " +
                modelWords(info.model, info.effort)), {}});
            changes.push_back(SessionChange{nullptr, {}, std::move(driver)});
        }
    }
    // A typed /model or /effort that takes prints nothing in the transcript, a change or a no-op (Glenn, 2026-11-30: "I
    // don't want the model change stuff printing"); it goes in the server's log below. A refusal still answers, above.
    if ((!changes.empty() || !client.empty()) &&
            !commitNoticeOrdered(action.session, *session, changes, client, action.num, why)) {
        return false;
    }
    if (!refused.empty()) {
        refresh(action.session);
        if (why != nullptr) {
            *why = "session " + std::to_string(action.session) + ": " + refused;
        }
        return false;
    }
    if (switched) {
        // The person's switch (Glenn, 2026-12-01: "My own switch is an ask for the credits on teh account."): the old
        // account's bubble goes in this step, and the new account's credits are what is known of it, or asked for
        // (sync/credit_checks.h; OutOfCredits.tla Switch). The supervisor drops its own at configured(), below.
        credits_.erase(action.session);
        allOutSaid_.erase(action.session);
        const auto busy = activity_.find(action.session);
        const bool idle = !turnOpen && (busy == activity_.end() || busy->second.first == Activity::Down);
        checks_.switched(action.session, info.account, idle, lookable(info.account), creditsNow());
    }
    // A selection asks for no sign-in: the account the person chose counts as signed in until its vendor refuses a
    // turn on it (Hub::refused_; owner, 2026-11-30: "Stop false signing in please. That's the bug."). Only an account
    // already refused in this run has its card offered again here (models/SignIn.tla Select, then Need). Asking at the
    // choice put a sign-in card on stella's codex-main and left her session dead when nothing had refused it
    // (2026-12-04, server.log "sign-in 118: codex-main: needed").
    if (action.kind == ActionKind::SetAccount && signsIn(info.account) &&
            (refused_.contains(info.account) || selectFault_)) {
        needSignIn(info.account);
    }
    if (announce && responder_ != nullptr && action.kind != ActionKind::SetAccount)
        responder_->settingChanged(action.session, "model: " + (info.model.empty() ? std::string("default") : info.model) +
            ", effort " + (info.effort.empty() ? std::string("default") : info.effort));
    if (changes.empty()) {
        return true;    // already so
    }
    refresh(action.session);
    if (responder_ != nullptr) {
        responder_->configured(action.session, info);
        // Glenn, 2026-12-04: "I would like you to push an implicit \"Please continue\" after I switch to a new
        // account".
        if (switched) responder_->accountSwitched(action.session);
    }
    return true;
}

bool Hub::harnessNamed(SessionId id, const std::string& name) {
    const auto* session = store_.find(id);
    if (session == nullptr) return false;
    auto info = session->info;
    info.harnessName = shortName(name);
    // A merged session's names are lowercase (docs/merge.md), the harness's own among them.
    bool closeAll = false;
    if (!session->transcript.empty() && session->transcript.front() && merge::isBubble(*session->transcript.front()) &&
            (merge::bubbleLabels(session->transcript.front()->text, &closeAll), !closeAll))
        info.harnessName = merge::lowered(info.harnessName);
    if (info == session->info) return false;
    return commit(id, {infoChange(std::move(info))}, nullptr);
}

void Hub::nameFromPrompt(const StoredSession& session, const std::string& prompt, std::vector<SessionChange>& changes) {
    // The info as this step leaves it: a change earlier in the step (a goal set, say) is built on, never undone.
    const SessionInfo* now = &session.info;
    for (const auto& c : changes)
        if (c.info) now = &*c.info;
    if (!now->promptName.empty()) return;
    const auto start = prompt.find_first_not_of(" \t\r\n");
    if (start == std::string::npos || prompt[start] == '/') return;
    auto info = *now;
    info.promptName = shortName(prompt);
    if (!info.promptName.empty()) changes.push_back(infoChange(std::move(info)));
}

bool Hub::storeCommit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client,
                      std::uint64_t num, std::string* why) {
    const std::uint64_t now = goalClock_();
    const bool stamps = now != 0 && std::any_of(changes.begin(), changes.end(),
        [](const SessionChange& c) { return c.entry && c.atMs == 0; });
    if (!stamps) return store_.commit(id, changes, client, num, why);
    std::vector<SessionChange> stamped = changes;
    for (SessionChange& c : stamped)
        if (c.entry && c.atMs == 0) c.atMs = now;
    return store_.commit(id, stamped, client, num, why);
}

bool Hub::commit(SessionId id, const std::vector<SessionChange>& changes, std::string* why) {
    if (changes.empty()) {
        return true;
    }
    if (store_.find(id) == nullptr) {
        if (why != nullptr) {
            *why = "no session " + std::to_string(id);
        }
        return false;
    }
    if (!storeCommit(id, changes, std::string(), 0, why)) {
        return false;
    }
    // What the step said, for attention: an error told in plain words.
    for (const SessionChange& c : changes) {
        if (c.entry && c.entry->closed && c.entry->kind == EntryKind::Notice && c.entry->detailStart != 0)
            attentionEvent(id, AttentionReason::Failed, std::string_view(c.entry->text).substr(0, c.entry->detailStart));
    }
    refresh(id);
    return true;
}

// The window's View (sync/attention.h): what it views now, and that session's mark cleared. A session the server does
// not hold is refused and counted, and the window then views nothing.
bool Hub::viewAction(const Action& action, std::string* why, const std::string& client) {
    if (action.session != 0 && store_.find(action.session) == nullptr) {
        attention_.view(client, 0);
        return counted(action, "a view of session " + std::to_string(action.session) + ", which this server does not "
            "hold", why, client);
    }
    if (!count(action, why, client)) {
        return false;
    }
    for (SessionId cleared : attention_.view(client, action.session)) {
        refresh(cleared);
    }
    return true;
}

void Hub::windowGone(const std::string& client) {
    staleActions_.erase(client);
    attention_.gone(client);
}

bool Hub::attentionEvent(SessionId id, AttentionReason reason, std::string_view text) {
    return attention_.event(id, reason, text);
}

// The AI's last text since the person's last prompt: empty when it said nothing after it.
std::string Hub::lastReply(SessionId id) const {
    const StoredSession* stored = store_.find(id);
    if (stored == nullptr) return {};
    for (auto it = stored->transcript.rbegin(); it != stored->transcript.rend(); ++it) {
        if ((*it)->kind == EntryKind::AI) return (*it)->text;
        if ((*it)->kind == EntryKind::Person || (*it)->kind == EntryKind::Bus) return {};
    }
    return {};
}

// The policy's long turn (server.star decide "long_turn_seconds", config.json attention.long_turn_seconds); 0: none.
std::uint64_t Hub::longTurnMs() const {
    return std::uint64_t(policy::longTurnSeconds(application_, bundlePath_())) * 1000;
}

void Hub::setSessionUsage(SessionId id, const SessionUsage& usage) {
    if (usage.empty()) sessionUsage_.erase(id);
    else sessionUsage_[id] = usage;
}

bool Hub::setOpen(SessionId id, const std::string& text, bool continues, bool peer) {
    if (store_.find(id) == nullptr || text.size() > limits_.text) {
        return false;
    }
    auto it = open_.find(id);
    if (text.empty()) {
        if (it == open_.end()) {
            return false;
        }
        open_.erase(it);
    } else if (it != open_.end() && it->second->text == text && it->second->continues == continues &&
               it->second->peer == peer) {
        return false;
    } else {
        auto open = std::make_shared<SessionEntry>(SessionEntry{EntryKind::AI, text, false, 0, 0, false, continues});
        open->peer = peer;  // peer talk grows hidden from its first word: never drawn, then taken away
        open_[id] = std::move(open);
    }
    refresh(id);
    return true;
}

namespace {
// An absent routing constraint belongs to an unrestricted responder. A missing AI in an installed table
// has no account-capable driver. Its registry can still be edited and its named accounts displayed.
bool canRoute(const std::optional<AccountRoutes>& routes, const std::string& who, const std::string& provider) {
    if (!routes) return true;
    const auto it = routes->find(who);
    return it != routes->end() && it->second == provider;
}
} // namespace

std::vector<std::string> Hub::subscriptionsFor(const std::string& aiName) const {
    std::vector<std::string> pool;
    const auto* who = accounts_ ? accounts_->aiNamed(aiName) : nullptr;
    if (who) {
        const auto routes = responder_ ? responder_->accountRoutes() : std::nullopt;
        for (const auto& name : who->accounts) {
            const auto* account = accounts_->account(name);
            if (account && account->billing == accounts::Billing::Subscription && canRoute(routes, who->name, account->provider))
                pool.push_back(name);
        }
    }
    return pool;
}

std::string Hub::firstAutoAccount(const std::vector<std::string>& pool) const {
    for (const auto& name : pool)
        if (usable(name)) return name;
    // With no usable login, the concrete first choice can show its sign-in card.
    return pool.empty() ? std::string{} : pool.front();
}

std::string Hub::harnessOf(const std::string& account, const std::string& otherwise) const {
    const accounts::Account* a = accounts_ && !account.empty() ? accounts_->account(account) : nullptr;
    return a == nullptr ? otherwise : a->provider;
}

EntryRef Hub::switchNotice(const std::string& account) const {
    const auto* destination = accounts_ ? accounts_->account(account) : nullptr;
    const auto& label = destination && !destination->label.empty() ? destination->label : account;
    std::string text(kAccountSwitchPrefix);
    if (destination && !destination->email.empty()) text += destination->email;
    const auto emailEnd = static_cast<std::uint32_t>(text.size());
    if (emailEnd == kAccountSwitchPrefix.size()) text += label;
    else text += " (" + label + ")";
    return std::make_shared<const SessionEntry>(SessionEntry{EntryKind::Notice, std::move(text), true, emailEnd});
}

// A session's new settings, from the server rather than the person, with the notice that tells it why: one step.
bool Hub::moveTo(SessionId id, const SessionInfo& info, const std::string& notice) {
    std::string failed;
    std::vector<SessionChange> changes{infoChange(info)};
    if (!notice.empty()) changes.push_back({entry(EntryKind::Notice, notice), {}});
    const auto& previous = store_.find(id)->info.account;
    const bool moved = previous != info.account;
    if (!previous.empty() && !info.account.empty() && previous != info.account)
        changes.push_back({switchNotice(info.account), {}});
    if (!storeCommit(id, changes, std::string(), 0, &failed)) {
        return false;
    }
    if (moved) {
        // The server's own move (a rotation, a roster edit): the old account's bubble goes with it, and nothing is
        // asked of the new one (no person asked: sync/credit_checks.h).
        credits_.erase(id);
        allOutSaid_.erase(id);
        checks_.left(id);
    }
    refresh(id);
    if (responder_ != nullptr) {
        responder_->configured(id, info);
    }
    return true;
}

// Every session on an account no longer linked to its AI moves off it; every session whose account's provider
// changed takes its harness. Each is told. A session whose AI is not in the registry is left as it is until its
// AI is back; one whose AI this change took out is told, once, and its responder stops what runs in it. False
// when the store did not take a step.
bool Hub::settle(std::vector<std::string>* report, const std::string& cause, const accounts::Registry* before) {
    for (SessionId id : store_.ids()) {
        const std::string aiName = store_.find(id)->info.aiName;
        const bool was = before != nullptr && before->aiNamed(aiName) != nullptr;
        if (accounts_->aiNamed(aiName) == nullptr) {
            if (was && !removed(id, aiName, cause, report)) {
                return false;
            }
            continue;
        }
        if (!settleOne(id, report, cause, before)) {
            return false;
        }
        if (before != nullptr && !was && responder_ != nullptr) {
            responder_->present(id, true);    // its AI is back: what waits goes on
        }
    }
    return true;
}

// A session whose AI a change took out of ais.json: one server log line (never a transcript entry: AGENTS.md "The
// server writes nothing of its own into a conversation"), then its responder stops what runs in it. Its account,
// instance, transcript and queue are kept as they are.
bool Hub::removed(SessionId id, const std::string& aiName, const std::string& cause,
                  std::vector<std::string>* report) {
    logQuiet(id, aiName, "taken out of ais.json (" + cause + "): its work was stopped and its driver ended; the "
             "session, its transcript and its queued prompts are kept, and go on if it is added again");
    refresh(id);
    if (report != nullptr) {
        report->push_back("session " + std::to_string(id) + " (" + aiName + "): its AI was removed, so its work "
            "was stopped; the session is kept");
    }
    if (responder_ != nullptr) {
        responder_->present(id, false);
    }
    return true;
}

// One session whose AI is in the registry, settled against it.
bool Hub::settleOne(SessionId id, std::vector<std::string>* report, const std::string& cause,
                    const accounts::Registry* before) {
    auto where = [](const accounts::Instance& in) { return "on " + in.machine + " in " + in.dir; };
    SessionInfo info = store_.find(id)->info;
    // A session belongs to one of its AI's instances, or to none when the AI has none. An instance the
    // AI no longer has: the session moves to the AI's default instance (its first), or none, told. No
    // instance while the AI has some: the default. Its instance moved in place (the same name, another
    // machine or directory): told, and its driver follows (Drivers::configured).
    const accounts::AI* fr = accounts_->aiNamed(info.aiName);   // in the registry: settle() saw to it
    const accounts::Instance* in = info.instance.empty() ? nullptr : fr->instance(info.instance);
    const accounts::AI* frBefore = before == nullptr ? nullptr : before->aiNamed(info.aiName);
    const accounts::Instance* inBefore = frBefore == nullptr || in == nullptr ? nullptr :
        frBefore->instance(info.instance);
    std::string instanceNotice;
    if (info.instance.empty() && !fr->instances.empty()) {
        const accounts::Instance& first = fr->instances.front();
        info.instance = first.name;
        instanceNotice = "This session now belongs to " + info.aiName + "'s default instance, " + first.name +
            " (" + where(first) + "): a session belongs to one of its AI's instances (" + cause + ").";
        if (report != nullptr) {
            report->push_back("session " + std::to_string(id) + " (" + info.aiName + "): instance none -> " +
                info.instance);
        }
    } else if (inBefore != nullptr && (inBefore->machine != in->machine || inBefore->dir != in->dir)) {
        instanceNotice = info.aiName + "'s instance " + in->name + " moved (" + cause + "): it was " +
            where(*inBefore) + " and is now " + where(*in) + ". This session's driver restarts there once no "
            "turn is open: in the same directory it resumes the conversation; in another it starts afresh, given "
            "a summary of the conversation so far.";
        if (report != nullptr) {
            report->push_back("session " + std::to_string(id) + " (" + info.aiName + "): instance " +
                in->name + " moved, " + where(*inBefore) + " -> " + where(*in));
        }
    } else if (!info.instance.empty() && in == nullptr) {
        const std::string wasInstance = info.instance;
        info.instance = fr->instances.empty() ? std::string() : fr->instances.front().name;
        instanceNotice = "The instance " + wasInstance + " is no longer one of " + info.aiName + "'s (" +
            cause + "), so this session now belongs to " + (info.instance.empty() ? std::string("none of its "
            "instances") : "its instance " + info.instance) + ". Add an instance to " + info.aiName +
            " in ais.json to choose another.";
        if (report != nullptr) {
            report->push_back("session " + std::to_string(id) + " (" + info.aiName + "): instance " +
                wasInstance + " -> " + (info.instance.empty() ? std::string("none") : info.instance));
        }
    }
    // Its AI's "limit" changed (a reload): told. Tightened, an open turn is stopped now and the driver restarts
    // limited (Supervisor::setLimited); loosened, the driver restarts unlimited once no turn is open. An AI put back
    // in ais.json (frBefore null) takes its record's limit through Drivers::configured like any other start.
    if (frBefore != nullptr && fr->limit != frBefore->limit) {
        instanceNotice += std::string(instanceNotice.empty() ? "" : " ") + info.aiName + " is " +
            (fr->limit ? "now limited to its directory" : "no longer limited to its directory") + " (" + cause +
            "): this session's driver restarts " + (fr->limit ? "limited; a turn already open is stopped now and told to go on." :
            "unlimited once no turn is open; a turn already open finishes as it started.");
        if (report != nullptr) {
            report->push_back("session " + std::to_string(id) + " (" + info.aiName + "): limit " +
                (frBefore->limit ? "true" : "false") + " -> " + (fr->limit ? "true" : "false"));
        }
    }
    // The directories a limited AI is kept out of changed (ais.json "limit_keeps_out"): told in each limited
    // session, whose driver restarts keeping out the new list (Supervisor::setKeepsOut): a turn open is stopped now
    // when more are kept out, and finishes as it started when fewer are.
    if (before != nullptr && before->keepsOut != accounts_->keepsOut &&
        accounts::limitedFor(&*accounts_, info.aiName, info.account)) {
        std::string dirs;
        for (const std::string& d : accounts_->keepsOut) {
            dirs += (dirs.empty() ? "" : ", ") + d;
        }
        instanceNotice += std::string(instanceNotice.empty() ? "" : " ") + "The directories a limited AI is "
            "kept out of, on top of its own, are now " + (dirs.empty() ? std::string("none") : dirs) + " (" + cause +
            "): this session's driver restarts keeping them out; a turn already open is stopped now, and told to go on, if more are "
            "kept out, and otherwise finishes as it started.";
    }
    const std::string was = info.account;
    std::string notice;
    if (info.autoAccount) {
        const auto pool = subscriptionsFor(info.aiName);
        if (pool.size() < 2) {
            info.autoAccount = false;
            notice = "Automatic account selection ended because fewer than two subscription accounts remain linked to " +
                info.aiName + " (" + cause + ").";
        }
        if (std::find(pool.begin(), pool.end(), was) == pool.end()) {
            info.account = firstAutoAccount(pool);
            info.harness = harnessOf(info.account, info.harness);
            if (!notice.empty()) notice += " ";
            notice += info.account.empty() ? "No subscription account is selected." :
                "The selected subscription account is now " + info.account + ".";
        }
    } else if (!was.empty() && !accounts_->linked(info.aiName, was)) {
        info.account = accounts::landing(*accounts_, usableAccounts(), info.aiName);
        info.harness = harnessOf(info.account, info.harness);
        notice = "The account " + was + " is no longer one of " + info.aiName + "'s accounts (" + cause +
            "), so this session now runs on " + (info.account.empty() ? std::string("no account (the harness's own "
            "login)") : "the account " + info.account) + ". Link an account to " + info.aiName + " in "
            "ais.json to choose another.";
    }
    if (info.account == was && info.harness != harnessOf(was, info.harness)) {
        info.harness = harnessOf(was, info.harness);
        if (!notice.empty()) notice += " ";
        notice += "The account " + was + "'s provider is now " + info.harness + " (" + cause + "), so this session "
            "now runs " + info.harness + ".";
    } else if (const auto* row = accounts_->account(was); before && row && row->provider == "claude" &&
               before->account(was) && before->account(was)->email != row->email) {
        notice = "The configured Claude email for " + was + " changed. This session will use the updated login.";
    } else if (notice.empty() && instanceNotice.empty()) {
        return true;
    }
    // An instance that moved, a default instance taken, a limit changed: told in the log (the report), never the
    // transcript (Glenn, 2026-11-29: "if the session is broken, just make the cursor red. the end.").
    if (!instanceNotice.empty() && report != nullptr) {
        report->push_back("session " + std::to_string(id) + " (" + info.aiName + "): " + instanceNotice);
    }
    if (!moveTo(id, info, notice)) {
        return false;
    }
    if (notice.empty()) {
        return true;    // its instance alone moved: said above
    }
    if (report != nullptr) {
        report->push_back("session " + std::to_string(id) + " (" + info.aiName + "): account " + was + " -> " +
            (info.account.empty() ? std::string("none") : info.account) + ", harness " + info.harness);
    }
    return true;
}

namespace {

using AccountIndex = std::map<std::string_view, const accounts::Account*>;

AccountIndex indexAccounts(const accounts::Registry& registry) {
    AccountIndex index;
    for (const auto& account : registry.accounts) {
        index.emplace(account.name, &account);
    }
    return index;
}

std::vector<ServerAI> windowRoster(const accounts::Registry& registry, const AccountIndex& index,
                                      const std::set<std::string>* refused = nullptr, bool canSignIn = false,
                                      const std::optional<AccountRoutes>& routes = {},
                                      const std::map<std::string, Hub::Health>* health = nullptr,
                                      const Hub* shown = nullptr) {
    std::vector<ServerAI> ais;
    ais.reserve(registry.ais.size());
    for (const auto& f : registry.ais) {
        ServerAI& row = ais.emplace_back(ServerAI{f.name});
        if (health != nullptr) {
            if (const auto h = health->find(f.name); h != health->end()) {
                row.readiness = h->second.readiness;
                if (h->second.readiness == Readiness::NotReady) {
                    row.readyReason = h->second.reason;
                    row.readyFix = h->second.fix;
                }
            }
        }
        row.accounts.reserve(f.accounts.size());
        std::size_t subscriptions = 0;
        for (const auto& name : f.accounts) {
            if (const auto a = index.find(name); a != index.end()) {
                // Measure admission with every optional sign-in bit set.
                // Needs a sign-in only once its vendor refused it in this run (Hub::refused_): unknown is signed in.
                const bool needs = !refused || (canSignIn && hasSignIn(a->second->provider) &&
                                                 refused->contains(name));
                row.accounts.push_back({name, a->second->label, needs,
                                        shown != nullptr ? shown->shownEmail(*a->second) : a->second->email});
                if (a->second->billing == accounts::Billing::Subscription && canRoute(routes, f.name, a->second->provider))
                    ++subscriptions;
            }
        }
        row.canAutoAccount = subscriptions > 1;
    }
    return ais;
}

} // namespace

std::string accountRosterProblem(const accounts::Registry& registry) {
    const auto index = indexAccounts(registry);
    const char* problem = "ais.json: the linked account choices exceed the window roster budget "
                          "(3 MiB on the wire or 12 MiB decoded); shorten repeated account labels or emails in accounts.json "
                          "or remove links from ais.json";
    std::size_t textBytes = 0;
    std::size_t rows = 0;
    for (const auto& f : registry.ais) {
        textBytes += f.name.size();
        rows++;
        for (const auto& name : f.accounts) {
            if (const auto account = index.find(name); account != index.end()) {
                // Each string is written inline for every link. Check before expanding shared
                // account metadata into thousands of distinct entries in memory.
                textBytes += name.size() + account->second->label.size() + account->second->email.size();
                rows++;
                if (textBytes > codec::kRosterWireBytes) {
                    return problem;
                }
            }
        }
    }
    // Small rosters are far below both generated sizes even with per-field framing, aligned
    // string storage, and replacement of invalid UTF-8. Measure all larger ones with the real codec.
    if (rows <= 1024 && textBytes <= 64 * 1024) {
        return {};
    }
    return codec::rosterFits(windowRoster(registry, index)) ? "" : problem;
}

std::vector<std::string> Hub::useAccounts(accounts::Registry registry, AccountsKeeper* keeper) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    if (auto problem = accountRosterProblem(registry); !problem.empty()) {
        return {std::move(problem)};
    }
    // The Mock provider, on a server that does not serve it (serveMock): taken out before anything is shown, and the
    // files committed without it, so a Mock tab an older build saved goes and stays gone.
    const std::vector<std::string> mock = mockServed_ ? std::vector<std::string>{} : accounts::withoutMock(&registry);
    std::vector<std::string> report;
    if (!mock.empty() && keeper != nullptr) {
        std::string failed;
        if (!keeper->keep(registry, std::string(accounts::kMockTakenOut), &failed)) {
            report.push_back("the Mock provider is not served, but taking it out of accounts.json and ais.json was not "
                "committed (" + failed + "): it is left out until the next start commits it");
        }
    }
    for (const std::string& line : mock) {
        report.push_back("took out " + line + ": " + std::string(accounts::kMockTakenOut));
    }
    if (startedMs_ == 0) startedMs_ = goalClock_();
    take(std::move(registry));
    keeper_ = keeper;
    settle(&report, "as the server started");
    return report;
}

bool Hub::applyAccounts(const accounts::Registry& given, const std::string& message, std::vector<std::string>* report) {
    // A hand edit that adds the Mock provider to a server that does not serve it: applied without it, and said.
    accounts::Registry next = given;
    const std::vector<std::string> mock = mockServed_ ? std::vector<std::string>{} : accounts::withoutMock(&next);
    std::vector<std::string> lines = accounts::problems(next);
    if (lines.empty()) {
        if (auto problem = accountRosterProblem(next); !problem.empty()) {
            lines.push_back(std::move(problem));
        }
    }
    std::string failed;
    if (lines.empty() && keeper_ != nullptr && !keeper_->keep(next, message, &failed)) {
        lines.push_back(failed);
    }
    if (!lines.empty()) {
        if (report != nullptr) {
            *report = std::move(lines);
        }
        return false;
    }
    // With none held before (the committed files did not read at the start), no AI was known to be in or out: the
    // sessions are settled as at a start, and then each is told, from `next` alone, whether its AI is in it. It is
    // never diffed against an empty registry, which would read every AI as put back (models/Supervisor.tla Learn).
    const bool unknown = !accounts_;
    const accounts::Registry before = accounts_ ? *accounts_ : accounts::Registry{};
    lines = accounts::changes(before, next);
    take(next);
    const std::string cause = "the accounts and AIs were changed: " + message;
    if (!settle(&lines, cause, unknown ? nullptr : &before)) {
        lines.push_back("the store failed while the sessions were moved, so the server stops; at its next start it "
            "moves them, against what was committed");
    } else if (unknown && responder_ != nullptr) {
        for (SessionId id : store_.ids()) {
            responder_->present(id, isPrimary(id) || accounts_->aiNamed(store_.find(id)->info.aiName) != nullptr);
        }
    }
    for (const std::string& line : mock) {
        lines.push_back("left out " + line + ": " + std::string(accounts::kMockTakenOut));
    }
    if (report != nullptr) {
        *report = std::move(lines);
    }
    return true;    // committed: applied, whatever the store did after
}

// The registry becomes `next`; an account it no longer holds loses its sign-in, and one it did not hold before is
// probed (probeSignInWith).
// Two email addresses the same, as Claude compares them: ASCII letters in either case, nothing else folded.
static bool sameAddress(const std::string& a, const std::string& b) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
    return !a.empty() && a.size() == b.size() &&
        std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}

void Hub::ownClaudeEmail(std::string email) {
    if (email == ownClaudeEmail_) return;
    ownClaudeEmail_ = std::move(email);
    if (accounts_) stateAIs();
}

std::string Hub::shownEmail(const accounts::Account& account) const {
    if (!account.email.empty()) return account.email;
    if (account.provider != "claude" || ownClaudeEmail_.empty() || !accounts_) return std::string();
    // The machine's own login is one account's: the only Claude account here without an email, and only while no
    // account has that email already (it is then that one's).
    for (const accounts::Account& other : accounts_->accounts) {
        if (sameAddress(other.email, ownClaudeEmail_)) return std::string();
        if (other.name != account.name && other.provider == "claude" && other.email.empty()) return std::string();
    }
    return ownClaudeEmail_;
}

static bool sameLogin(const accounts::Account* previous, const accounts::Account& current) {
    return previous && previous->provider == current.provider &&
        (current.provider != "claude" || previous->email == current.email);
}

void Hub::take(accounts::Registry next) {
    std::optional<accounts::Registry> was = std::move(accounts_);
    accounts_ = std::move(next);
    if (primary_) {
        const auto& info = store_.find(*primary_)->info;
        const auto* account = accounts_->account(info.account);
        if (!account || account->provider != info.harness || account->billing != accounts::Billing::Subscription)
            clearPrimary();
    }
    std::erase_if(creditsAvailable_, [&](const auto& name) {
        const auto* current = accounts_->account(name);
        return !current || !was || !sameLogin(was->account(name), *current);
    });
    std::erase_if(quota_, [&](const auto& item) {
        const auto* current = accounts_->account(item.first);
        return !current || !was || !sameLogin(was->account(item.first), *current);
    });
    // What was known of an account's credits goes with its login, as its quota does, and a bubble drawn from it.
    if (was) {
        for (const accounts::Account& before : was->accounts) {
            const auto* current = accounts_->account(before.name);
            if (!current || !sameLogin(&before, *current)) refreshAll(checks_.forget(before.name));
        }
    }
    for (auto it = signedIn_.begin(); it != signedIn_.end();) {
        const auto* current = accounts_->account(*it);
        const auto* previous = was ? was->account(*it) : nullptr;
        it = !current || (previous && !sameLogin(previous, *current))
            ? signedIn_.erase(it) : std::next(it);
    }
    // A refusal of an account removed, or now another login, is forgotten: the new login is unknown, so signed in.
    std::erase_if(refused_, [&](const std::string& name) {
        const auto* current = accounts_->account(name);
        const auto* previous = was ? was->account(name) : nullptr;
        return !current || (previous && !sameLogin(previous, *current));
    });
    for (const accounts::Account& a : accounts_->accounts) {
        const accounts::Account* before = was ? was->account(a.name) : nullptr;
        if (sameLogin(before, a)) {
            if (a.requiresVerifiedEmail() && signedIn_.contains(a.name) && (!probe_ || !probe_(a))) {
                signedIn_.erase(a.name);
            }
        } else {
            if (before && a.requiresVerifiedEmail()) secretEffects(desk_.retireLogin(a.name, loginFile(a.provider)));
            if (probe_ && probe_(a)) signedIn_.insert(a.name);
        }
    }
    stateAIs();
    // A flow for an account removed, or now of another provider, ends with it.
    for (const SignInOffer& o : signIns_.offers()) {
        const accounts::Account* a = accounts_->account(o.account);
        if (!a || (was && !sameLogin(was->account(o.account), *a))) {
            signInEffects(signIns_.signedIn(o.account));
        }
    }
    needAll();
}

std::set<std::string> Hub::usableAccounts() const {
    std::set<std::string> out;
    if (accounts_) {
        for (const accounts::Account& a : accounts_->accounts) {
            if (!refused_.contains(a.name)) out.insert(a.name);
        }
    }
    return out;
}

bool Hub::needsVerifiedLogin(const accounts::Account& account) {
    if (!account.requiresVerifiedEmail()) return false;
    if (!refused_.contains(account.name) && probe_ && probe_(account)) return false;
    reportSignedIn(account.name, false);
    return true;
}

void Hub::setVerifiedQuota(const std::string& account, int weekly, int fable, int shortWindow, bool credits) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    if (credits) creditsAvailable_.insert(account);
    else creditsAvailable_.erase(account);
    auto window = [&](unsigned minutes, const std::string& model, int value) {
        if (value >= 0 && value <= 100) reportQuota(account, minutes, static_cast<unsigned>(value), model);
        else if (auto it = quota_.find(account); it != quota_.end()) it->second.erase({minutes, model});
    };
    window(10080, "", weekly);
    window(10080, "Fable", fable);
    window(300, "", shortWindow);
}

void Hub::reportQuota(const std::string& account, unsigned minutes, unsigned percent, const std::string& model) {
    friendsChanged();   // credits left: what friends read (serveFriendNotes)
    const auto* row = accounts_ ? accounts_->account(account) : nullptr;
    if (!row || row->billing != accounts::Billing::Subscription || percent > INT32_MAX) return;
    auto& windows = quota_[account];
    // Window 0 is the "reached its limit" mark a usage-limit stop leaves (Drivers). Any later reading under 100% of a
    // real window means the account is usable again (a reset), so the mark goes; otherwise it showed "0% left" forever.
    if (minutes != 0 && percent < 100) windows.erase({0u, std::string{}});
    const auto window = std::pair{minutes, model};
    if (windows.size() < 16 || windows.contains(window))
        windows[window] = {percent, goalClock_()};
}

// An account whose usage can be looked up outside a turn (Server::usageCommand): a signed-in Claude subscription with
// a verified email, or a Codex one. A Claude slot with no email, Grok, Muse and Antigravity say what they say only on
// their own turns, and an API-billed account has no included usage: none is asked at a switch (docs/accounts.md,
// "Credits at a switch").
bool Hub::lookable(const std::string& account) const {
    const auto* row = accounts_ ? accounts_->account(account) : nullptr;
    return row && row->billing == accounts::Billing::Subscription && signedIn_.contains(account) &&
        (row->requiresVerifiedEmail() || row->provider == "codex" || row->provider == "antigravity");
}

std::uint64_t Hub::creditsNow() {
    checks_.reuseFor(std::uint64_t(policy::creditsReuseSeconds(application_, bundlePath_())) * 1000);
    return goalClock_();
}

void Hub::refreshAll(const std::vector<SessionId>& ids) {
    for (SessionId id : ids) {
        if (store_.find(id) != nullptr) refresh(id);
    }
}

Credits Hub::rawCredits(SessionId id, const std::string& account) const {
    const auto it = credits_.find(id);
    Credits out = it == credits_.end() ? Credits{} : it->second;
    if (!out.out) {
        if (const auto shown = checks_.shown(id, account, goalClock_()))
            out = Credits{true, shown->resetAt, creditsAccountText(shown->account)};
    }
    return out;
}

void Hub::clearAccountCredits(const std::string& account, std::vector<SessionId>& changed) {
    if (account.empty()) return;
    const std::string text = creditsAccountText(account);
    for (auto it = credits_.begin(); it != credits_.end();) {
        const StoredSession* s = store_.find(it->first);
        if ((s && s->info.account == account) || (!text.empty() && it->second.account == text)) {
            changed.push_back(it->first);
            it = credits_.erase(it);
        } else {
            ++it;
        }
    }
}

// /usage's rows for session `id` (applyMessage, answerPendingUsage): its account's readings, how its last lookup ended
// and its session's own usage. `look`: the person asks now, so a lookup may start (CreditChecks::ask, at most one per
// account per five minutes); false only reads. Returns the account whose answer waits for its lookup: one running now
// with no reading to show, which the person is answered with when it ends (Glenn, 2026-12-07, of "Looking up usage now
// (up to 15 s); ask /usage again in a moment": "that's also not OK"); empty when the answer is ready now.
std::string Hub::usageState(SessionId id, const StoredSession& session, policy::MessageState& state, bool look) {
    std::string waitsFor;
    if (accounts_) {
        const auto now = goalClock_();
        const auto* row = accounts_->account(session.info.account);
        if (row && row->provider == session.info.harness && row->billing == accounts::Billing::Subscription) {
            state.creditsAvailable = creditsAvailable_.contains(row->name);
            // The person looks: the server looks the account's usage up now (Server::refreshSubscriptionUsage).
            // Any signed-in subscription is handed over, as before; the server answers at once for one that has
            // no lookup (Server::usageCommand).
            const bool signedIn = signedIn_.contains(row->name);
            const bool flying = signedIn && (look ? checks_.ask(row->name, creditsNow())
                                                  : checks_.flying().contains(row->name));
            const auto sample = quota_.find(row->name);
            // A reading /usage shows: any window but the limit mark (window 0, which Drivers leaves at a usage-limit
            // stop); for Claude its weekly window or a per-model one (conversation.star).
            const bool reading = sample != quota_.end() && std::any_of(sample->second.begin(), sample->second.end(),
                [&](const auto& w) {
                    return w.first.first != 0 &&
                        (row->provider != "claude" || !w.first.second.empty() || w.first.first == 10080);
                });
            // How the account's last lookup ended, handed to the policy as state; the shipped usage card shows none of
            // it (AGENTS.md "The usage card", locked 2026-12-08): the server log has it. Grok and Muse have none.
            if (row->provider == "claude" || row->provider == "codex" || row->provider == "antigravity") {
                policy::UsageLookupState lookup;
                lookup.limitSeconds = kUsageLookupSeconds;
                if (!signedIn) {
                    lookup.state = "no_lookup";
                    lookup.why = "not_signed_in";
                } else if (flying && look) {
                    lookup.state = "running";
                    if (!reading) waitsFor = row->name;
                } else if (flying) {
                    // Past its time limit and still not ended (answerPendingUsage from creditsTick): told as timed out.
                    lookup.state = "timed_out";
                } else if (const auto ended = lookupEnds_.find(row->name); ended != lookupEnds_.end()) {
                    lookup.state = lookupEndWord(ended->second.first.how);
                    lookup.code = ended->second.first.code;
                    lookup.why = ended->second.first.why;
                    lookup.agoSeconds = (std::max(now, ended->second.second) - ended->second.second) / 1000;
                }
                lookup.nextSeconds = (checks_.waitBeforeLookup(row->name, now) + 999) / 1000;
                state.usageLookup = std::move(lookup);
            }
            if (sample == quota_.end() || sample->second.empty()) {
                state.usage.push_back({row->provider, row->name, 0, -1, 0, {}, true});
            } else {
                for (const auto& [window, value] : sample->second)
                    state.usage.push_back({row->provider, row->name, int(window.first), int(value.percent),
                        (std::max(now, value.observedMs) - value.observedMs) / 60000, window.second, true});
            }
        }
    }
    if (const auto su = sessionUsage_.find(id); su != sessionUsage_.end() && !su->second.empty()) {
        policy::MessageState::SessionUsageInfo info;
        info.contextUsed = su->second.contextUsed;
        info.contextWindow = su->second.contextWindow;
        info.inputTokens = su->second.inputTokens;
        info.outputTokens = su->second.outputTokens;
        info.cachedTokens = su->second.cacheReadTokens + su->second.cacheWriteTokens;
        info.hasTokens = su->second.hasTokens;
        if (su->second.costUsd)
            info.costTenThousandths = static_cast<std::uint64_t>(std::llround(*su->second.costUsd * 10000.0));
        state.sessionUsage = std::move(info);
    }
    return waitsFor;
}

// The /usage answers waiting on `account`'s lookup (its end: usageLooked), or with none (creditsTick), each waiting
// past the lookup's time limit and a margin: each answered now, as the person's /usage would be, in its session. True
// when one was.
bool Hub::answerPendingUsage(const std::string* account) {
    const auto now = goalClock_();
    const std::uint64_t limit = (std::uint64_t(kUsageLookupSeconds) + kUsageAnswerMarginSeconds) * 1000;
    std::vector<PendingUsage> due;
    std::erase_if(pendingUsage_, [&](const PendingUsage& p) {
        const bool ready = account ? p.account == *account : now < p.askedMs || now - p.askedMs >= limit;
        if (ready) due.push_back(p);
        return ready;
    });
    bool answered = false;
    for (const PendingUsage& p : due) {
        const StoredSession* session = store_.find(p.session);
        if (session == nullptr) continue;
        const std::string text = "/usage";
        policy::MessageState state{text, session->info.aiName, session->info.model, session->queue.size(),
            session->driver.openTurn != 0, session->info.effort, session->info.harness,
            responder_ ? responder_->catalog(session->info) : std::string{}};
        if (const auto* row = accounts_ ? accounts_->account(session->info.account) : nullptr) {
            state.accountEmail = row->email;
            state.loginState = usable(row->name) ? "signed in" : (signsIn(row->name) ? "signed out" : "unconfirmed");
        }
        usageState(p.session, *session, state, false);
        policy::MessagePlan plan;
        std::string refused;
        const auto path = bundlePath_();
        bool planned = policy::messagePlan(application_, path, false, "send", state, plan, refused);
        if (planned && !path.empty() && (plan.delivery != policy::Delivery::None || plan.notices.empty()))
            planned = policy::messagePlan(application_, {}, false, "send", state, plan, refused);
        // The usage card shows only a known percentage (AGENTS.md "The usage card", locked): an answer with none, or a
        // policy that failed, draws nothing and is the log's alone.
        if (!planned || plan.notices.empty()) {
            logQuiet(p.session, session->info.aiName, !planned ? "/usage was not answered: " + refused :
                                                                 "/usage: no usage percentage known, nothing shown");
            continue;
        }
        std::vector<SessionChange> notices;
        for (const auto& notice : plan.notices) notices.emplace_back(answer(notice), std::string());
        std::string why;
        if (!commitNoticeOrdered(p.session, *session, notices, {}, 0, &why)) {
            std::fprintf(stderr, "nexus-server: /usage in session %llu was not answered: %s\n",
                         static_cast<unsigned long long>(p.session), why.c_str());
            continue;
        }
        refresh(p.session);
        answered = true;
    }
    return answered;
}

bool Hub::usageLooked(const std::string& account, const std::optional<UsageReading>& reading,
                      const UsageLookupEnd& end) {
    if (end.how != LookupEnd::None) lookupEnds_[account] = {end, goalClock_()};
    const auto* row = accounts_ ? accounts_->account(account) : nullptr;
    CreditVerdict verdict = CreditVerdict::Unknown;
    std::uint64_t resetAt = 0;
    if (reading && lookable(account)) {
        const bool codex = row->provider == "codex";
        const bool agy = row->provider == "antigravity";
        setVerifiedQuota(account, reading->weekly, reading->fable, reading->shortWindow,
                         (codex || agy) && reading->beyond);
        for (const auto& bucket : reading->buckets) {
            if (bucket.usedPercent <= 100) reportQuota(account, bucket.minutes, bucket.usedPercent, bucket.model);
        }
        const auto read = [](int value) { return value >= 0 && value <= 100; };
        const bool anyBucket = !reading->buckets.empty();
        const bool allBucketsOut = anyBucket && std::all_of(reading->buckets.begin(), reading->buckets.end(),
            [](const QuotaBucket& b) { return b.usedPercent >= 100; });
        const bool any = read(reading->weekly) || read(reading->shortWindow) || anyBucket;
        const bool used = (read(reading->weekly) && reading->weekly >= 100) ||
            (read(reading->shortWindow) && reading->shortWindow >= 100) ||
            (agy && !read(reading->weekly) && !read(reading->shortWindow) && allBucketsOut);
        if (used && reading->beyond) verdict = (codex || agy) ? CreditVerdict::Available : CreditVerdict::Unknown;
        else if (used) verdict = CreditVerdict::Out;
        else if (any) verdict = CreditVerdict::Available;
        if (verdict == CreditVerdict::Out) resetAt = reading->resetAt;
    }
    auto changed = checks_.answered(account, verdict, resetAt, creditsNow(), true);
    if (verdict == CreditVerdict::Available) clearAccountCredits(account, changed);
    refreshAll(changed);
    const bool answered = answerPendingUsage(&account);
    return !changed.empty() || answered;
}

bool Hub::reportLimit(const std::string& account, std::uint64_t resetAt) {
    const auto* row = accounts_ ? accounts_->account(account) : nullptr;
    if (!row || row->billing != accounts::Billing::Subscription) return false;
    const auto changed = checks_.answered(account, CreditVerdict::Out, resetAt, creditsNow(), false);
    refreshAll(changed);
    return !changed.empty();
}

bool Hub::reportAnswered(SessionId id, const std::string& account) {
    allOutSaid_.erase(id);
    if (!account.empty()) {
        if (auto q = quota_.find(account); q != quota_.end() && q->second.erase({0u, std::string{}}) > 0)
            friendsChanged();
    }
    auto changed = checks_.turnAnswered(id, account, creditsNow());
    clearAccountCredits(account, changed);
    refreshAll(changed);
    return !changed.empty();
}

bool Hub::creditsTick() {
    const auto changed = checks_.tick(goalClock_());
    refreshAll(changed);
    const bool answered = answerPendingUsage(nullptr);
    return !changed.empty() || answered;
}

// A reset time in words for the log: UTC, to the minute.
std::string Hub::resetText(std::uint64_t resetAt) const {
    if (resetAt == 0 || resetAt > CreditChecks::kMaxResetAt) return "no reset time known";
    const std::uint64_t minutes = resetAt / 60, days = minutes / 1440;
    // Civil date from days since 1970 (Howard Hinnant's days_to_civil): no clock, no time zone database.
    const std::uint64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    const std::uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const std::uint64_t day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    const std::uint64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    char text[40];
    std::snprintf(text, sizeof text, "%04llu-%02llu-%02llu %02llu:%02llu UTC", static_cast<unsigned long long>(year),
        static_cast<unsigned long long>(month), static_cast<unsigned long long>(day),
        static_cast<unsigned long long>(minutes % 1440 / 60), static_cast<unsigned long long>(minutes % 60));
    return text;
}

void Hub::reportSignedIn(const std::string& account, bool signedIn) {
    if (accounts_ && accounts_->account(account) == nullptr) {
        return;
    }
    const auto* accountRow = accounts_ ? accounts_->account(account) : nullptr;
    if (signedIn && accountRow && accountRow->requiresVerifiedEmail()) {
        signedIn = probe_ && probe_(*accountRow);
    }
    if (signedIn) {
        const bool cleared = refused_.erase(account) > 0;
        if ((signedIn_.insert(account).second || cleared) && accounts_) stateAIs();
        switchSignedIn(account);
        // Signed in otherwise (a paste, its driver): a flow for it ends, its process ended.
        if (signIns_.live(account)) {
            signInEffects(signIns_.signedIn(account));
        }
        return;
    }
    // A verified Claude login the server can renew is checked before anyone is asked to sign in: an ended access
    // token is no lost login (docs/secrets.md "Renewing a Claude login").
    if (accountRow && accountRow->requiresVerifiedEmail() && checkLogin_ && checkLogin_(*accountRow)) return;
    creditsAvailable_.erase(account);
    quota_.erase(account);
    lookupEnds_.erase(account);
    refreshAll(checks_.forget(account));
    const bool refusedNow = refused_.insert(account).second;
    if ((signedIn_.erase(account) || refusedNow) && accounts_) stateAIs();
    // An account whose provider signs in in the app: a flow, one browser sign-in, unless one is live or a login for it
    // is held already.
    if (signsIn(account)) {
        needSignIn(account);
        return;
    }
    // An account with no login it can use: nexus itself asks for it in the window (docs/secrets.md), one paste, unless
    // a request for it is open, or its value held, already. With no window that can take one, the ask is refused at
    // once and logged.
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (secretKeeper_ == nullptr || a == nullptr || loginFile(a->provider).empty() || desk_.busy(account)) {
        return;
    }
    const LoginAsk la = loginAsk_ ? loginAsk_(*a) : LoginAsk{true, account + " has no login it can use: paste its " +
                                                                   loginFile(a->provider) + " to sign it in"};
    if (la.ask) {
        askSecret(SecretAsker{}, account, loginFile(a->provider), la.text);
    } else {
        tellAccount(account, la.text);
    }
}

void Hub::needsSignIn(const std::string& account, const std::string& why) {
    if (accounts_ && accounts_->account(account) == nullptr) {
        return;
    }
    creditsAvailable_.erase(account);
    quota_.erase(account);
    lookupEnds_.erase(account);
    refreshAll(checks_.forget(account));
    const bool refusedNow = refused_.insert(account).second;
    if ((signedIn_.erase(account) || refusedNow) && accounts_) stateAIs();
    if (signsIn(account)) {
        needSignIn(account);
        return;
    }
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (secretKeeper_ != nullptr && a != nullptr && !loginFile(a->provider).empty() && !desk_.busy(account)) {
        askSecret(SecretAsker{}, account, loginFile(a->provider), why);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// In-app sign-in

void Hub::signInWith(SignInHooks hooks, std::string host) {
    signInHooks_ = std::move(hooks);
    signIns_.setHost(std::move(host));
    if (accounts_) stateAIs();
    needAll();
}

bool Hub::signsIn(const std::string& account) const {
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    return signInHooks_.has_value() && secretKeeper_ != nullptr && a != nullptr && hasSignIn(a->provider);
}

// Every account that signs in in the app and has no login: a flow each (none for one live or held already).
void Hub::needAll() {
    if (!signInHooks_ || !accounts_) {
        return;
    }
    for (const accounts::Account& a : accounts_->accounts) {
        if (!a.signInOnUse && refused_.contains(a.name) && signedIn_.count(a.name) == 0 && signsIn(a.name)) {
            needSignIn(a.name);
        }
    }
}

bool Hub::pasteInstead() const {
    return signInHooks_ && signInHooks_->takers && takers_ && takers_() && !signInHooks_->takers();
}

void Hub::askPasteLogin(const std::string& account) {
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (a == nullptr || signedIn_.count(account) != 0 || loginFile(a->provider).empty() || desk_.busy(account)) {
        return;
    }
    // At most 64 + 95 bytes, inside kSecretWhyBytes.
    askSecret(SecretAsker{}, account, loginFile(a->provider), account + " has no login, and this nexus window is too "
              "old to sign in in the browser: paste its " + loginFile(a->provider));
}

void Hub::needSignIn(const std::string& account) {
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (a == nullptr || signedIn_.count(account) != 0 || signIns_.live(account) || desk_.busy(account)) {
        return;
    }
    if (pasteInstead() && !a->requiresVerifiedEmail()) {
        askPasteLogin(account);
        return;
    }
    // The id first, durable, so that it is never minted again, across restarts.
    const std::uint64_t id = store_.applied(kSignInIdsClient) + 1;
    std::string failed;
    if (!storeCommit(0, {}, kSignInIdsClient, id, &failed)) {
        if (secretEvents_ != nullptr) {
            secretEvents_->signInLogged(account + ": a sign-in was not started: its id was not kept: " + failed);
        }
        return;
    }
    signInEffects(signIns_.need(id, account, a->provider));
}

bool Hub::requestSignIn(const std::string& account, std::string* said) {
    if (!accounts::isName(account)) {
        *said = "an account is a name (letters, digits, '-', '_' and '.', at most 64)";
        return false;
    }
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (a == nullptr) {
        *said = "no account " + account + " is set up in accounts.json (docs/accounts.md)";
        return false;
    }
    if (!hasSignIn(a->provider)) {
        *said = account + "'s provider, " + a->provider + ", does not sign in in nexus's window";
        return false;
    }
    if (!signsIn(account)) {
        *said = "this server does not sign accounts in in the window";
        return false;
    }
    if (!needsVerifiedLogin(*a) && signedIn_.count(account) != 0) {
        *said = "signed in";
        return true;
    }
    if (a->requiresVerifiedEmail() && pasteInstead()) {
        *said = "Open an updated nexus window to verify " + a->email + " in the browser.";
        return false;
    }
    const bool before = desk_.busy(account);
    needSignIn(account);
    *said = before ? "needs sign-in: its login is being stored, or asked for by a paste" :
        signIns_.live(account) ? "needs sign-in: the person signs it in in the browser from nexus's window" :
        desk_.busy(account) ? "needs sign-in: the person pastes its login in nexus's window, which is too old to "
                              "sign in in the browser" :
        "needs sign-in: it could not be asked for now (server.log says why)";
    return true;
}

void Hub::signInUrl(const std::string& account, std::uint64_t id, const SecretValue& url) {
    signInEffects(signIns_.url(account, id, url));
}

void Hub::signInCodeWanted(const std::string& account, std::uint64_t id) {
    signInEffects(signIns_.codeWanted(account, id));
}

void Hub::signInPastePage(const std::string& account, std::uint64_t id, const SecretValue& url) {
    signInEffects(signIns_.pastePage(account, id, url));
}

void Hub::signInPrinted(const std::string& account, const SecretValue& token) {
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (!a || a->provider != "claude" || a->requiresVerifiedEmail() || !secretKeeper_) {
        return;
    }
    const auto flow = signIns_.flowOf(account);
    const bool running = flow && signInRunning(flow->second);
    // The re-check: a subscription's login, not an API key (nor anything else the process printed).
    if (!isSubscriptionToken(token)) {
        if (!running) {
            if (secretEvents_ != nullptr) {
                secretEvents_->signInLogged(account + ": a sign-in's process printed, after its sign-in ended, a "
                                            "login that is not a subscription's: dropped");
            }
            return;
        }
        SignInEffects e = signIns_.exited(account, flow->first, "it printed a login that is not a subscription's");
        signInEffects(e);
        if (signInHooks_ && signInHooks_->stop) {
            signInHooks_->stop(account);
        }
        return;
    }
    // In time, the flow is captured; late (its deadline passed while the browser was sent back, or in the grace after
    // its process was told to end), the login is stored all the same and the account signed in: the person signed in,
    // and asking again would be the bug (models/SignIn.tla Print, EveryPrintTaken).
    SignInEffects e;
    signIns_.printed(account, &e);
    signInEffects(e);
    // Straight into the one-chance store, as a request of nexus's own (never in any window's state): stored when
    // durable, else held and written again; never dropped.
    const std::uint64_t id = store_.applied(kSecretIdsClient) + 1;
    std::string failed;
    if (!storeCommit(0, {}, kSecretIdsClient, id, &failed)) {
        // The store has failed (and the server stops): the login is written all the same, never dropped. Its id names
        // it in this server's memory alone.
        if (secretEvents_ != nullptr) {
            secretEvents_->signInLogged(account + ": the login's request id was not kept (" + failed +
                                        "); it is written all the same");
        }
    }
    secretEffects(desk_.capture(id, account, loginFile(a->provider), token, *secretKeeper_, clock_ ? clock_() : 0));
    // Refused as not of the login's shape: the account needs a fresh sign-in.
    if (signedIn_.count(account) == 0 && !desk_.busy(account)) {
        needSignIn(account);
    }
}

void Hub::signInEnrolled(const std::string& account, const std::string& provider, std::uint64_t id) {
    const auto flow = signIns_.flowOf(account);
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (!flow || flow->first != id || !signInRunning(flow->second) || a == nullptr || a->provider != provider) {
        return;
    }
    // A Claude account with no email set learns it from the login: the identity Claude reported for it. One that is
    // another Claude account's email is that account's login, never this one's: refused, and the login removed.
    const bool learn = a->provider == "claude" && a->email.empty() && identity_;
    std::string identity;
    if (learn) {
        identity = identity_(*a);
        std::string refused;
        if (identity.empty()) {
            refused = "Claude did not report who signed in";
        }
        for (const accounts::Account& other : accounts_->accounts) {
            if (refused.empty() && other.name != account && other.provider == "claude" &&
                    sameAddress(other.email, identity)) {
                refused = "this browser signed in as " + identity + ", which is " + other.name + "'s login. Sign out "
                    "of " + identity + " in the browser, or choose another identity, and sign in to " + account +
                    " again";
            }
        }
        if (!refused.empty()) {
            if (signOut_) signOut_(*a);
            // Nothing is written into a conversation: the server log says it (AGENTS.md; Glenn, 2026-12-04). The
            // sign-in card asks again (signInExited, needSignIn).
            const std::string said = "Could not sign in to " + account + ": " + refused;
            if (quietLog_) quietLog_("account " + account + ": " + said);
            if (secretEvents_ != nullptr) secretEvents_->logged(SecretLog{0, account, "login", said + "."});
            // The switch the person asked for did not happen: the sessions waiting on it are told, with a cause of
            // their own (KEEP: silent, the person believes the work and the billing moved).
            dropSwitches(account, "The sign-in to " + account + " was refused (" + refused + ")");
            signInExited(account, id, refused);
            return;
        }
    } else if (!probe_ || !probe_(*a)) {
        signInExited(account, id, "the provider did not confirm this account's enrollment");
        return;
    }
    SignInEffects effects;
    signIns_.printed(account, &effects);
    signInEffects(effects);
    if (learn) {
        accounts::Registry next = *accounts_;
        for (accounts::Account& row : next.accounts) {
            if (row.name == account) row.email = identity;
        }
        const std::string message = "the account " + account + " signed in as " + identity + " (its email, recorded)";
        std::string failed;
        if (keeper_ != nullptr && !keeper_->keep(next, message, &failed)) {
            tellAccount(account, "Signed in to " + account + " as " + identity + ", but its email was not recorded (" +
                        failed + "), so the login is not used. Sign in again.");
            if (signOut_ && accounts_->account(account)) signOut_(*accounts_->account(account));
            reportSignedIn(account, false);
            return;
        }
        take(std::move(next));
    }
    reportSignedIn(account, true);
    if (responder_ != nullptr) {
        responder_->signedIn(account);
    }
    if (const accounts::Account* now = accounts_->account(account); now && now->provider == "claude" &&
            !now->email.empty() && signedIn_.contains(account)) {
        noteAccount(account, "Signed in to " + account + " as " + now->email + ".");
    }
}

// The person signed in as another of the accounts here than the one the sign-in was started for. The login is that
// account's and the helper kept it there, so that account is signed in and the conversations that asked move to it:
// nothing is refused and nothing is asked again (Glenn, 2026-12-01: "nexus says 'sign in with this account', i go to
// the browser and sign in to that account. the end." and "Stop with the silly cross-account shit.").
void Hub::signInEnrolledAs(const std::string& asked, const std::string& actual, const std::string& provider,
                           std::uint64_t id) {
    const auto flow = signIns_.flowOf(asked);
    const accounts::Account* a = accounts_ ? accounts_->account(asked) : nullptr;
    if (!flow || flow->first != id || !signInRunning(flow->second) || a == nullptr || a->provider != provider) {
        return;
    }
    const accounts::Account* b = accounts_->account(actual);
    if (b == nullptr || actual == asked || b->provider != provider || !probe_ || !probe_(*b)) {
        signInExited(asked, id, "the login could not be kept under the account it belongs to; sign in again");
        return;
    }
    // Who moves: the sessions waiting on asked's sign-in to switch, and those on asked itself, which has no login.
    std::set<SessionId> moving;
    if (const auto it = switchOnSignIn_.find(asked); it != switchOnSignIn_.end()) {
        moving = std::move(it->second);
        switchOnSignIn_.erase(it);
    }
    if (signedIn_.count(asked) == 0) {
        for (SessionId session : store_.ids()) {
            const StoredSession* s = store_.find(session);
            if (s != nullptr && s->info.account == asked) moving.insert(session);
        }
    }
    if (!moving.empty()) switchOnSignIn_[actual].insert(moving.begin(), moving.end());
    // asked's flow ends without a word: nothing failed.
    auto effects = signIns_.exited(asked, id, "its login is " + actual + "'s, kept there");
    effects.notes.clear();
    signInEffects(effects);
    reportSignedIn(actual, true);
    if (responder_ != nullptr) {
        responder_->signedIn(actual);
    }
    if (const accounts::Account* now = accounts_->account(actual); now && !now->email.empty() &&
            signedIn_.contains(actual)) {
        noteAccount(actual, "Signed in to " + actual + " as " + now->email + ".");
    }
}

void Hub::signInExited(const std::string& account, std::uint64_t id, const std::string& why) {
    auto effects = signIns_.exited(account, id, why);
    const auto* a = accounts_ ? accounts_->account(account) : nullptr;
    if (a && (a->requiresVerifiedEmail() || (a->provider == "codex" && !a->email.empty())) && !effects.notes.empty() && !why.empty()) {
        // A sign-in note is logged, never written into a conversation (noteAccount; AGENTS.md).
        effects.notes.front().text = "Could not sign in to " + a->email + ". " + why;
    }
    signInEffects(effects);
}

void Hub::signInWindowsChanged() {
    if (!pasteInstead()) {
        return;
    }
    SignInEffects out;
    std::set<std::string> browserOnly;
    if (accounts_) {
        for (const auto& a : accounts_->accounts) {
            if (a.requiresVerifiedEmail()) browserOnly.insert(a.name);
        }
    }
    const std::vector<std::string> accounts = signIns_.fallBack(&out, browserOnly);
    signInEffects(out);
    for (const std::string& account : accounts) {
        askPasteLogin(account);
    }
}

void Hub::signInWindowGone(const std::string& opener) {
    signInEffects(signIns_.windowGone(opener));
}

void Hub::expireSignIns() {
    if (clock_) {
        signInEffects(signIns_.expire(clock_()));
    }
}

void Hub::dropSignIns() {
    signInEffects(signIns_.drop());
}

std::vector<SignInOffer> Hub::publicOffers() const {
    return signIns_.offersFor(std::string());
}

Sessions Hub::historyPage(SessionId id, std::uint64_t epoch, std::uint64_t first) const {
    const auto* live = state_.find(id);
    const auto* stored = store_.find(id);
    if (!live || !stored || live->info.contextEpoch != epoch || first >= stored->transcript.size()) return {};
    auto page = std::make_shared<SessionView>();
    page->id = id;
    page->info = live->info;
    page->first = first;
    page->busSenders = live->busSenders;
    std::size_t bytes = 0;
    for (auto index = first; index < stored->transcript.size() && page->entries.size() < 256; ++index) {
        auto entry = stored->transcript[index];
        if (entry->kind == EntryKind::Bus && !visibleBus(entry->text, *live))
            entry = std::make_shared<const SessionEntry>(SessionEntry{EntryKind::Bus, {}, true});
        if (!page->entries.empty() && bytes + entry->text.size() > 65536) break;
        bytes += entry->text.size();
        page->entries.push_back(std::move(entry));
    }
    return Sessions({page});
}

Sessions Hub::stateFor(const std::string& opener, const std::string& client) const {
    Sessions s = state_;
    if (!client.empty()) s.setNextAction(store_.applied(client) + 1);
    if (auto it = staleActions_.find(client); it != staleActions_.end()) s.setStaleActions(it->second);
    if (!client.empty()) s.setViewing(attention_.viewing(client));
    s.setDashboards(dashboards_);
    if (opener.empty() || signIns_.offers().empty()) {
        return s;
    }
    s.setOffers(signIns_.offersFor(opener));
    return s;
}

bool Hub::signOutAction(const Action& action, std::string* why, const std::string& client) {
    const auto* session = store_.find(action.session);
    if (!session)
        return counted(action, "The selected session no longer exists. Select an AI and retry.", why, client);
    // Count before removing a credential, so an interrupted command cannot remove a replacement on replay.
    if (!count(action, why, client)) return false;
    std::string error;
    const auto& name = action.account;
    const auto* account = accounts_ ? accounts_->account(name) : nullptr;
    const auto flow = signIns_.flowOf(name);
    if (!account || session->info.account != name ||
            (!isPrimary(action.session) && !accounts_->linked(session->info.aiName, name))) {
        error = "The account selection changed. Select the account to log out and try again.";
    } else if ((!enrollsByHelper(account->provider) && account->provider != "claude") || !signOut_) {
        error = "This server cannot log out this provider.";
    } else if (desk_.busy(name) || (flow && flow->second != SignInState::Needed)) {
        error = "Finish or cancel the open sign-in for this account, then retry /logout.";
    } else {
        for (SessionId other : store_.ids()) {
            if (other != action.session && store_.find(other)->info.account == name) {
                error = "This login is in use by another conversation. Signing out would disconnect it.";
                break;
            }
        }
        if (error.empty()) error = signOut_(*account);
    }
    if (error.empty()) {
        quota_.erase(name);
        lookupEnds_.erase(name);
        refreshAll(checks_.forget(name));
        signedIn_.erase(name);
        refused_.insert(name);    // signed out in nexus: known not signed in
        stateAIs();
    }
    const auto message = error.empty() ? "Signed out of " + name + " in nexus." : error;
    std::string failed;
    if (!storeCommit(action.session, {SessionChange{entry(EntryKind::Notice, message), {}}}, {}, 0, &failed)) {
        if (why) *why = failed;
        return false;
    }
    refresh(action.session);
    if (why) *why = error;
    return error.empty();
}

bool Hub::signInAction(const Action& action, std::string* why, const std::string& client) {
    if (!count(action, why, client)) {
        return false;
    }
    if (!signInHooks_) {
        if (why != nullptr) {
            *why = describe(action) + " dropped: this server signs nothing in in the window";
        }
        return false;
    }
    switch (action.kind) {
        case ActionKind::SignInClaim: {
            auto id = action.request;
            if (!action.account.empty() || action.session != 0) {
                // A card or Enter names the exact session/account the person chose. Recheck it
                // after any pending account changes and before allocating or claiming a flow.
                const auto* session = store_.find(action.session);
                // A login switch: a session on one account signs in to another linked one. It stays where it is
                // until that sign-in succeeds, then moves (switchSignedIn); one signed in already moves now.
                if (!action.aiName.empty()) {
                    const bool ownSlot = session && session->info.aiName == action.aiName && accounts_ &&
                        (isPrimary(action.session) ? session->info.account == action.account :
                            accounts_->linked(action.aiName, action.account));
                    if (!ownSlot || !isClaimToken(action.text) || !signsIn(action.account) ||
                            signedIn_.contains(action.account)) {
                        if (why) *why = "The selected session or its sign-in changed. Choose the account again.";
                        return false;
                    }
                    // Enrollment alone leaves every session on its selected account.
                } else if (isClaimToken(action.text) && session && !action.account.empty() &&
                        session->info.account != action.account && !isPrimary(action.session) && accounts_ &&
                        accounts_->linked(session->info.aiName, action.account) && signsIn(action.account)) {
                    if (signedIn_.contains(action.account)) {
                        switchTo(action.session, action.account);
                        break;
                    }
                    switchOnSignIn_[action.account].insert(action.session);
                } else if (!isClaimToken(action.text) || !session || action.account.empty() ||
                    session->info.account != action.account || !signsIn(action.account) ||
                    (!isPrimary(action.session) && !accounts_->linked(session->info.aiName, action.account)) ||
                    signedIn_.contains(action.account)) {
                    if (why) *why = "The selected session or its sign-in changed. Use the current account's sign-in.";
                    return false;
                }
                if (!id) needSignIn(action.account);
                const auto flow = signIns_.flowOf(action.account);
                if (!flow || (id && flow->first != id)) {
                    if (const auto p = switchOnSignIn_.find(action.account); p != switchOnSignIn_.end()) {
                        p->second.erase(action.session);
                        if (p->second.empty()) switchOnSignIn_.erase(p);
                    }
                    if (why) *why = "The sign-in offer changed or could not be created. Retry the current account.";
                    return false;
                }
                id = flow->first;
            }
            // A flow that ends in a pasted code goes only to a window that takes one (Action::pastesCode): a window
            // from before is told so plainly, rather than holding the flow to its deadline with nowhere to paste.
            if (const auto [account, provider] = signInFlowAccount(id); !action.pastesCode && signsInByPastedCode(provider)) {
                const std::string refusal = account + " signs in with a code pasted into nexus, which this window "
                    "cannot take. Update this nexus window, or press Sign in in an updated one.";
                if (secretEvents_ != nullptr) {
                    secretEvents_->signInLogged("sign-in " + std::to_string(id) + ": " + account +
                                                ": a claim from a window that cannot take a pasted code, refused");
                }
                signInRefusal(action.session, account, refusal);
                if (why) *why = refusal;
                return false;
            }
            signInEffects(signIns_.claim(id, action.text, clock_ ? clock_() : 0, action.offMachine));
            break;
        }
        case ActionKind::SignInCancel:
            signInEffects(signIns_.cancel(action.request, action.text));
            break;
        case ActionKind::SignInOpened:
            signInEffects(signIns_.opened(action.request, action.text));
            break;
        case ActionKind::SignInCode: {
            // models/SignInPaste.tla CodeWith: the desk takes it from the flow's holder alone, once, while its process
            // waits; any other is refused with a plain line in the tab it came from. The code is in no line.
            std::string refusal;
            // The account the code is for: its flow's, while there is one; once the flow is gone, the one the window's
            // own action names (its word alone; the notice still goes only into a session on that account).
            std::string account = signInFlowAccount(action.request).first;
            if (account.empty()) {
                account = action.account;
            }
            signInEffects(signIns_.code(action.request, action.text, action.secret, &refusal));
            if (!refusal.empty()) {
                signInRefusal(action.session, account, refusal);
                if (why != nullptr) *why = refusal;
                return false;
            }
            break;
        }
        default:
            signInEffects(signIns_.callback(action.request, action.text, action.secret));
            break;
    }
    return true;
}

Hub::LinkAction Hub::fromLink(const Action& a, const std::string& link) {
    LinkAction out{a, link, false};
    if (a.kind == ActionKind::SignInClaim && isClaimToken(a.text) && a.text != link) {
        out.token = a.text;
        out.renamed = true;
    }
    if ((a.kind == ActionKind::SignInOpened || a.kind == ActionKind::SignInCallback ||
            a.kind == ActionKind::SignInCode || a.kind == ActionKind::SignInCancel) && a.text != link) {
        out.action.text = link;
    }
    return out;
}

void Hub::signInRefusal(SessionId session, const std::string& account, const std::string& text) {
    const StoredSession* s = store_.find(session);
    if (s == nullptr || account.empty() || s->info.account != account) {
        if (secretEvents_ != nullptr) {
            secretEvents_->signInLogged("sign-in: a refusal for session " + std::to_string(session) +
                                        ", which is not on the account the sign-in is for: no notice written");
        }
        return;
    }
    std::string failed;
    if (storeCommit(session, {SessionChange{entry(EntryKind::Notice, text), {}}}, {}, 0, &failed)) {
        refresh(session);
    }
}

std::pair<std::string, std::string> Hub::signInFlowAccount(std::uint64_t id) const {
    for (const SignInOffer& o : signIns_.offers()) {
        if (o.id == id) {
            return {o.account, o.provider};
        }
    }
    return {};
}

namespace {

// An account notice is not written again where the session's newest entry already says it: each abandoned sign-in
// writes "ended without a login" and then its fresh flow's "needs signing in", which the window hides (sync/mirror.cpp),
// so the look back passes over that hidden notice. Another entry in between, and the notice is written again.
bool repeatsNewest(const std::vector<EntryRef>& transcript, const std::string& account, const std::string& text) {
    const std::string hidden = signInNeededNotice(account);
    for (auto it = transcript.rbegin(); it != transcript.rend(); ++it) {
        const SessionEntry& e = **it;
        if (e.kind != EntryKind::Notice || e.answer) {
            return false;
        }
        if (e.text == text) {
            return true;
        }
        if (e.text != hidden) {
            return false;
        }
    }
    return false;
}

} // namespace

// A line about an account's login that the person is not shown (a sign-in captured, declined, expired or needed; a
// login stored; signed in as its email): the server log has it, and no session's transcript (AGENTS.md "The server
// writes nothing of its own into a conversation"; the sign-in card asks by itself). The AI is not told it either: it
// is about the person's sign-in.
void Hub::noteAccount(const std::string& account, const std::string& text) {
    if (secretEvents_ != nullptr) secretEvents_->signInLogged("account " + account + ": " + text);
}

// A line every session on the account is shown, once (a value the person gave that was dropped).
void Hub::writeAccount(const std::string& account, const std::string& text) {
    for (SessionId id : store_.ids()) {
        const StoredSession* s = store_.find(id);
        if (s == nullptr || s->info.account != account || repeatsNewest(s->transcript, account, text)) {
            continue;
        }
        std::string failed;
        if (storeCommit(id, {SessionChange{entry(EntryKind::Notice, text), {}}}, std::string(), 0, &failed)) {
            refresh(id);
        }
    }
}

void Hub::signInEffects(const SignInEffects& effects) {
    for (const SignInEffects::Note& n : effects.notes) {
        noteAccount(n.account, n.text);
    }
    if (secretEvents_ != nullptr) {
        for (const std::string& l : effects.log) {
            secretEvents_->signInLogged(l);
        }
    }
    if (effects.changed) {
        state_.setOffers(publicOffers());
        friendsChanged();
    }
    if (signInHooks_) {
        for (const std::string& account : effects.stop) {
            if (signInHooks_->stop) {
                signInHooks_->stop(account);
            }
        }
        for (const SignInEffects::Start& s : effects.start) {
            if (signInHooks_->start) {
                signInHooks_->start(s.id, s.account);
            }
        }
        for (const SignInEffects::Replay& r : effects.replays) {
            if (signInHooks_->replay) {
                signInHooks_->replay(r.id, r.account, r.target, r.query);
            }
        }
        for (const SignInEffects::Code& c : effects.codes) {
            if (signInHooks_->code) {
                signInHooks_->code(c.id, c.account, c.code);
            }
        }
    }
    // A flow that ended unsigned leaves its account needing a fresh one, which a window claims at the person's next
    // show of the overlay: nothing starts without the person there.
    for (const std::string& account : effects.needAgain) {
        dropSwitches(account, "The sign-in to " + account + " did not finish");
        if (signedIn_.count(account) == 0 && signsIn(account)) {
            needSignIn(account);
        }
    }
}

// The session moves to `account` as a person's account choice moves it (set): its driver ends once no turn is open,
// and the next starts on `account`'s login alone. Only while the account is still one of its AI's and signed in.
bool Hub::switchTo(SessionId id, const std::string& account) {
    const StoredSession* s = store_.find(id);
    if (s == nullptr || isPrimary(id) || !accounts_ || !accounts_->linked(s->info.aiName, account) ||
            !usable(account)) {
        return false;
    }
    Action a;
    a.kind = ActionKind::SetAccount;
    a.session = id;
    a.text = account;
    return set(a, nullptr, std::string());
}

// `account` is signed in: each session waiting on that sign-in to switch moves to it now.
void Hub::switchSignedIn(const std::string& account) {
    const auto it = switchOnSignIn_.find(account);
    if (it == switchOnSignIn_.end()) {
        return;
    }
    const std::set<SessionId> waiting = std::move(it->second);
    switchOnSignIn_.erase(it);
    for (SessionId id : waiting) {
        switchTo(id, account);
    }
}

// `account`'s sign-in ended without a login: every session waiting to switch to it stays on its own account, and is
// told so.
void Hub::dropSwitches(const std::string& account, const std::string& why) {
    const auto it = switchOnSignIn_.find(account);
    if (it == switchOnSignIn_.end()) {
        return;
    }
    const std::set<SessionId> waiting = std::move(it->second);
    switchOnSignIn_.erase(it);
    for (SessionId id : waiting) {
        const StoredSession* s = store_.find(id);
        if (s == nullptr) {
            continue;
        }
        const std::string text = why + "; this conversation stays on " +
            (s->info.account.empty() ? std::string("no account") : s->info.account) + ".";
        std::string failed;
        if (storeCommit(id, {SessionChange{entry(EntryKind::Notice, text), {}}}, std::string(), 0, &failed)) {
            refresh(id);
        }
    }
}

void Hub::harnessUpdateAnswer(SessionId session, const std::string& line) {
    const auto* s = store_.find(session);
    if (!s || s->info.archivedMs) return;
    std::string why;
    if (storeCommit(session, {{answer(line), {}}}, {}, 0, &why)) refresh(session);
    else std::fprintf(stderr, "nexus-server: update receipt: %s\n", why.c_str());
}

void Hub::tellAccount(const std::string& account, const std::string& text) {
    for (SessionId id : store_.ids()) {
        const StoredSession* s = store_.find(id);
        if (s == nullptr || s->info.account != account) {
            continue;
        }
        std::string failed;
        if (storeCommit(id, {SessionChange{entry(EntryKind::Notice, text), {}}}, std::string(), 0, &failed)) {
            refresh(id);
        }
    }
    if (secretEvents_ != nullptr) {
        secretEvents_->logged(SecretLog{0, account, "login", text});
    }
}

void Hub::secretsWith(SecretKeeper* keeper, SecretEvents* events, std::function<bool()> takers,
                      std::function<std::uint64_t()> clock) {
    secretKeeper_ = keeper;
    secretEvents_ = events;
    takers_ = std::move(takers);
    clock_ = std::move(clock);
}

bool Hub::askSecret(const SecretAsker& asker, const std::string& account, const std::string& what,
                    const std::string& why, std::string* refused) {
    auto refuse = [&](const std::string& text) {
        if (refused != nullptr) {
            *refused = text;
        }
        return false;
    };
    if (secretKeeper_ == nullptr) {
        return refuse("this server takes no secrets");
    }
    // The account and the file are names before they reach any text (a refusal, a log line, the dialog): what an AI
    // writes in them cannot forge a line.
    if (!accounts::isName(account) || !accounts::isName(what)) {
        return refuse("the account and the file asked for are each a name (letters, digits, '-', '_' and '.', at most "
                      "64)");
    }
    const accounts::Account* a = accounts_ ? accounts_->account(account) : nullptr;
    if (a == nullptr) {
        return refuse("no account " + account + " is set up in accounts.json (docs/accounts.md)");
    }
    // An AI asks only for an account it is linked to; nexus itself asks for any.
    const bool primaryAccount = isPrimary(asker.session) && asker.name == kPrimaryChat &&
                                store_.find(asker.session)->info.account == account;
    if (asker.session != 0 && !primaryAccount && !accounts_->linked(asker.name, account)) {
        return refuse("the account " + account + " is not linked to the AI of session " +
                      std::to_string(asker.session) + " in ais.json, so its AI may not ask for its secrets; " +
                      accounts::wayOut("adding \"" + account + "\" to the \"accounts\" of " + asker.name +
                                           " in ais.json and running nexus-server config reload",
                                       "the account " + account));
    }
    if (a->requiresVerifiedEmail() && what == loginFile(a->provider)) {
        return refuse("Sign in to " + a->email + " in the browser so nexus can verify the email.");
    }
    const std::vector<std::string> files = secretFiles(a->provider);
    if (std::find(files.begin(), files.end(), what) == files.end()) {
        std::string named;
        for (const std::string& f : files) {
            named += (named.empty() ? "" : ", ") + f;
        }
        return refuse("a " + a->provider + " account has no secret \"" + what + "\"" +
            (files.empty() ? std::string(": its provider documents none") : "; it has " + named));
    }
    if (!isSecretWhy(why)) {
        return refuse("an ask's reason is one line of at most " + std::to_string(kSecretWhyBytes) + " bytes of UTF-8 "
                      "text, with no control, bidirectional or zero-width characters");
    }
    return enqueueSecretAsk(asker, account, what, why, false, refused);
}

bool Hub::askVaultSecret(const SecretAsker& asker, const std::string& name, std::string* refused) {
    auto refuse = [&](const std::string& text) {
        if (refused != nullptr) *refused = text;
        return false;
    };
    if (secretKeeper_ == nullptr) return refuse("this server takes no secrets");
    if (!isVaultSecretName(name)) return refuse("the secret name must be 1 to 128 letters, digits or _, not starting with a digit");
    const StoredSession* s = asker.session ? store_.find(asker.session) : nullptr;
    if (s == nullptr || s->info.aiName.empty()) return refuse("unknown session for vault ask");
    if (!secretKeeper_->supportsVault()) {
        secretEffects(desk_.refuseAtOnce(asker, s->info.account, name, "vault storage is unavailable on this server"));
        return true;
    }
    if (s->info.account.empty()) {
        secretEffects(desk_.refuseAtOnce(asker, std::string(), name,
            "no account is selected for this session; bind an account to use its vault"));
        return true;
    }
    if (accounts_ && !accounts_->linked(s->info.aiName, s->info.account)) {
        secretEffects(desk_.refuseAtOnce(asker, s->info.account, name,
            "the account " + s->info.account + " is not linked to " + s->info.aiName + " in ais.json"));
        return true;
    }
    const std::string why = "Enter value for " + name + " (" + s->info.account + ")";
    return enqueueSecretAsk(asker, s->info.account, name, why, true, refused);
}

bool Hub::enqueueSecretAsk(const SecretAsker& asker, const std::string& account, const std::string& what,
                           const std::string& why, bool vault, std::string* refused) {
    auto refuse = [&](const std::string& text) {
        if (refused != nullptr) *refused = text;
        return false;
    };
    // One open ask per asker, and a few a minute: refused busy at once, before a request is made or an id minted.
    if (asker.session != 0) {
        const std::uint64_t now = clock_ ? clock_() : 0;
        std::deque<std::uint64_t>& times = askTimes_[asker.session];
        while (!times.empty() && times.front() + kSecretAskWindowMs <= now) {
            times.pop_front();
        }
        const bool pending = desk_.waiting(asker.session);
        if (pending || times.size() >= kSecretAsksPerWindow) {
            secretEffects(desk_.refuseAtOnce(asker, account, what, pending ?
                "one of its asks is open already" :
                "it asked " + std::to_string(times.size()) + " times in the last minute"));
            return true;
        }
        times.push_back(now);
    }
    // The id first, durable, so that it is never minted again, across restarts.
    const std::uint64_t id = store_.applied(kSecretIdsClient) + 1;
    std::string failed;
    if (!storeCommit(0, {}, kSecretIdsClient, id, &failed)) {
        return refuse("the request's id was not kept: " + failed);
    }
    const bool takers = takers_ ? takers_() : false;
    const std::uint64_t now = clock_ ? clock_() : 0;
    secretEffects(vault ? desk_.askVault(id, asker, account, what, why, takers, now)
                        : desk_.ask(id, asker, account, what, why, takers, now));
    return true;
}

void Hub::expireSecrets() {
    if (clock_) {
        secretEffects(desk_.expire(clock_()));
    }
}

void Hub::retrySecrets() {
    if (clock_ && secretKeeper_ != nullptr) {
        secretEffects(desk_.retry(clock_(), *secretKeeper_));
    }
}

std::optional<std::uint64_t> Hub::secretWake() const {
    const std::optional<std::uint64_t> a = desk_.deadline();
    const std::optional<std::uint64_t> b = desk_.retryAt();
    if (a && b) {
        return std::min(*a, *b);
    }
    return a ? a : b;
}

std::optional<std::string> Hub::reaskSecrets() {
    while (!reask_.empty()) {
        const auto [account, what] = reask_.front();
        reask_.pop_front();
        // One open or held for the account already serves: nothing to ask.
        if (desk_.busy(account)) {
            continue;
        }
        if (askSecret(SecretAsker{}, account, what, "what was pasted for " + account + "'s " + what +
                      " was not one token: paste it again, alone")) {
            return account;
        }
    }
    return std::nullopt;
}

void Hub::dropSecrets() {
    reask_.clear();
    secretEffects(desk_.drop());
}

// A secret answer or cancel: counted like any action, then given to the desk, which writes the value (never anywhere
// else) or drops it.
bool Hub::secretAction(const Action& action, std::string* why, const std::string& client) {
    if (!count(action, why, client)) {
        return false;
    }
    if (secretKeeper_ == nullptr) {
        if (why != nullptr) {
            *why = describe(action) + " dropped: this server takes no secrets";
        }
        return false;
    }
    if (action.kind == ActionKind::SecretCancel) {
        secretEffects(desk_.cancel(action.request));
        return true;
    }
    secretEffects(desk_.answer(action.request, action.secret, *secretKeeper_, clock_ ? clock_() : 0));
    return true;
}

void Hub::secretEffects(const SecretEffects& effects) {
    for (const SecretNote& n : effects.notes) {
        if (secretEvents_ != nullptr) {
            secretEvents_->noted(n);
        }
        // Only a value the person gave that was dropped is shown (SecretNote::told); every other note is in the
        // server log already (SecretEffects::log) and the asking AI has its tool answer (AGENTS.md).
        if (!n.told) continue;
        if (n.asker != 0 && store_.find(n.asker) != nullptr) {
            std::string failed;
            if (storeCommit(n.asker, {SessionChange{entry(EntryKind::Notice, n.text), {}}}, std::string(), 0,
                              &failed)) {
                refresh(n.asker);
            }
        }
        if (n.toAccount) {
            writeAccount(n.account, n.text);
        }
    }
    if (effects.changed) {
        state_.setRequests(desk_.open());
        friendsChanged();
    }
    if (secretEvents_ != nullptr) {
        for (const SecretReply& r : effects.replies) {
            secretEvents_->answered(r);
        }
        for (const SecretLog& l : effects.log) {
            secretEvents_->logged(l);
        }
    }
    // nexus's own ask refused for a paste of the wrong shape: the person is asked again (reaskSecrets, next pass).
    for (const SecretReply& r : effects.replies) {
        if (r.asker.session == 0 && !r.stored && r.reason == reason::kMalformed) {
            reask_.emplace_back(r.account, r.what);
        }
    }
    // A login that became durable (at its answer or at a retry) signs its account in, without a restart. Any other ask
    // for that login still open (a paste asked for while the browser's sign-in ran) is answered and closed: nobody is
    // asked to paste a login that is there (models/SignIn.tla NoAskWhenSignedIn).
    for (const SecretRequest& r : effects.stored) {
        const accounts::Account* a = accounts_ ? accounts_->account(r.account) : nullptr;
        if (a != nullptr && !a->requiresVerifiedEmail() && r.what == loginFile(a->provider)) {
            secretEffects(desk_.satisfied(r.account, r.what));
            reportSignedIn(r.account, true);
            if (responder_ != nullptr) {
                responder_->signedIn(r.account);
            }
        }
    }
}

std::string Hub::nextSubscription(SessionId id, const std::vector<std::string>& exhausted, std::string& reason,
                                  const std::string& provider, std::vector<std::string>* knownOut) const {
    reason.clear();
    const auto* session = store_.find(id);
    const auto* who = session && accounts_ ? accounts_->aiNamed(session->info.aiName) : nullptr;
    if (!who) {
        reason = "No subscription roster is available for this session";
        return {};
    }
    const auto& current = session->info.account;
    std::vector<std::string> eligible;
    const std::uint64_t now = goalClock_();
    for (const auto& name : subscriptionsFor(who->name)) {
        if ((provider.empty() || harnessOf(name, {}) == provider) && name != current && usable(name) &&
                std::find(exhausted.begin(), exhausted.end(), name) == exhausted.end()) {
            // Never to an account known to be out (Glenn, 2026-12-01; credit_checks.h knownOut): what a turn or a
            // lookup said of it stands until its reset time, or for the reuse time when it gave none.
            if (checks_.knownOut(name, now)) {
                if (knownOut) knownOut->push_back(name);
            } else {
                eligible.push_back(name);
            }
        }
    }
    const auto next = policy::accountAfterLimit(application_, bundlePath_(), current, who->accounts, eligible, reason);
    if (reason.empty() && next.empty() && !eligible.empty())
        reason = "account_after_limit chose to keep the current account";
    return next;
}

bool Hub::rotate(SessionId id, std::string* why, const std::vector<std::string>& exhausted, bool* noEligible) {
    if (noEligible) *noEligible = false;
    auto refuse = [&](const std::string& what) {
        if (why != nullptr) *why = what;
        return false;
    };
    const StoredSession* s = store_.find(id);
    if (!s) return refuse("no session " + std::to_string(id));
    SessionInfo info = s->info;
    if (!info.autoAccount) {
        if (noEligible) *noEligible = true;
        return refuse("session " + std::to_string(id) + " is pinned to its selected account");
    }
    const std::string was = info.account;
    std::string policyReason;
    creditsNow();   // the reuse time as the policy has it now
    std::vector<std::string> knownOut;
    const auto next = nextSubscription(id, exhausted, policyReason, {}, &knownOut);
    if (next.empty()) {
        // Out of credits: the window's one "Out of credits" bubble says it, and nothing more goes in the transcript
        // (Glenn, 2026-11-30: "once this is up, i don't want to see additional reports or text about being out of
        // credits, just keep the cursor red."). Why, and what to do, go to the server log (Drivers).
        if (noEligible) *noEligible = true;
        // Every other account passed over because it is known to be out: said once, with the soonest reset known,
        // until the session's account changes or a turn is answered.
        std::string allOut;
        if (policyReason.empty() && !knownOut.empty() && allOutSaid_.insert(id).second) {
            std::string soonest;
            std::uint64_t at = 0;
            knownOut.push_back(was);
            for (const auto& name : knownOut) {
                const auto known = checks_.known(name);
                if (known.verdict == CreditVerdict::Out && known.resetAt != 0 && (at == 0 || known.resetAt < at)) {
                    at = known.resetAt;
                    soonest = name;
                }
            }
            allOut = "; every account of " + info.aiName + " is known to be out of credits, and none was tried again: " +
                (at == 0 ? "no reset time is known" : "the soonest reset is " + creditsAccountText(soonest) + " at " +
                 resetText(at));
        }
        return refuse("session " + std::to_string(id) + ": " + (!policyReason.empty() ? "account policy: " +
            policyReason + " (docs/policy.md)" : "the account " + was + " reached its usage limit, and " + info.aiName +
            " has no other signed-in account available for this turn; link another account to " + info.aiName +
            " in ais.json, or sign in one it has (docs/accounts.md)") + allOut);
    }
    info.account = next;
    info.harness = harnessOf(next, info.harness);
    if (!moveTo(id, info, {})) {
        return refuse("session " + std::to_string(id) + ": the store did not take the move");
    }
    return true;
}

std::vector<std::string> Hub::adoptDefaults() {
    std::vector<std::string> report;
    if (!accounts_) {
        return report;
    }
    for (SessionId id : store_.ids()) {
        SessionInfo info = store_.find(id)->info;
        const accounts::AI* f = accounts_->aiNamed(info.aiName);
        if (f == nullptr) {
            continue;
        }
        if (!info.account.empty() || f->preferred.empty()) {
            continue;
        }
        info.account = f->preferred;
        info.harness = harnessOf(info.account, info.harness);
        if (!moveTo(id, info, "This session runs on the account " + info.account + ", which the drivers file gave " +
                    info.aiName + " before accounts were set up; accounts.json and ais.json now say so "
                    "(docs/accounts.md).")) {
            break;
        }
        report.push_back("session " + std::to_string(id) + " (" + info.aiName + "): account none -> " +
                         info.account + ", as the drivers file ran it");
    }
    return report;
}

// An account action: the registry it makes, kept by the keeper, then taken, then the sessions settled; refused and
// counted, changing nothing, when it does not fit the registry the hub holds.
bool Hub::accountAction(const Action& action, std::string* why, const std::string& client) {
    if (!accounts_) {
        return counted(action, "no account action is taken: this server holds no accounts (it was started without "
            "its config repository)", why, client);
    }
    accounts::Registry next = *accounts_;
    const std::string& a = action.account;
    // An AI added with no name is called by the product a person knows (Claude, ChatGPT, ...; a second "Claude-2",
    // shown "Claude 2"): the harness of the action's text, else of the account it names (docs/accounts.md, "An AI's
    // name").
    const std::string f = action.kind == ActionKind::AddAI && action.aiName.empty() ?
        accounts::defaultAIName(next, !action.text.empty() ? std::string_view(action.text) :
            next.account(a) != nullptr ? std::string_view(next.account(a)->provider) : std::string_view(),
            primaryHarness()) :
        action.aiName;
    accounts::AI* fr = next.aiNamed(f);
    std::string refused;
    switch (action.kind) {
        case ActionKind::AddAccount:
            if (!accounts::isName(a) || !accounts::isProvider(action.text)) {
                refused = "an account is set up with a name (1 to 64 letters, digits, '-', '_' or '.', not starting "
                    "with '.' or '-') and a provider (lowercase, as claude): \"" + a + "\" of \"" + action.text +
                    "\" is not";
            } else if (next.account(a) != nullptr) {
                refused = "the account " + a + " is already set up";
            } else if (action.text == accounts::kMockHarness && !mockServed_) {
                refused = "the Mock provider is for testing nexus itself and this server does not serve it (its config "
                    "says no mock-provider on: docs/mock.md); set up an account of a real provider, as claude";
            } else {
                accounts::Account added{a, action.text};
                added.email = accounts::defaultEmail(action.text, a);    // a Mock account: <name>@localhost
                next.accounts.push_back(std::move(added));
            }
            break;
        case ActionKind::RemoveAccount:
            if (next.account(a) == nullptr) {
                refused = "no account " + a + " is set up";
            } else {
                next.accounts.erase(std::find_if(next.accounts.begin(), next.accounts.end(),
                    [&](const accounts::Account& x) { return x.name == a; }));
                for (accounts::AI& x : next.ais) {
                    x.accounts.erase(std::remove(x.accounts.begin(), x.accounts.end(), a), x.accounts.end());
                    if (x.preferred == a) {
                        x.preferred.clear();
                    }
                }
            }
            break;
        case ActionKind::AddAI:
            if (!accounts::isName(f)) {
                refused = "an AI's name is 1 to 64 letters, digits, '-', '_' or '.', not starting with '.' or '-': \"" +
                    f + "\" is not";
            } else if (fr != nullptr) {
                refused = "the AI " + f + " is already set up";
            } else if (next.ais.size() >= accounts::kMaxAIs) {
                refused = "ais.json holds " + std::to_string(next.ais.size()) + " AIs, the most it may "
                    "(" + std::to_string(accounts::kMaxAIs) + "); take one out to add " + f;
            } else {
                next.ais.push_back(addedAI(f, newAIMachine_, newAIHome_));
                if (action.aiName.empty() && next.account(a) != nullptr) next.ais.back().accounts.push_back(a);
            }
            break;
        case ActionKind::LinkAccount:
            if (fr == nullptr) {
                refused = "no AI " + f + " is set up";
            } else if (next.account(a) == nullptr) {
                refused = "no account " + a + " is set up";
            } else if (std::find(fr->accounts.begin(), fr->accounts.end(), a) != fr->accounts.end()) {
                refused = f + " is already linked to " + a;
            } else if (!fr->limit && next.account(a)->billing == accounts::Billing::Api) {
                refused = a + " is billed at API rate, and an AI on an API-billed account is always limited, but " +
                    f + " has \"limit\": false in ais.json; set it to true there first (docs/accounts.md)";
            } else {
                fr->accounts.push_back(a);
            }
            break;
        case ActionKind::UnlinkAccount:
            if (fr == nullptr || std::find(fr->accounts.begin(), fr->accounts.end(), a) == fr->accounts.end()) {
                refused = f + " is not linked to " + a;
            } else {
                fr->accounts.erase(std::remove(fr->accounts.begin(), fr->accounts.end(), a), fr->accounts.end());
                if (fr->preferred == a) {
                    fr->preferred.clear();
                }
            }
            break;
        default:    // SetDefault
            if (fr == nullptr) {
                refused = "no AI " + f + " is set up";
            } else if (!a.empty() && std::find(fr->accounts.begin(), fr->accounts.end(), a) == fr->accounts.end()) {
                refused = a + " is not one of " + f + "'s accounts: link it first";
            } else {
                fr->preferred = a;
            }
            break;
    }
    if (!refused.empty()) {
        return counted(action, "the accounts were not changed: " + refused, why, client);
    }
    if (auto problem = accountRosterProblem(next); !problem.empty()) {
        return counted(action, problem, why, client);
    }
    const std::vector<std::string> lines = accounts::changes(*accounts_, next);
    std::string message;
    for (const std::string& l : lines) {
        message += (message.empty() ? "" : "; ") + l;
    }
    message += client.empty() ? std::string(" (asked by an action)") : " (asked by the window " + client + ")";
    std::string failed;
    if (keeper_ != nullptr && !keeper_->keep(next, message, &failed)) {
        return counted(action, "the accounts were not changed: " + failed, why, client);
    }
    const accounts::Registry before = *accounts_;
    take(std::move(next));
    // Committed and taken: a store that fails now stops the server, which settles the sessions at its next start.
    // What the settle moved is told in the log (settlesLogWith), as a reload's is.
    std::vector<std::string> settled;
    const bool ok = count(action, why, client) && settle(&settled, message, &before);
    if (settleLog_) {
        for (const std::string& line : settled) {
            settleLog_(line);
        }
    }
    if (!ok) {
        if (why != nullptr) {
            *why = "the accounts were changed and committed (" + message + "), but the store failed while the "
                "action was counted or the sessions moved; the server stops, and moves them at its next start";
        }
        return false;
    }
    return true;
}

bool Hub::setActivity(SessionId id, Activity activity, std::uint32_t agents) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    (void)friends();    // who was online is online until now (lastOnline_), before this changes it
    if (store_.find(id) == nullptr) {
        return false;
    }
    // A turn that runs is the check of its account's credits: no later answer paints over it (credit_checks.h).
    if (activity == Activity::Busy || activity == Activity::Working) checks_.turnOpened(id);
    else checks_.turnClosed(id);
    if (activity == Activity::Idle) agents = 0;
    auto it = activity_.find(id);
    const auto was = it == activity_.end() ? std::pair{Activity::Idle, std::uint32_t(0)} : it->second;
    if (was == std::pair{activity, agents}) {
        return false;
    }
    // A turn's start and its end, for attention: running is Busy or Working, and the end is the return to Idle (a
    // failure goes Down, and is told by its error's notice instead).
    const auto running = [](Activity a) { return a == Activity::Busy || a == Activity::Working; };
    if (!running(was.first) && running(activity)) {
        turnStart_[id] = attentionClock_ ? attentionClock_() : 0;
    } else if (running(was.first) && !running(activity)) {
        const auto start = turnStart_.find(id);
        const std::uint64_t began = start == turnStart_.end() ? 0 : start->second;
        if (start != turnStart_.end()) turnStart_.erase(start);
        if (activity == Activity::Idle) {
            const std::uint64_t now = attentionClock_ ? attentionClock_() : began;
            const std::string reply = lastReply(id);
            const AttentionReason reason = turnEnded(reply, now > began ? now - began : 0,
                                                     attentionClock_ ? longTurnMs() : 0);
            if (reason != AttentionReason::None) attentionEvent(id, reason, reply);
        }
    }
    if (activity == Activity::Idle) {
        if (it != activity_.end()) activity_.erase(it);
    } else {
        activity_[id] = {activity, agents};
    }
    refresh(id);
    return true;
}

bool Hub::setWaiting(SessionId id, bool waiting, bool running) {
    if (store_.find(id) == nullptr) {
        return false;
    }
    bool changed = waiting ? waiting_.insert(id).second : waiting_.erase(id) != 0;
    changed = (running ? running_.insert(id).second : running_.erase(id) != 0) || changed;
    if (!changed) {
        return false;
    }
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    (void)friends();    // who was online is online until now (lastOnline_), before this changes it
    refresh(id);
    return true;
}

void Hub::setChildren(SessionId id, std::uint32_t count, const std::vector<std::string>& labels,
        const std::vector<std::string>& models, const std::vector<std::string>& efforts) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    if (store_.find(id) == nullptr) return;
    if (count == 0) {
        children_.erase(id);
        childCounts_.erase(id);
        childRuns_.erase(id);
        return;
    }
    childCounts_[id] = count;
    auto& children = children_[id];
    children.assign(std::min<std::uint32_t>(count, 1024), std::string{});
    for (std::size_t i = 0; i < labels.size() && i < children.size(); ++i) children[i] = labels[i];
    auto& runs = childRuns_[id];
    runs.assign(children.size(), {});
    for (std::size_t i = 0; i < runs.size(); ++i) {
        if (i < models.size()) runs[i].first = models[i];
        if (i < efforts.size()) runs[i].second = efforts[i];
    }
}

void Hub::setDriverEnd(SessionId id, std::string downWhy, std::string lastEnd) {
    if (store_.find(id) == nullptr) return;
    auto& [why, ended] = driverEnds_[id];
    if (why == downWhy && ended == lastEnd) return;
    friendsChanged();   // what friends read of an AI changed (serveFriendNotes)
    why = std::move(downWhy);
    ended = std::move(lastEnd);
}

bool Hub::signedOutOf(const std::string& name) const {
    const auto* account = accounts_ ? accounts_->account(name) : nullptr;
    return account && (account->requiresVerifiedEmail() || signsIn(account->name)) &&
        (!usable(account->name) || (account->requiresVerifiedEmail() && !(probe_ && probe_(*account))));
}

void Hub::noteRestart(SessionId id) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    if (store_.find(id) == nullptr) return;
    const std::uint64_t day = goalClock_() / 86'400'000;
    auto& [counted, count] = restarts_[id];
    if (counted != day) count = 0;
    counted = day;
    ++count;
}

std::string Hub::creditsAccountText(const std::string& account) const {
    if (account.empty()) return {};
    const auto* known = accounts_ ? accounts_->account(account) : nullptr;
    if (known && !known->email.empty()) return known->email;
    if (known && !known->label.empty()) return known->label;
    return account;
}

bool Hub::accountHasFallbackCredits(const std::string& account, const std::string& harness) const {
    return harness == "antigravity" || (!account.empty() && creditsAvailable_.contains(account));
}

std::string Hub::zeroQuotaWindow(const std::string& account, const std::string& harness,
                                 const std::string& model) const {
    if (account.empty() || accountHasFallbackCredits(account, harness)) return {};
    const auto quota = quota_.find(account);
    if (quota == quota_.end()) return {};
    for (const auto& [window, sample] : quota->second) {
        const auto [minutes, quotaModel] = window;
        if (sample.percent < 100) continue;
        if (!quotaModel.empty() && (model.empty() || !containsInsensitive(model, quotaModel))) continue;
        return quotaWindowText(minutes, quotaModel, sample.percent);
    }
    return {};
}

bool Hub::sessionBlocked(SessionId id, const StoredSession* stored, const std::string& account) const {
    if (stored && stored->driver.modelLimitPending) return true;
    for (const SecretRequest& r : desk_.open()) {
        if (r.asker == id || (r.asker == 0 && !account.empty() && r.account == account)) return true;
    }
    if (!account.empty()) {
        for (const SignInOffer& o : signIns_.offers()) {
            if (o.account == account && (!o.opener.empty() || o.codeWanted)) return true;
        }
    }
    return false;
}

bool Hub::setCredits(SessionId id, Credits credits) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    (void)friends();    // who was online is online until now (lastOnline_), before this changes it
    if (store_.find(id) == nullptr) {
        return false;
    }
    if (!credits.out) credits = {};
    credits.account = creditsAccountText(credits.account);
    // The supervisor's own bubble (its turn reached the limit) is the one bubble: one shown from an answer goes.
    const bool superseded = credits.out && checks_.superseded(id);
    auto it = credits_.find(id);
    const Credits was = it == credits_.end() ? Credits{} : it->second;
    if (was == credits) {
        if (superseded) refresh(id);
        return superseded;
    }
    if (credits.out) {
        credits_[id] = credits;
    } else {
        credits_.erase(it);
    }
    refresh(id);
    return true;
}

bool Hub::setCompacting(SessionId id, bool compacting) {
    if (store_.find(id) == nullptr || compacting_.contains(id) == compacting) {
        return false;
    }
    if (compacting) {
        compacting_.insert(id);
    } else {
        compacting_.erase(id);
    }
    refresh(id);
    return true;
}

// Compute the same offer for display and acceptance. An account can sign out or a fork
// can change its policy between those two calls.
void Hub::offerLimitChoice(SessionId id, const DriverState& driver, SessionInfo& info) {
    info.limitRequest = driver.nextTurn;
    if (info.harness != "claude" || !accounts_)
        return;
    std::string reason;
    info.limitAccount = nextSubscription(id, driver.exhaustedAccounts, reason, info.harness);
    if (!accounts_->linked(info.aiName, info.account) || !usable(info.account))
        return;
    auto model = policy::modelAfterLimit(application_, bundlePath_(), info.aiName, info.account, info.model);
    if (!model.empty() && model != info.model && model.size() <= limits_.setting && printable(model))
        info.limitModel = std::move(model);
}

std::string Hub::switchModelAfterLimit(SessionId id) {
    const auto* session = store_.find(id);
    if (!session || !session->driver.modelLimitPending || session->info.harness != "claude") return {};
    SessionInfo info = session->info;
    if (!policy::switchModelAfterLimit(application_, bundlePath_(), info.aiName, info.account, info.model)) return {};
    DriverState driver = session->driver;
    SessionInfo offer = info;
    offerLimitChoice(id, driver, offer);
    if (offer.limitModel.empty() || offer.limitModel == info.model) return {};
    const std::string was = limitedModelWords(info.model);
    info.model = offer.limitModel;
    std::erase(driver.exhaustedAccounts, info.account);
    driver.modelLimitPending = false;
    const std::string words = "Switched to " + modelWords(info.model, info.effort) + ": out of " + was + " credits";
    std::string name = info.aiName;
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    const std::vector<SessionChange> changes{SessionChange{entry(EntryKind::Notice, words), {}}, infoChange(info),
        SessionChange{nullptr, {}, std::move(driver)}};
    if (!storeCommit(id, changes, std::string(), 0, nullptr)) return {};
    // The notification (Glenn, 2026-12-02: "(and put up a notification)"), by the attention path every window's
    // notifications follow, with its flags (notifications, quiet AIs, interval): posted only while no window views the
    // session; the notice above is what a viewing window shows.
    attentionEvent(id, AttentionReason::Failed, name + " switched to " + modelWords(info.model, {}) + ": out of " + was +
        " credits");
    refresh(id);
    if (responder_) responder_->configured(id, info);
    return words;
}

bool Hub::resolveLimit(const Action& action, std::string* why, const std::string& client) {
    const auto* session = store_.find(action.session);
    if (!session || !session->driver.modelLimitPending || action.request != session->driver.nextTurn ||
            action.account != session->info.account)
        return counted(action, "This model-limit choice is no longer pending.", why, client);

    SessionInfo info = session->info;
    DriverState driver = session->driver;
    SessionInfo offer = info;
    offerLimitChoice(action.session, driver, offer);
    const bool account = action.text == "account";
    const std::string& target = account ? offer.limitAccount : offer.limitModel;
    if ((!account && action.text != "model") || target.empty() || action.aiName != target) {
        refresh(action.session);
        return counted(action, "That model-limit option is no longer available.", why, client);
    }

    std::vector<SessionChange> changes;
    if (account) {
        info.account = target;
        changes.push_back(SessionChange{switchNotice(target), {}});
    } else {
        info.model = target;
        std::erase(driver.exhaustedAccounts, info.account);
        changes.push_back(SessionChange{entry(EntryKind::Notice, "Switched to model " + target), {}});
    }
    driver.modelLimitPending = false;
    changes.push_back(infoChange(info));
    changes.push_back(SessionChange{nullptr, {}, std::move(driver)});
    if (!storeCommit(action.session, changes, client, action.num, why))
        return false;
    refresh(action.session);
    if (responder_)
        responder_->configured(action.session, info);
    return true;
}

bool Hub::setBusSenders(const std::map<std::string, std::set<std::string>>& names) {
    if (names == busSenders_) return false;
    busSenders_ = names;
    bool changed = false;
    for (auto& [id, history] : busHistory_) {
        const auto roster = names.find(store_.find(id)->info.aiName);
        std::vector<std::string> allowed;
        for (const auto& sender : history.senders)
            if (sender.starts_with(kNativeBusPrefix) || (roster != names.end() && roster->second.contains(sender)))
                allowed.push_back(sender);
        if (history.allowed != allowed) {
            history.allowed = std::move(allowed);
            refresh(id);
            changed = true;
        }
    }
    return changed;
}

// The session's new tail, in place of its old one; every other session is shared with the state before.
void Hub::refresh(SessionId id) {
    friendsChanged();   // what friends read of an AI may have changed (serveFriendNotes)
    const StoredSession* stored = store_.find(id);
    if (stored == nullptr || (stored->info.aiName == kPrimaryChat && !isPrimary(id))) {
        // A closed session, or a primary conversation no longer the primary: no window receives it.
        if (!state_.find(id)) return;
        auto sessions = state_.sessions();
        std::erase_if(sessions, [id](const SessionRef& s) { return s->id == id; });
        publishSessions(std::move(sessions));
        return;
    }
    // Previously displayed rows can precede the tail. Publish the allowed names of their actual
    // speakers too, so a connected window can withdraw revoked bubbles anywhere in its history.
    auto& history = busHistory_[id];
    if (history.contextEpoch != stored->info.contextEpoch) {
        history = {};
        history.contextEpoch = stored->info.contextEpoch;
    }
    const auto roster = busSenders_.find(stored->info.aiName);
    for (; history.indexed < stored->transcript.size(); ++history.indexed) {
        const auto& e = *stored->transcript[history.indexed];
        if (e.kind != EntryKind::Bus) continue;
        const auto newline = e.text.find('\n');
        if (newline == 0 || newline == std::string::npos) continue;
        auto [sender, first] = history.senders.insert(e.text.substr(0, newline));
        if (first && (sender->starts_with(kNativeBusPrefix) || (roster != busSenders_.end() && roster->second.contains(*sender))))
            history.allowed.insert(std::lower_bound(history.allowed.begin(), history.allowed.end(), *sender), *sender);
    }
    auto open = open_.find(id);
    SessionView view = tailOf(id, stored->info, stored->transcript, stored->queue, limits_.tail,
        open == open_.end() ? nullptr : open->second, history.allowed);
    if (isPrimary(id)) {
        view.info.primaryAccount = primaryChoice();
        view.info.primaryName = primaryName_;
    }
    view.info.stopGeneration = stopGeneration(stored->info.aiName);
    if (responder_) view.info.catalog = responder_->catalog(stored->info);
    if (stored->driver.modelLimitPending)
        offerLimitChoice(id, stored->driver, view.info);
    auto activity = activity_.find(id);
    const Activity supActivity = activity == activity_.end() ? Activity::Idle : activity->second.first;
    // While a turn or child agent actually runs in the supervisor (Busy or Working), hide the "Out of credits" bubble
    // so the window shows the blue working strip as it tries (models/OutOfCredits.tla ShowsOut, TryingIsBlue).
    // A file job that runs (`running_`) shows Working. Passive session waits (`waiting_`: one-shot self-wakes,
    // unreleased ledger ownership) are only pending: they show Working as the one rule allows (sync::pendingShowsWork;
    // models/StopGrey.tla PendingShows), never while the AI is stopped (Glenn, 2026-12-09, "stay stopped."; Stella's
    // "working, pips 1" for hours after a /stop, re-98c75c88) and never while out of credits, so hitting a usage limit
    // returns at once to Idle with the "Out of credits" bubble.
    const bool trying = supActivity == Activity::Busy || supActivity == Activity::Working;
    view.credits = trying ? Credits{} : rawCredits(id, stored->info.account);
    view.activity = supActivity;
    // An AI the health check found cannot run shows down (steady red) rather than idle: grey means stopped and waiting
    // for input, and a prompt to it would not run (AGENTS.md: a failure is the log and the red cursor, never a transcript
    // item; models/GreyCursor.tla GreyMeansStopped). Work that runs still shows as it is.
    // Why the pip shows what it does (pipWhy_), set beside each colour it can take here.
    std::string pipWhy;
    if (view.activity == Activity::Down) {
        const auto ends = driverEnds_.find(id);
        pipWhy = ends != driverEnds_.end() && !ends->second.first.empty() ? "its driver is down: " + ends->second.first
                                                                          : std::string("its driver is down");
    } else if (view.activity != Activity::Idle) {
        pipWhy = "a turn or its harness's work runs";
    }
    if (view.activity == Activity::Idle) {
        const auto h = health_.find(stored->info.aiName);
        if (h != health_.end() && h->second.readiness == Readiness::NotReady) {
            view.activity = Activity::Down;
            pipWhy = "the health check found " + stored->info.aiName + " not ready" +
                     (h->second.reason.empty() ? std::string() : ": " + h->second.reason);
        } else if (running_.contains(id)) {
            view.activity = Activity::Working;
            pipWhy = "a file job runs";
        } else if (waiting_.contains(id) && pendingShowsWork(stopped(stored->info.aiName), view.credits.out)) {
            view.activity = Activity::Working;
            pipWhy = "pending work it waits on: a wake, a ledger declaration or a reply";
        } else {
            pipWhy = stopped(stored->info.aiName) ? "stopped by the person; waiting for their prompt"
                                                  : "waiting for the person";
        }
    }
    pipWhy_[id] = std::move(pipWhy);
    view.activeAgents = activity == activity_.end() ? 0 : activity->second.second;
    view.compacting = compacting_.contains(id);
    view.attention = attention_.mark(id);
    // When what friends see of it last changed (friends(), nexus_bus_status who): its state as shown, and its tool.
    const int shownAs = view.activity == Activity::Working || view.activity == Activity::Busy ? 1
        : view.activity == Activity::Down ? 2 : 0;
    const std::uint64_t now = goalClock_();
    if (auto& [as, since] = activitySince_[id]; as != shownAs || since == 0) as = shownAs, since = now;
    const EntryRef tool = !view.entries.empty() && view.entries.back()->kind == EntryKind::Tool ? view.entries.back()
                                                                                                : nullptr;
    if (auto& [entry, since] = toolSince_[id]; entry != tool) entry = tool, since = now;
    auto fresh = std::make_shared<const SessionView>(std::move(view));
    std::vector<SessionRef> sessions = state_.sessions();
    auto it = std::lower_bound(sessions.begin(), sessions.end(), id,
        [](const SessionRef& s, SessionId n) { return s->id < n; });
    if (it != sessions.end() && (*it)->id == id) {
        *it = fresh;
    } else {
        sessions.insert(it, fresh);
    }
    publishSessions(std::move(sessions));
}

void Hub::publishSessions(std::vector<SessionRef> sessions) {
    // The AIs as they were: one list, shared by every state until the registry's AIs change (stateAIs).
    Sessions next(std::move(sessions));
    next.setRequests(desk_.open());
    next.shareAIs(state_);
    next.setOffers(publicOffers());
    next.setTerminals(state_.terminalsServed(), state_.terminalEpoch(), state_.terminals());
    state_ = std::move(next);
}

// The AIs of the registry the hub holds, in its order, into the state the windows receive: who the AIs are is
// the server's, and a window shows a tab for each (sync/client.h applyAIs).
void Hub::setPrimaryName(std::string name) {
    if (name == primaryName_) return;
    primaryName_ = std::move(name);
    if (primary_) refresh(*primary_);
}

std::string Hub::primaryHarness() const {
    const auto* stored = primary_ ? store_.find(*primary_) : nullptr;
    return stored == nullptr ? std::string() : stored->info.harness;
}

accounts::AI addedAI(const std::string& name, const std::string& machine, const std::string& home) {
    accounts::AI added{name, {}, {}};
    const std::string dir = home + "/NexusWorkspaces/" + name;
    if (accounts::isMachine(machine) && accounts::isName(machine) && !home.empty() && accounts::isDir(dir))
        added.instances.push_back(accounts::Instance{machine, machine, dir});
    return added;
}

bool Hub::setHealth(const std::string& ai, Health health) {
    // A reason or fix is one plain line of bounded size: the roster's wire budget (accountRosterProblem) is measured
    // without them, and 256 AIs at the cap stay far inside its quarter of a snapshot.
    for (std::string* text : {&health.reason, &health.fix}) {
        if (text->size() > kHealthTextBytes) {
            std::size_t cut = kHealthTextBytes;
            while (cut > 0 && (static_cast<unsigned char>((*text)[cut]) & 0xC0) == 0x80) --cut;
            text->resize(cut);
        }
    }
    if (health.readiness != Readiness::NotReady) {
        health.reason.clear();
        health.fix.clear();
    }
    auto [it, made] = health_.try_emplace(ai, health);
    if (!made) {
        if (it->second == health) return false;
        it->second = std::move(health);
    }
    // The cursor of each of its sessions follows (refresh: not ready shows down).
    bool shown = false;
    for (SessionId id : store_.ids()) {
        const StoredSession* stored = store_.find(id);
        if (stored != nullptr && stored->info.aiName == ai && state_.find(id)) {
            refresh(id);
            shown = true;
        }
    }
    if (accounts_) {
        const auto before = state_.ais();
        stateAIs();
        return shown || state_.ais() != before;
    }
    return shown;
}

void Hub::stateAIs() {
    auto ais = windowRoster(*accounts_, indexAccounts(*accounts_), &refused_,
                                signInHooks_.has_value() && secretKeeper_ != nullptr,
                                responder_ ? responder_->accountRoutes() : std::nullopt, &health_, this);
    if (!state_.aisKnown() || state_.ais() != ais) {
        state_.setAIs(std::move(ais));
    }
    if (primary_) refresh(*primary_);
    for (SessionId id : store_.ids()) {
        if (store_.find(id)->driver.modelLimitPending)
            refresh(id);
    }
}


// ---- Coming back (sync/ledger.h, docs/coming-back.md, models/Ledger.tla) ----

namespace {

// What a bus message's prompt says of itself: its sender, its send time and its subject (sync/bus_peer.h headers).
struct BusHeader {
    std::string sender, sent, subject;
};

std::optional<BusHeader> busHeaderOf(const std::string& prompt) {
    if (!busPrompt(prompt)) return std::nullopt;
    const auto line = prompt.substr(0, prompt.find('\n'));
    BusHeader h;
    if (line.starts_with("Nexus message from ")) {
        h.sender = line.substr(19, line.find(" (id ") - 19);
    } else {
        h.sender = line.substr(13, line.find(" on the message bus (id ") - 13);
    }
    const auto sent = sentOf(prompt);
    h.sent = sent.empty() || sent.starts_with("at a time") ? std::string("a time not known") : sent;
    if (const auto at = prompt.find("\nSubject: "); at != prompt.npos) {
        const auto end = prompt.find('\n', at + 1);
        h.subject = prompt.substr(at + 10, (end == prompt.npos ? prompt.size() : end) - at - 10);
    }
    return h;
}

std::string hoursOf(std::uint64_t ms) {
    const auto minutes = ms / 60000;
    if (minutes < 120) return std::to_string(minutes) + " minutes";
    return std::to_string(minutes / 60) + " hours";
}

} // namespace

void Hub::owe(SessionId id, std::string said, bool hard) {
    auto& owed = owed_[id];
    owed.said.push_back(std::move(said));
    owed.hard = owed.hard || hard;
}

void Hub::serverStarted() {
    resumeMerges();     // every merge not done or failed, taken up again (docs/merge.md)
    const auto now = goalClock_();
    for (const auto id : store_.ids()) {
        const auto* s = store_.find(id);
        if (!s || s->driver.nextTurn <= 1) continue;     // a conversation that never had a turn left nothing behind
        std::string said = "The nexus server started again at " + utcOf(now) + " (a restart, a crash or a swap to a new "
            "build). Your harness starts fresh from its saved conversation. nexus restarted none of your background work; "
            "what it knows of each piece (ended by nexus, finished, or unknown) is said just above this, when any ran.";
        if (s->driver.working || s->driver.openTurn) said += " You were working when it stopped: that turn was cut.";
        // Never a transcript entry: the AI is told at its next turn, in the return summary, a prefix of that turn's
        // prompt that no window draws (docs/coming-back.md); the person sees nothing, and the server log has it
        // (Glenn, 2026-12-04: "remove arll these, log only.", "I'm talking only about what i see.").
        logQuiet(id, s->info.aiName, std::string("the server started again; its harness starts fresh") +
                 (s->driver.working || s->driver.openTurn ? ", and the turn it was working on was cut" : ""));
        owe(id, std::move(said), true);
    }
}

Presence Hub::presenceOf(const std::string& ai) const {
    if (const auto it = presence_.find(ai); it != presence_.end()) return it->second.second;
    std::pair<std::uint64_t, Presence> newest{0, Presence{}};
    for (const auto& [key, count] : store_.appliedFrom(dutyPrefix(ai))) {
        (void)count;
        if (const auto p = dutyFromKey(ai, key); p && p->first > newest.first) newest = *p;
    }
    presence_[ai] = newest;
    return newest.second;
}

namespace {
std::string freshPrefix(SessionId id) { return "nexus:fresh:" + std::to_string(id) + ":"; }
std::string stoppedKey(const std::string& ai) { return "nexus:stopped:" + ai; }
} // namespace

bool Hub::stopped(const std::string& ai) const {
    if (ai.empty()) return false;
    // What the hub holds in this run, the store's record or not (setStopped); else the store's, as a start finds it.
    if (const auto it = stopIntent_.find(ai); it != stopIntent_.end()) return it->second;
    return store_.applied(stoppedKey(ai)) % 2 == 1;
}

bool Hub::writeStop(const std::string& ai) {
    const auto it = stopIntent_.find(ai);
    if (it == stopIntent_.end()) return true;
    const std::string key = stoppedKey(ai);
    if ((store_.applied(key) % 2 == 1) == it->second) {
        stopUnwritten_.erase(ai);
        return true;
    }
    std::string failed;
    if (!storeCommit(0, {}, key, store_.applied(key) + 1, &failed)) {
        // Never silent: the stop holds in this run all the same, and its record is written again (writeStops).
        if (stopUnwritten_.insert(ai).second && quietLog_)
            quietLog_("ERROR: " + ai + ": " + (it->second ? "its stop" : "the end of its stop") + " was not written to "
                      "the store (" + failed + "); it holds in this run, and nexus writes it again until the store "
                      "takes it; a server that starts again before then finds " + ai +
                      (it->second ? " not stopped" : " stopped"));
        return false;
    }
    stopUnwritten_.erase(ai);
    return true;
}

// Unlike stopped(), this barrier survives the next prompt and advances on a second stop while already stopped.
// One durable counter per AI. Like the stop itself, a failed write holds in memory and is retried each pass.
std::uint64_t Hub::stopGeneration(const std::string& ai) const {
    const auto it = pendingGenerations_.find(ai);
    return it != pendingGenerations_.end() ? it->second : 1 + store_.applied("nexus:stop-generation:" + ai);
}

void Hub::writeGenerations() {
    for (auto it = pendingGenerations_.begin(); it != pendingGenerations_.end();) {
        const auto key = "nexus:stop-generation:" + it->first;
        std::string failed;
        while (store_.applied(key) + 1 < it->second)
            if (!storeCommit(0, {}, key, store_.applied(key) + 1, &failed)) break;
        if (store_.applied(key) + 1 == it->second) it = pendingGenerations_.erase(it);
        else ++it;
    }
}

void Hub::writeStops() {
    writeGenerations();
    for (const std::string& ai : std::vector<std::string>(stopUnwritten_.begin(), stopUnwritten_.end())) writeStop(ai);
}

void Hub::setStopped(const std::string& ai, bool on, const std::string& why) {
    if (ai.empty() || stopped(ai) == on) return;
    // The hub's state first, so that neither a stop nor the person's prompt depends on the record's write: a stop
    // whose record failed still holds what it holds, and the person's prompt still ends it (Johnny's walk of #1272).
    stopIntent_[ai] = on;
    if (on) stopSince_[ai] = goalClock_();
    else stopSince_.erase(ai);
    writeStop(ai);
    if (quietLog_)
        quietLog_(ai + (on ? ": stopped (" + why + "): nothing but the person's prompt opens a turn of it; its wakes and "
                             "other AIs' messages are held"
                           : ": its stop ended (" + why + "): what was held for it goes now"));
    friendsChanged();
    for (const SessionId id : store_.ids())
        if (const StoredSession* s = store_.find(id); s != nullptr && s->info.aiName == ai) refresh(id);
}

std::uint64_t Hub::conversationStart(SessionId id) const {
    std::uint64_t start = 0;
    const std::string prefix = freshPrefix(id);
    for (const auto& [key, count] : store_.appliedFrom(prefix)) {
        const std::string_view ms = std::string_view(key).substr(prefix.size());
        if (count == 0 || ms.empty() || ms.size() > 20 || ms.find_first_not_of("0123456789") != ms.npos) continue;
        start = std::max<std::uint64_t>(start, std::stoull(std::string(ms)));
    }
    return start;
}

void Hub::markFresh(SessionId id) {
    const std::string key = freshPrefix(id) + std::to_string(goalClock_());
    std::string failed;
    if (!store_.applied(key) && !storeCommit(0, {}, key, 1, &failed))
        logQuiet(id, std::string(), "its fresh start was not kept: " + failed);
}

std::size_t Hub::blankSession(SessionId id, const std::string& ai, const std::string& record, bool stopGoal) {
    const StoredSession* s = store_.find(id);
    if (s == nullptr) return 0;
    const std::size_t queued = s->queue.size();
    std::vector<SessionChange> changes;
    // The goal, stopped too by the person's stop (`stopGoal`; the coordinator's ruling of 2026-12-10, against Glenn's "It
    // means stop everything. The only thing not done is clearing the context."): standing work that keeps the AI going.
    // Nexus shows none and sends no reminder; a native one, which the harness holds (goalNextMs 0), is cleared in the
    // harness by its own command. The transcript keeps the record that it was set; the person can set it again.
    std::string clearGoal;
    if (stopGoal && !s->info.goal.empty()) {
        if (s->info.goalNextMs == 0 && responder_ != nullptr) {
            const std::string native = responder_->nativeGoal(id, s->info);
            if (!native.empty()) clearGoal = native + " clear";
        }
        auto info = s->info;
        logGoal("stopped by the person's stop", id, ai, info.goal.size());
        info.goal.clear();
        info.goalNextMs = 0;
        changes.push_back(infoChange(std::move(info)));
    }
    // Other AIs' messages waiting for the driver before: whatever of them the blank slate drops, its sender is told.
    std::vector<std::pair<std::string, std::string>> peerBefore;    // id, sender
    for (const auto& w : s->driver.waiting)
        if (const std::string mail = busHeaderId(w); !mail.empty()) peerBefore.push_back({mail, senderOf(w)});
    if (responder_ != nullptr) {
        auto more = responder_->blankSlate(id, queued, s->driver, clearGoal);
        changes.insert(changes.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    } else {
        changes.insert(changes.end(), queued, takeQueued());
        if (DriverState after = blankDriverState(s->driver); !(after == s->driver))
            changes.push_back({nullptr, {}, std::move(after)});
    }
    std::string failed;
    const bool ok = (changes.empty() && record.empty()) ||
                    storeCommit(changes.empty() ? 0 : id, changes, record, record.empty() ? 0 : 1, &failed);
    if (responder_ != nullptr) responder_->sent(id, ok);
    if (!ok) logQuiet(id, ai, "blank slate: the stop and the queue's drop were not stored: " + failed);
    if (ok)
        if (const StoredSession* now = store_.find(id))
            for (const auto& [mail, sender] : peerBefore)
                if (std::none_of(now->driver.waiting.begin(), now->driver.waiting.end(),
                                 [&](const std::string& w) { return busHeaderId(w) == mail; }) &&
                        !mailDelivered(id, mail))
                    dropMail(id, mail, sender, blankWhy_);
    refresh(id);
    return ok ? queued : 0;
}

void Hub::blankSlate(const std::string& ai, const std::vector<CarriedMail>& carried, const std::string& why) {
    blankWhy_ = why;
    // A stop of the AI first (stopped()): nothing given below, and nothing after, opens a turn of it until the person
    // prompts it (Glenn, 2026-12-09 evening: "stay stopped."; models/StopGrey.tla BlankIsStopped).
    pendingGenerations_[ai] = stopGeneration(ai) + 1;
    writeGenerations();
    if (pendingGenerations_.contains(ai) && quietLog_)
        quietLog_("ERROR: " + ai + ": stop generation not stored. Retrying while this server holds the stop.");
    setStopped(ai, true, "the blank slate");
    std::vector<SessionId> sessions;
    // A merge's summary pass is the merge's, not the AI's work: it runs on, and the merge completes (docs/merge.md).
    for (const SessionId id : store_.ids())
        if (const StoredSession* s = store_.find(id); s != nullptr && s->info.aiName == ai && !mergePass(id))
            sessions.push_back(id);
    std::size_t queued = 0;
    for (const SessionId id : sessions) queued += blankSession(id, ai, {}, true);
    blankWhy_ = "stopped";
    // Other AIs' messages the hub held for it (stopped or off duty, before this): dropped too, each sender told.
    readHeld();
    std::size_t heldDropped = 0;
    std::erase_if(held_, [&](const HeldMail& h) {
        if (std::find(sessions.begin(), sessions.end(), h.session) == sessions.end()) return false;
        if (!dropMail(h.session, h.id, senderOf(h.prompt), why)) return false;
        ++heldDropped;
        return true;
    });
    if (heldDropped != 0 && quietLog_)
        quietLog_(ai + ": blank slate: " + std::to_string(heldDropped) + " held message(s) from other AIs dropped");
    // Its declarations, every one: released as the AI's own release does (counter 2).
    std::vector<std::string> held;
    for (const auto& [key, count] : store_.appliedFrom(ownPrefix(ai)))
        if (count == 1 && ownFromKey(ai, key)) held.push_back(key);
    std::size_t dropped = 0;
    for (const std::string& key : held) {
        std::string failed;
        if (storeCommit(0, {}, key, 2, &failed)) ++dropped;
        else logQuiet(sessions.empty() ? 0 : sessions.front(), ai, "blank slate: a declaration was not dropped: " + failed);
    }
    const std::size_t wakes = responder_ != nullptr ? responder_->cancelSelfWakes(ai) : 0;
    for (const SessionId id : sessions) refresh(id);
    friendsChanged();
    if (quietLog_) quietLog_(ai + ": blank slate: " + std::to_string(sessions.size()) +
             " session(s) stopped, " + std::to_string(queued) + " queued prompt(s) dropped, " +
             std::to_string(wakes) + " self-wake(s) cancelled, " + std::to_string(dropped) +
             " declaration(s) dropped (a remote nexus_ssh job keeps running: nexus_ssh has no verb that stops one)");
    // Friends' mail that waited in the sessions the person closed (the archive keeps their driver state): dropped as the
    // blank slate drops what waits, never silently: each sender told (sync/stop_rule.h kStopHoldsPeerMail; before
    // 2026-12-11 it was carried to the session that remains and held there).
    // Each is marked in the session it waited in (`from`), its own envelope's id alone (busHeaderId: a header quoted in
    // its body names nothing).
    for (const CarriedMail& mail : carried) {
        const std::string id = busHeaderId(mail.prompt);
        if (id.empty()) {
            // A message from an AI outside nexus (no nexus message id): nexus has no delivery path back to its sender.
            if (quietLog_)
                quietLog_(ai + ": blank slate: a message from an AI outside nexus that waited in closed session " +
                          std::to_string(mail.from) + " was dropped (" + ai + " was " + why +
                          "); its sender cannot be told by nexus");
            continue;
        }
        if (!dropMail(mail.from, id, senderOf(mail.prompt), why, ai) && quietLog_)
            quietLog_(ai + ": blank slate: message " + id + " that waited in closed session " +
                      std::to_string(mail.from) + " was dropped, but its drop was not stored: its sender may not be told");
    }
}

std::vector<Ownership> Hub::ownedBy(const std::string& ai) const {
    std::vector<Ownership> out;
    for (const auto& [key, count] : store_.appliedFrom(ownPrefix(ai)))
        if (const auto own = ownFromKey(ai, key); own && count == 1) out.push_back(*own);
    std::sort(out.begin(), out.end(), [](const Ownership& a, const Ownership& b) {
        return a.since != b.since ? a.since < b.since : a.id < b.id;
    });
    return out;
}

// One of an AI's other conversations not at work, for its ledger: its id, its name, and its state as the server holds
// it now (Hub::ledgerView).
std::string Hub::otherConversation(SessionId other, const StoredSession& s, Activity activity) const {
    const auto& info = s.info;
    const std::string& name = !info.name.empty() ? info.name : !info.harnessName.empty() ? info.harnessName
                                                                                          : info.promptName;
    std::string line = "your conversation " + std::to_string(other) +
        (name.empty() ? std::string() : " (\"" + name + "\")") + ": ";
    if (const auto c = credits_.find(other); c != credits_.end() && c->second.out)
        line += "out of credits" +
            (c->second.resetAt != 0 ? ", until " + utcOf(c->second.resetAt * 1000) : std::string());
    else if (activity == Activity::Down)
        line += "stopped, its driver down";
    else
        line += "idle, no turn open";
    const std::size_t waits = s.driver.waiting.size() + s.queue.size();
    if (waits != 0)
        line += "; " + std::to_string(waits) + (waits == 1 ? " prompt waits" : " prompts wait") + " for its next turn";
    return line + ". nexus started nothing there for you";
}

LedgerView Hub::ledgerView(SessionId id, const std::vector<std::string>* waiting) {
    readHeld();
    LedgerView view;
    view.now = goalClock_();
    const auto* self = store_.find(id);
    if (!self) return view;
    const auto& ai = self->info.aiName;
    view.presence = presenceOf(ai);
    view.owned = ownedBy(ai);
    std::set<std::string> heldIds;
    for (const auto& h : held_) heldIds.insert(std::to_string(h.session) + ":" + h.id);
    for (const auto other : store_.ids()) {
        const auto* s = store_.find(other);
        if (!s) continue;
        if (s->info.aiName == ai) {
            // Its other conversations at work; and those not at work, with their state, so that one that stalled
            // while the AI was away is seen (a conversation that never had a turn is left out).
            if (other != id) {
                const auto a = activity_.find(other);
                if (a != activity_.end() && (a->second.first == Activity::Working || a->second.first == Activity::Busy)) {
                    std::string line = "your conversation " + std::to_string(other) + " is working";
                    if (a->second.second > 1)
                        line += " (" + std::to_string(a->second.second - 1) + " sub-agents or background programs)";
                    view.working.push_back(line);
                } else if (s->driver.nextTurn > 1) {
                    view.others.push_back(otherConversation(other, *s, a == activity_.end() ? Activity::Idle
                                                                                            : a->second.first));
                }
            }
            // Messages waiting for it: given to its driver for the next turn, then those nexus holds, oldest first.
            for (const auto& prompt : other == id && waiting ? *waiting : s->driver.waiting)
                if (const auto h = busHeaderOf(prompt))
                    view.waiting.push_back({h->sender, h->subject, h->sent, "for this turn or the next"});
            view.personQueued += s->queue.size();
            continue;
        }
        // Its messages to another AI, not yet given in a turn.
        for (const auto& [index, prompt] : s->busPrompts) {
            (void)index;
            const auto ids = nativeIdsIn(prompt.substr(0, prompt.find('\n')));
            if (ids.size() != 1 || !prompt.starts_with("Nexus message from " + ai + " (id ")) continue;
            const bool given = store_.applied(mailKey(other, ids[0])) != 0;
            const bool held = !given && store_.applied(heldKey(other, ids[0])) != 0;
            if (!held && (!given || mailDelivered(other, ids[0]) || returned(other, ids[0]))) continue;
            const auto h = busHeaderOf(prompt);
            view.sent.push_back({s->info.aiName, h ? h->subject : std::string(), h ? h->sent : "a time not known",
                                 busDelivery(id, ids[0]), ids[0]});
        }
    }
    // Oldest first by the time each was sent (an ISO time sorts as text; one not known goes first), so the summary's
    // "newest" are the newest.
    std::stable_sort(view.sent.begin(), view.sent.end(), [](const LedgerView::Mail& a, const LedgerView::Mail& b) {
        const auto key = [](const LedgerView::Mail& m) {
            return !m.sent.empty() && m.sent[0] >= '0' && m.sent[0] <= '9' ? m.sent : std::string();
        };
        return key(a) < key(b);
    });
    for (const auto& h : held_) {
        const auto* s = store_.find(h.session);
        if (!s || s->info.aiName != ai) continue;
        if (const auto header = busHeaderOf(h.prompt))
            view.waiting.push_back({header->sender, header->subject, header->sent,
                                    view.presence.duty == Duty::Off ? "held by nexus until you are back on duty"
                                                                    : "held by nexus"});
    }
    const KindsOff muted = notifyOff(ai);
    std::vector<std::string> watchedUnavailable;
    for (const auto& f : friends()) {
        if (f.name == ai || !friendUnavailable(f)) continue;
        const bool relied = reliesOn(ai, f.name);
        const bool hard = f.outOfCredits || friendZeroCredits(f) || friendDownOrSignedOut(f) || f.blocked;
        const NoteKind kind = (f.outOfCredits || friendZeroCredits(f)) ? NoteKind::Credits
            : friendDownOrSignedOut(f) ? NoteKind::SessionBroke
            : f.blocked ? NoteKind::Blocked : NoteKind::OffDuty;
        if (!relied && (!hard || (muted & bit(kind)) != 0)) continue;
        std::string line = f.offDuty && !f.outOfCredits && !friendZeroCredits(f) && !friendDownOrSignedOut(f)
            ? friendUnavailableLine(f, presenceLine(presenceOf(f.name), view.now))
            : friendUnavailableLine(f);
        if (line.empty()) continue;
        if (relied) view.unavailable.push_back(std::move(line));
        else watchedUnavailable.push_back(std::move(line));
    }
    view.unavailable.insert(view.unavailable.end(),
                            std::make_move_iterator(watchedUnavailable.begin()),
                            std::make_move_iterator(watchedUnavailable.end()));
    return view;
}

std::string Hub::returnSummary(SessionId id, const std::vector<std::string>* waiting) {
    const auto* s = store_.find(id);
    if (!s) return {};
    readHeld();
    const bool restarted = driverRestarted_.erase(id) > 0;
    const auto now = goalClock_();
    Owed owed;
    if (const auto it = owed_.find(id); it != owed_.end()) {
        owed = std::move(it->second);
        owed_.erase(it);
    }
    if (const auto it = lastAccount_.find(id); it != lastAccount_.end() && it->second != s->info.account) {
        owed.said.push_back("Your account changed from " + (it->second.empty() ? std::string("none") : it->second) +
                            " to " + (s->info.account.empty() ? std::string("none") : s->info.account) + ".");
        owed.hard = true;
    }
    lastAccount_[id] = s->info.account;
    if (const auto it = lastTurnMs_.find(id); it != lastTurnMs_.end() && now > it->second + kReturnGapMs)
        owed.said.push_back("It has been " + hoursOf(now - it->second) + " since your last turn here.");
    lastTurnMs_[id] = now;
    // A fresh conversation (the AI has not replied in it: new, or cleared by the person) is no return: nothing owed to it
    // is said, and an until time passed is not carried into it (models/Ledger.tla NoneWhenFresh).
    const bool fresh = std::none_of(s->transcript.begin(), s->transcript.end(),
                                    [](const EntryRef& e) { return e && e->kind == EntryKind::AI; });
    for (const auto& own : ownedBy(s->info.aiName)) {
        const auto key = s->info.aiName + ":" + own.id;
        if (own.until == 0 || own.until > now || askedUntil_.contains(key)) continue;
        askedUntil_.insert(key);
        owed.said.push_back(own.id + " (" + own.what + ") is past its until time, " + utcOf(own.until) +
                            ": release it with nexus_own release, or declare it again with a later until.");
    }
    if (fresh) return {};
    auto view = ledgerView(id, waiting);
    if (restarted && owed.said.empty() && !view.unavailable.empty()) {
        owed.said.push_back("Your driver restarted; current collaborator availability was restored below.");
        owed.hard = true;
    }
    if (owed.said.empty()) return {};
    if (!owed.hard && !inFlight(view) && view.unavailable.empty()) return {};
    view.changed = std::move(owed.said);
    // What it declared and was named in an earlier summary of this conversation, unchanged since, is one count line;
    // the rest is named, and marked named here (toldKey; models/Ledger.tla FoldOnlyTold, NoReprint). Changed: past its
    // until time since it was named. nexus_own list names every one. A released declaration's marks stay, as its own
    // key does (the store has no removal); nothing reads them again, and the key's time keeps them from another's.
    std::vector<Ownership> named;
    for (auto& own : view.owned) {
        const std::uint64_t want = own.until != 0 && own.until <= view.now ? 2 : 1;
        const auto key = toldKey(s->info.aiName, id, own);
        std::uint64_t told = store_.applied(key);
        if (told == want) {
            ++view.ownedFolded;
            continue;
        }
        for (std::string problem; told < want; ++told)
            if (!storeCommit(0, {}, key, told + 1, &problem)) {
                logQuiet(id, s->info.aiName, "the return summary named " + own.id + " but could not keep that it did "
                         "(it is named again next time): " + problem);
                break;
            }
        named.push_back(std::move(own));
    }
    view.owned = std::move(named);
    return renderLedger(view, kReturnHead, kReturnSentNamed, kReturnOthersNamed) + "\n\n";
}

void Hub::interrupted(SessionId id, std::string why) {
    if (store_.find(id) == nullptr || why.empty()) return;
    owe(id, std::move(why), true);
}

std::string Hub::setDuty(SessionId from, const std::string& ai, const LedgerAsk& ask, std::string& why) {
    const auto now = goalClock_();
    const auto was = presenceOf(ai);
    if (ask.state.empty()) return "Your presence: " + presenceLine(was, now) + ".";
    const auto duty = dutyNamed(ask.state);
    if (!duty) {
        why = "Give state as on, available or off (or none, to ask what it is).";
        return {};
    }
    Presence next{*duty, now, 0, {}};
    if (!ask.until.empty()) {
        const auto until = untilOf(ask.until, now);
        if (!until) {
            why = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
            return {};
        }
        next.until = *until;
    }
    if (!ask.note.empty()) {
        if (!oneLine(ask.note, kMaxDutyNote)) {
            why = "Give the note as one line of at most " + std::to_string(kMaxDutyNote) + " bytes.";
            return {};
        }
        next.note = ask.note;
    }
    const auto n = presence_[ai].first + 1;
    std::string problem;
    if (!storeCommit(0, {}, dutyKey(ai, n, next), 1, &problem)) {
        why = "Your presence was not kept: " + problem;
        return {};
    }
    presence_[ai] = {n, next};
    friendsChanged();
    const std::string set = "You are " + presenceLine(next, now) + ".";
    if (was.duty != Duty::Off || next.duty == Duty::Off) {
        if (next.duty == Duty::Off)
            return set + " Other AIs' messages wait for you: nexus holds theirs and tells each sender so; the person's "
                         "prompts still come. Nothing is lost. Come back with nexus_duty on (or available).";
        if (next.duty == Duty::Available)
            return set + " Messages still come and wake you when idle, but never into a turn you are in.";
        return set;
    }
    // Back from off duty: the answer is the return summary, and what is held for the AI goes to it now.
    auto view = ledgerView(from);
    view.changed.push_back(set + " You were off duty since " + utcOf(was.since) + ".");
    return renderLedger(view, kReturnHead);
}

std::string Hub::ledgerAsk(SessionId from, const LedgerAsk& ask, std::string& why) {
    why.clear();
    const auto* source = store_.find(from);
    if (!source || !accounts_ || !accounts_->aiNamed(source->info.aiName)) {
        why = "Ask from a configured nexus AI's conversation.";
        return {};
    }
    readHeld();
    const auto& ai = source->info.aiName;
    const auto now = goalClock_();
    if (ask.action == "duty") return setDuty(from, ai, ask, why);
    if (ask.action == "list") {
        auto view = ledgerView(from);
        for (const auto id : store_.ids())
            if (const auto* s = store_.find(id);
                    s && s->info.aiName == ai && (!s->driver.endedWork.empty() || !s->driver.endedWorkLater.empty())) {
                // Shown as the AI will be sent it next: newer evidence over the line it supersedes.
                auto lines = s->driver.endedWork;
                supersedeEndedWork(lines, s->driver.endedWorkLater, true);
                view.endedWork.push_back("- notice ended-work-" + std::to_string(s->driver.endedWorkId) +
                                         ", conversation " + std::to_string(id) + ":");
                for (const auto& line : lines) view.endedWork.push_back("  - " + line);
            }
        return renderLedger(view, kLedgerHead);
    }
    if (ask.action == "declare") {
        if (!oneLine(ask.what, kMaxOwnWhat)) {
            why = "Say what you own in what: one line of at most " + std::to_string(kMaxOwnWhat) + " bytes.";
            return {};
        }
        if (!ask.howToStop.empty() && !oneLine(ask.howToStop, kMaxOwnHowToStop)) {
            why = "Give how_to_stop as one line of at most " + std::to_string(kMaxOwnHowToStop) + " bytes.";
            return {};
        }
        Ownership own{{}, ask.what, ask.howToStop, now, 0, from};
        if (!ask.until.empty()) {
            const auto until = untilOf(ask.until, now);
            if (!until) {
                why = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
                return {};
            }
            own.until = *until;
        }
        const auto all = store_.appliedFrom(ownPrefix(ai));
        std::size_t heldNow = 0;
        for (const auto& [key, count] : all) heldNow += count == 1;
        if (heldNow >= kMaxOwnedPerAI) {
            why = "You hold " + std::to_string(heldNow) + " declarations, the most there may be; release one first "
                  "(nexus_own list shows them).";
            return {};
        }
        own.id = "own-" + std::to_string(all.size() + 1);
        std::string problem;
        if (!storeCommit(0, {}, ownKey(ai, own), 1, &problem)) {
            why = "It was not kept: " + problem;
            return {};
        }
        return "Declared " + own.id + ": " + own.what + ". It stays on your ledger, across restarts, until you release "
               "it (nexus_own release " + own.id + ")" +
               (own.until ? "; at " + utcOf(own.until) + " your next turn asks you about it" : std::string()) + ".";
    }
    if (ask.action == "release") {
        if (!ask.id.starts_with("own-")) {
            why = "Name what to release by the id nexus_own list shows: own-<n>, or ended-work-<n>.";
            return {};
        }
        for (const auto& [key, count] : store_.appliedFrom(ownIdPrefix(ai, ask.id))) {
            const auto own = ownFromKey(ai, key);
            if (!own) continue;
            if (count != 1) return own->id + " was released already.";
            std::string problem;
            if (!storeCommit(0, {}, key, 2, &problem)) {
                why = "It was not released: " + problem;
                return {};
            }
            return "Released " + own->id + ": " + own->what + ".";
        }
        why = "No declaration " + ask.id + " of yours. nexus_own list shows what you hold.";
        return {};
    }
    why = "The action is declare, release or list (nexus_own), or duty (nexus_duty).";
    return {};
}

} // namespace nexus::sync
