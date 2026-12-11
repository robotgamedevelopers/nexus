#include "sync/client.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

#include "accounts/registry.h"
#include "sync/formats.h"

namespace nexus::sync {

bool blankText(const std::string& text) {
    return std::all_of(text.begin(), text.end(),
        [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; });
}

std::string linkStatus(LinkPhase phase, const std::string& host, std::uint64_t heardMsAgo, const std::string& problem) {
    switch (phase) {
        case LinkPhase::Connecting:
            return "Connecting to " + host;
        case LinkPhase::Failed:
            return host + ": " + problem;
        case LinkPhase::Connected:
            if (heardMsAgo < kQuietMs)
                return std::string();
            return "No contact with " + host + " for " + std::to_string(heardMsAgo / 1000) + " s";
    }
    return std::string();
}

bool linkLost(LinkPhase phase, std::uint64_t heardMsAgo) {
    return phase != LinkPhase::Connected || heardMsAgo >= kQuietMs;
}

CursorState cursorOf(LinkPhase phase, std::uint64_t heardMsAgo, const Mirror& mirror, std::size_t tabId) {
    return withCredits(cursorFrom(phase, heardMsAgo, mirror.activity(tabId)), mirror.credits(tabId));
}

CursorState withCredits(CursorState state, const Credits& credits) {
    // Out of credits at rest is red (Glenn, 2026-12-10: "When an AI is out of credits, they should have a red prompt,
    // and their circle in the menu should be red."; 2026-12-11), which supersedes re-5627d95c's grey pip; trying stays
    // blue, a break stays Down, a lost link stays Lost.
    return credits.out && state == CursorState::Idle ? CursorState::OutOfCredits : state;
}

bool showsOutOfCredits(CursorState state, const Credits& credits) {
    return credits.out && state != CursorState::Busy && state != CursorState::Working;
}

CursorState cursorFrom(LinkPhase phase, std::uint64_t heardMsAgo, const Activity* activity) {
    if (linkLost(phase, heardMsAgo)) {
        return CursorState::Lost;
    }
    if (activity == nullptr) {
        return CursorState::Lost;
    }
    switch (*activity) {
        case Activity::Working: return CursorState::Working;
        case Activity::Busy:
            return CursorState::Busy;
        case Activity::Down:
            return CursorState::Down;
        case Activity::Idle:
            break;
    }
    return CursorState::Idle;
}

bool takePrompt(Model& model, std::size_t i, std::size_t limit, std::string* text, std::string* why) {
    if (i >= model.tab_count() || model.tab(i).kind != TabKind::AI)
        return false;
    const std::string& draft = model.tab(i).draft;
    if (blankText(draft))
        return false;
    if (draft.size() > limit) {
        if (why != nullptr)
            *why = "This prompt is " + std::to_string((draft.size() + 1023) / 1024) + " KiB; the limit is " +
                std::to_string(limit / 1024) + " KiB.";
        return false;
    }
    *text = draft;
    model.set_draft(i, std::string());
    return true;
}

SessionId sessionOf(const Model& model, std::size_t i, const Mirror& mirror) {
    if (i >= model.tab_count() || model.tab(i).kind != TabKind::AI) {
        return 0;
    }
    return mirror.session(model.tab(i).id);
}

bool aiNameShown(std::string_view name) {
    return accounts::isName(name);
}

std::vector<AIInfo> aisOf(const Sessions& state, std::vector<std::string>* dropped, std::size_t* past) {
    std::vector<AIInfo> out;
    std::unordered_set<std::string_view> named;
    std::unordered_set<std::string_view> refused;
    std::size_t over = 0;
    const auto take = [&](const std::string& name, const std::string& model) {
        if (named.count(name) != 0 || refused.count(name) != 0) {
            return;
        }
        if (!aiNameShown(name)) {
            refused.insert(name);
            if (dropped != nullptr) {
                dropped->push_back(name);
            }
            return;
        }
        named.insert(name);
        if (out.size() == kMaxAITabs) {
            ++over;
            return;
        }
        out.push_back(AIInfo{name, model});
    };
    const auto done = [&] {
        if (past != nullptr) {
            *past = over;
        }
        return out;
    };
    if (state.aisKnown()) {
        for (const ServerAI& f : state.ais()) {
            take(f.name, std::string());
        }
        return done();
    }
    for (const SessionRef& s : state.sessions()) {
        if (s->info.aiName == kPrimaryChat) continue;
        take(s->info.aiName, s->info.model);
    }
    return done();
}

AIChanges applyAIs(Model& model, const std::vector<AIInfo>& ais, bool exact,
        const std::vector<std::string>& savedOrder, KeptDrafts* kept) {
    AIChanges changes;
    std::unordered_set<std::string_view> listed;
    for (const AIInfo& f : ais) {
        listed.insert(f.name);
    }
    if (exact) {
        changes.removed = model.remove_ais([&](const Tab& tab) {
            if (tab.primaryChat() || listed.count(tab.name) != 0) {
                return false;
            }
            // What the person typed to the AI stays, for when the AI is back.
            if (kept != nullptr && !tab.draft.empty()) {
                (*kept)[tab.name] = tab.draft;
                changes.put.emplace_back(tab.name, tab.draft);
                changes.keptChanged = true;
            }
            return true;
        });
    }
    // The AIs without a tab: those the saved order names, in its order, then the rest in the list's.
    std::unordered_set<std::string_view> standing;
    for (std::size_t i = 0; i < model.tab_count(); ++i) {
        if (model.tab(i).kind == TabKind::AI) {
            standing.insert(model.tab(i).name);
        }
    }
    std::unordered_map<std::string_view, const AIInfo*> fresh;
    for (const AIInfo& f : ais) {
        if (standing.count(f.name) == 0) {
            fresh.emplace(f.name, &f);
        }
    }
    std::vector<AIInfo> ordered;
    ordered.reserve(fresh.size());
    std::unordered_set<std::string_view> placed;
    for (const std::string& name : savedOrder) {
        const auto at = fresh.find(name);
        if (at != fresh.end() && placed.insert(at->first).second) {
            ordered.push_back(*at->second);
        }
    }
    for (const AIInfo& f : ais) {
        if (fresh.count(f.name) != 0 && placed.insert(f.name).second) {
            ordered.push_back(f);
        }
    }
    std::size_t at = 0;
    changes.added = model.add_ais(std::move(ordered), &at);
    if (kept != nullptr && !kept->empty()) {
        for (std::size_t i = at; i < at + changes.added.size(); ++i) {
            const auto draft = kept->find(model.tab(i).name);
            if (draft != kept->end()) {
                changes.taken.emplace_back(draft->first, draft->second);
                model.set_draft(i, std::move(draft->second));
                kept->erase(draft);
                changes.keptChanged = true;
            }
        }
    }
    return changes;
}

bool stopTarget(const Model& model, std::size_t i, const Mirror& mirror, SessionId* session) {
    const SessionId id = sessionOf(model, i, mirror);
    if (id == 0) {
        return false;
    }
    *session = id;
    return true;
}

std::vector<Action> stopAllActions(const Sessions& state, const std::string& ai, SessionId shown,
                                   const std::optional<std::string>& capabilities) {
    std::vector<Action> out;
    const auto add = [&out](SessionId id) {
        if (id == 0 || std::any_of(out.begin(), out.end(), [id](const Action& a) { return a.session == id; })) return;
        Action stop;
        stop.kind = ActionKind::Stop;
        stop.session = id;
        out.push_back(std::move(stop));
    };
    const bool blank = capabilities && hasCapability(*capabilities, kCapBlankSlate);
    if (!blank) {
        add(shown);
        for (const auto& s : state.sessions())
            if (s && s->info.aiName == ai) add(s->id);
        if (capabilities) return out;   // a server known to lack the blank slate: the plain stops, as before
    }
    // The blank slate's one stop, naming the shown session, or the AI's first the state holds.
    SessionId named = shown;
    for (const auto& s : state.sessions())
        if (named == 0 && s && s->info.aiName == ai) named = s->id;
    if (named == 0) return out;
    Action all;
    all.kind = ActionKind::Stop;
    all.session = named;
    all.text = std::string(kStopAll);
    out.push_back(std::move(all));
    return out;
}

std::vector<Action> closeActions(const Model& model, std::size_t i, const Mirror& mirror, bool archive,
                                 SessionId session, const std::optional<std::string>& capabilities) {
    const SessionId id = session ? session : sessionOf(model, i, mirror);
    if (id == 0 || model.tab(i).primaryChat()) {
        return {};
    }
    Action close;
    close.kind = ActionKind::Close;
    close.session = id;
    if (archive) close.text = std::string(kArchiveClose);
    Action ensure;
    ensure.kind = ActionKind::Ensure;
    ensure.aiName = model.tab(i).name;
    if (!archive) return {close, ensure};
    // An archive stops the session's turn first (a stop of a session at rest stops nothing): that session's alone, never
    // the blank slate a plain stop is (kCapStopBlank).
    Action stop;
    stop.kind = ActionKind::Stop;
    stop.session = id;
    if (!capabilities || hasCapability(*capabilities, kCapStopBlank)) stop.text = std::string(kArchiveClose);
    return {stop, close, ensure};
}

} // namespace nexus::sync
