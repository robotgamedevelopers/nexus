// A session whose turn a usage limit or a model's limit ended goes on (v1.0.80 src/server/supervisor.cpp:1355-1425,
// 2332-2367, rotationExhausted :527-554). models/AppLimitMoves.tla is the model.
//
//   - In the commit that closes the refused turn its request goes back to the front of the queue, marked unfinished, and
//     the session waits for a choice: no turn opens. The commit that opens the next turn takes it out. So it is once,
//     whatever a crash comes between, and never lost.
//   - The server chooses (app/engine/limit_moves.cpp): another account of the AI's, or another model. The accounts that
//     refused this request are kept with it, so that it goes round them once.
//   - With nothing to choose the session is left: the request waits first, and goes on once for each thing that may have
//     changed: the person's prompt, an account chosen, the account's reset, a new message of another AI's.
//   - A stop lets the request go, as in v1.
#include "sessions.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace nexus::app::drivers {

using Waits = SessionSnapshot::Limit::Waits;

void DriverSessionManager::put_back_request(Runtime& rt, std::uint64_t turn, std::uint64_t opening_give) const {
    auto& snap = rt.snap;
    auto request = std::exchange(snap.turn_request, std::nullopt);
    if (!request) {
        // The harness's own turn, or a request too large to keep beside its entry. What was typed into the turn and not
        // taken is in the queue already (give_back.h).
        const auto given_back = [&snap](const std::string& text) {
            return std::any_of(snap.queue.begin(), snap.queue.end(), [&](const auto& p) { return p.text == text; });
        };
        for (std::size_t i = snap.transcript.size(); i-- > 0 && !request;) {
            const auto& entry = snap.transcript[i];
            if (entry.turn < turn && entry.turn != 0) break;
            if (entry.turn == turn && entry.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && !entry.peer && !entry.goal_command &&
                !given_back(entry.text))
                request = SessionSnapshot::QueuedPrompt{entry.text};
        }
        if (!request) request = SessionSnapshot::QueuedPrompt::go_on(std::string(kInterruptedPrompt));
    }
    request->shown = true;
    request->unfinished = true;
    request->give = opening_give;
    snap.queue.push_front(std::move(*request));
}

void DriverSessionManager::hold_at_limit(Runtime& rt, bool of_model, std::uint64_t turn, std::uint64_t opening_give) const {
    auto& snap = rt.snap;
    if (turn == 0 && snap.limit.waits != Waits::No) return;     // it waits already
    if (turn != 0) {
        put_back_request(rt, turn, opening_give);
        snap.wake_pending = !snap.held_wake.empty();    // the request is what goes on at the reset
    }
    auto& limit = snap.limit;
    limit.of_model = of_model;
    limit.request = turn != 0;
    if (of_model) {
        limit.waits = limit_chooser_ ? Waits::Model : Waits::Left;
    } else {
        if (std::find(limit.tried.begin(), limit.tried.end(), snap.config.account) == limit.tried.end())
            limit.tried.push_back(snap.config.account);
        limit.waits = limit_chooser_ && !snap.account_pinned ? Waits::Account : Waits::Left;
    }
    if (of_model && turn != 0 && !snap.config.model.empty() && rt.settings.model != snap.config.model) {
        // The turn ran on the model its driver was last told. The person has chosen another since: that choice stands, and
        // the request goes on with it. The default is none: a driver with child agents cannot be told to go back to it.
        limit = {};
        return;
    }
    if (limit.waits != Waits::Left) return;
    limit.tried.clear();
    if (turn == 0) limit = {};     // nothing was refused that could go on
}

// Another model is what a model's limit waits for, also while the server has still to choose one.
void DriverSessionManager::model_chosen(SessionSnapshot& snap) {
    if (snap.limit.of_model && snap.limit.waits != Waits::No) snap.limit = {};
}

bool DriverSessionManager::release_limit(SessionSnapshot& snap) {
    if (snap.limit.waits != Waits::Left) return false;
    snap.limit = {};
    return true;
}

// Whether a usage limit that only words named, with no window beside it, is Fable's alone by what was read of the account:
// Fable's week used up, the account's week not, its five hours not (v1 supervisor.cpp:147-157). A driver told another model
// by name hit no Fable limit. A reading older than the shortest window may be from before a reset, and says nothing.
bool DriverSessionManager::only_fable_is_out(const Runtime& rt) const {
    if (rt.snap.config.harness != Harness::Claude) return false;
    std::string model = rt.settings.model;
    for (char& c : model) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (!model.empty() && model.find("fable") == std::string::npos) return false;
    const auto usage = usage_book_.account(rt.snap.config.account);
    if (!usage) return false;
    bool fable = false, week = false, hours = false;
    for (const UsageWindow& w : usage->windows) {
        if (w.observed_ms + 300ULL * 60 * 1000 <= last_now_ms_) continue;
        const bool used_up = w.used_percent >= 100;
        if (w.minutes == 10080 && w.model == "Fable") fable = used_up;
        if (w.minutes == 10080 && w.model.empty()) week = !used_up;
        if (w.minutes == 300 && w.model.empty()) hours = used_up;
    }
    return fable && week && !hours;
}

