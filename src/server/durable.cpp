#include "server/durable.h"

#include <cstdio>
#include <optional>

namespace nexus::server {

namespace {
constexpr std::uint8_t kContextBoundary = 4;

// The store keeps an entry's kind as it was written; a kind this build does not know (a later server's) is shown as a
// notice, a plain dim line, and never handed on as a kind the window cannot draw.
sync::EntryRef toRef(const store::Entry& e) {
    const bool known = e.kind <= static_cast<std::uint8_t>(EntryKind::Tool) ||
        e.kind == static_cast<std::uint8_t>(EntryKind::Bus);
    const EntryKind kind = known ? static_cast<EntryKind>(e.kind) : EntryKind::Notice;
    return std::make_shared<const sync::SessionEntry>(sync::SessionEntry{kind, e.text, e.closed, e.account_email_end,
        kind == EntryKind::Notice && e.detail_start <= e.text.size() ? e.detail_start : 0,
        kind == EntryKind::Notice && e.answer, kind == EntryKind::AI && e.continues,
        (kind == EntryKind::AI || kind == EntryKind::Tool || kind == EntryKind::Bus) && e.peer,
        kind == EntryKind::Notice && e.compaction});
}

sync::DriverState toState(const store::Driver& d) {
    return sync::DriverState{d.next_turn, d.open_turn, d.session, d.waiting, d.summary, d.session_dir, d.session_account,
        d.continuation_prompt, d.exhausted_accounts, d.model_limit_pending, d.working, d.waiting_goals, d.goal_turn, d.queued_goals,
        d.turn_mail, d.ended_work, d.driver_live, d.ended_work_id, d.ended_work_turn, d.ended_work_repeat,
        d.ended_work_later};
}

store::Driver toDriver(const sync::DriverState& d) {
    return store::Driver{d.nextTurn, d.openTurn, d.session, d.waiting, d.summary, d.sessionDir, d.sessionAccount,
        d.continuationPrompt, d.exhaustedAccounts, d.modelLimitPending, d.working, d.waitingGoals, d.goalTurn, d.queuedGoals,
        d.turnMail, d.endedWork, d.driverLive, d.endedWorkId, d.endedWorkTurn, d.endedWorkRepeat,
        d.endedWorkLater};
}

sync::SessionInfo toInfo(const store::Info& i) {
    sync::SessionInfo out{i.ai_name, i.harness, i.account, i.model, i.effort, i.instance, i.auto_account};
    out.goal = i.goal;
    out.goalNextMs = i.goal_next_ms;
    out.name = i.name;
    out.harnessName = i.harness_name;
    out.promptName = i.prompt_name;
    out.clean = i.clean;
    return out;
}

store::Info toStored(const sync::SessionInfo& i) {
    store::Info out{i.aiName, i.harness, i.account, i.model, i.effort, i.instance, i.autoAccount, i.goal, i.goalNextMs};
    out.name = i.name;
    out.harness_name = i.harnessName;
    out.prompt_name = i.promptName;
    out.clean = i.clean;
    return out;
}

} // namespace

bool DurableStore::open(store::Fs& fs, const std::string& dir, std::string* why, const store::StoreOptions& options) {
    sessions_.clear();
    closed_.clear();
    busy_ = false;
    // A store this one held is closed first, which releases its lock: an open again is this process's own.
    store_.reset();
    store::Status s = store::Store::open(fs, dir, options, store_, &report_);
    if (!s.is_ok()) {
        store_.reset();
        busy_ = s.code() == store::Status::Code::Busy;
        if (why != nullptr) {
            *why = s.message();
        }
        return false;
    }
    for (const auto& [id, session] : store_->sessions()) {
        if (session.info.closed) {
            closed_.insert(id);     // kept in the store as it was closed; nothing of it is needed in memory
            continue;
        }
        sync::StoredSession& t = sessions_[id];
        t.info = toInfo(session.info);
        for (const store::Entry& e : session.transcript) {
            if (e.kind == kContextBoundary) {
                ++t.info.contextEpoch;
                t.transcript.clear();
                t.busPrompts.clear();
                continue;
            }
            if (!e.bus_prompt.empty()) t.busPrompts.emplace(t.transcript.size(), e.bus_prompt);
            t.transcript.push_back(toRef(e));
        }
        t.queue = session.queue;
        t.driver = toState(session.driver);
    }
    return true;
}

const sync::StoredSession* DurableStore::find(sync::SessionId id) const {
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : &it->second;
}

std::vector<sync::SessionId> DurableStore::ids() const {
    std::vector<sync::SessionId> out;
    for (const auto& [id, session] : sessions_) {
        out.push_back(id);
    }
    return out;
}

bool DurableStore::commit(sync::SessionId id, const std::vector<sync::SessionChange>& changes,
                          const std::string& client, std::uint64_t num, std::string* why) {
    if (store_ == nullptr) {
        if (why != nullptr) {
            *why = "the store is not open";
        }
        return false;
    }
    if (!changes.empty() && closed_.contains(id)) {
        if (why != nullptr) {
            *why = "session " + std::to_string(id) + " is closed: it takes no change";
        }
        return false;
    }
    const auto held = sessions_.find(id);
    for (std::size_t i = 0; i < changes.size(); ++i) {
        if (changes[i].close && (held == sessions_.end() || i + 1 != changes.size())) {
            if (why != nullptr) {
                *why = "session " + std::to_string(id) + ": a close is the last change of a step to a session held";
            }
            return false;
        }
    }
    // A close is written as the session's info, as it is by then, with the closed tag (store.h).
    std::optional<sync::SessionInfo> info;
    if (held != sessions_.end()) {
        info = held->second.info;
    }
    std::vector<store::Change> out;
    out.reserve(changes.size());
    for (const sync::SessionChange& c : changes) {
        store::Change sc;
        if (c.info) {
            info = *c.info;
        }
        if (c.close) {
            sc.kind = store::Change::Kind::SetInfo;
            sc.info = toStored(*info);
            sc.info.closed = fault_ != TestFault::VolatileClose;
        } else if (c.clearTranscript) {
            sc.kind = store::Change::Kind::Append;
            sc.entry = store::Entry{kContextBoundary, "Context cleared.", true, 0};
        } else if (c.take) {
            sc.kind = store::Change::Kind::Dequeue;
        } else if (c.info) {
            sc.kind = store::Change::Kind::SetInfo;
            sc.info = toStored(*c.info);
        } else if (c.driver) {
            sc.kind = store::Change::Kind::SetDriver;
            sc.driver = toDriver(*c.driver);
        } else if (c.entry) {
            sc.kind = store::Change::Kind::Append;
            sc.entry = store::Entry{static_cast<std::uint8_t>(c.entry->kind), c.entry->text, c.entry->closed,
                                    c.entry->accountEmailEnd, c.entry->detailStart,
                                    c.entry->kind == EntryKind::Bus ? c.prompt : std::string{},
                                    c.entry->kind == EntryKind::Notice && c.entry->answer,
                                    c.entry->kind == EntryKind::AI && c.entry->continues,
                                    (c.entry->kind == EntryKind::AI || c.entry->kind == EntryKind::Tool ||
                                     c.entry->kind == EntryKind::Bus) && c.entry->peer,
                                    c.entry->kind == EntryKind::Notice && c.entry->compaction};
        } else {
            sc.kind = store::Change::Kind::Enqueue;
            sc.prompt = c.prompt;
        }
        out.push_back(std::move(sc));
    }
    store::Status s = store_->commit(id, out, client, num);
    sayNote();
    if (!s.is_ok()) {
        if (why != nullptr) {
            *why = s.message();
        }
        return false;
    }
    if (!changes.empty()) {
        const bool made = held == sessions_.end();
        sync::StoredSession& t = sessions_[id];     // the store refused the step had it not held or made the session
        const bool wasClean = t.info.clean;
        sync::applyStoredStep(t, made, changes);
        if (fault_ == TestFault::NeverDirty && !made) t.info.clean = wasClean;
        if (changes.back().close) {
            sessions_.erase(id);
            closed_.insert(id);
        }
    }
    return true;
}

// A compaction the store refused (store::Store::take_note): said in the server's log, once.
void DurableStore::sayNote() {
    if (const std::string note = store_->take_note(); !note.empty()) {
        std::fprintf(stderr, "nexus-server: store: %s\n", note.c_str());
    }
}

void DurableStore::beginBatch() {
    if (store_ != nullptr) {
        store_->begin_batch();
    }
}

bool DurableStore::flush(std::string* why) {
    if (store_ == nullptr) {
        if (why != nullptr) {
            *why = "the store is not open";
        }
        return false;
    }
    const store::Status s = store_->flush();
    sayNote();
    if (!s.is_ok()) {
        if (why != nullptr) {
            *why = s.message();
        }
        return false;
    }
    return true;
}

std::uint64_t DurableStore::applied(const std::string& client) const {
    return store_ == nullptr ? 0 : store_->applied(client);
}

std::vector<std::pair<std::string, std::uint64_t>> DurableStore::appliedFrom(const std::string& prefix) const {
    return store_ == nullptr ? std::vector<std::pair<std::string, std::uint64_t>>{} : store_->applied_from(prefix);
}

} // namespace nexus::server