void DriverSessionManager::note_refused(const Runtime& rt, const proto::Error& limit, std::uint64_t now_ms) {
    const std::string& account = rt.snap.config.account;
    const std::uint64_t now = now_ms != 0 ? now_ms : last_now_ms_;
    if (limit.resets_at && *limit.resets_at > now / 1000) refused_ms_.erase(account);   // the credits book has it until then
    else refused_ms_[account] = now;
}

bool DriverSessionManager::refused_lately(const std::string& account, std::uint64_t now_ms, std::uint64_t for_ms) const {
    const auto at = refused_ms_.find(account);
    return at != refused_ms_.end() && now_ms < at->second + for_ms;
}

std::vector<std::string> DriverSessionManager::limits_to_choose() const {
    std::vector<std::string> out;
    for (const auto& [id, rt] : sessions_) {
        if (rt.snap.limit.chooses() && rt.snap.open_turn == 0 && !rt.snap.next_account && !rt.snap.closed) out.push_back(id);
    }
    return out;
}

Status DriverSessionManager::switch_model_after_limit(const std::string& session_id, const std::string& model,
                                                      const std::string& notice, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& snap = rt.snap;
    if (snap.limit.waits != Waits::Model) return Status::refused("no model's limit waits");
    if (snap.limit.model_switched) return Status::refused("the model was switched for this request already");
    const auto limit = snap.limit;
    const auto was = snap.config.model;
    const auto entries = snap.transcript.size();
    const auto code = snap.last_error_code, message = snap.last_error_message;
    const bool errored = snap.last_turn_errored;
    snap.config.model = model;
    snap.limit.waits = Waits::No;
    snap.limit.model_switched = true;
    snap.last_turn_errored = false;
    snap.last_error_code.clear();
    snap.last_error_message.clear();
    if (!notice.empty()) {
        // v1's mark (src/sync/hub.cpp switchModelAfterLimit): there is no email, and the window draws the switch by it.
        constexpr std::string_view kSwitchedTo = "Switched to ";
        const bool switched = notice.compare(0, kSwitchedTo.size(), kSwitchedTo) == 0;
        append_items_internal(rt, {account_switch_item(rt, notice, switched ? kSwitchedTo.size() : 0)});
    }
    if (Status ps = persist_session(snap); !ps.is_ok()) {
        snap.config.model = was;
        snap.limit = limit;
        snap.last_turn_errored = errored;
        snap.last_error_code = code;
        snap.last_error_message = message;
        snap.transcript.resize(entries);
        return ps;
    }
    if (rt.adapter) rt.adapter->set_parent_model_effort(snap.config.model, snap.config.effort);
    start_what_waits(rt);
    return drain_queue_internal(rt, now_ms);
}

Status DriverSessionManager::leave_at_limit(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    auto& snap = it->second.snap;
    if (!snap.limit.chooses()) return Status::ok();
    const auto was = snap.limit;
    // The next limit may try every account again: one that is out by then is the credits book's to say (v1
    // clearContinuation, supervisor.cpp:513-518).
    snap.limit = {};
    if (was.request) {
        snap.limit.of_model = was.of_model;
        snap.limit.request = true;
        snap.limit.waits = Waits::Left;
    }
    const Status ps = persist_session(snap);
    if (!ps.is_ok()) snap.limit = was;
    return ps;
}

// An account the person named is never left by nexus: a choice of another that waits ends with it, and one that is let
// loose has the server choose for what waits there. A model's limit is no matter of the account.
void DriverSessionManager::pin(SessionSnapshot& snap, bool pinned) const {
    if (snap.account_pinned == pinned) return;
    snap.account_pinned = pinned;
    auto& limit = snap.limit;
    if (pinned && limit.waits == Waits::Account) {
        limit.waits = Waits::Left;
        limit.tried.clear();
    } else if (!pinned && limit_chooser_ && limit.waits == Waits::Left && !limit.of_model) {
        limit.waits = Waits::Account;
        limit.tried = {snap.config.account};
    }
}

Status DriverSessionManager::pin_account(const std::string& session_id, bool pinned) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    auto& snap = it->second.snap;
    if (snap.account_pinned == pinned) return Status::ok();
    const auto limit = snap.limit;
    pin(snap, pinned);
    const Status ps = persist_session(snap);
    if (!ps.is_ok()) {
        snap.account_pinned = !pinned;
        snap.limit = limit;
    }
    return ps;
}

}  // namespace nexus::app::drivers
