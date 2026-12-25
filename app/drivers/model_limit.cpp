#include "model_limit.h"

#include "sessions.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {

void note_spent(SessionSnapshot& snap) {
    auto& limit = snap.model_limit;
    limit.request = snap.next_turn;
    limit.account = snap.config.account;
    auto& spent = limit.spent_accounts;
    if (std::find(spent.begin(), spent.end(), limit.account) == spent.end()) spent.push_back(limit.account);
}

} // namespace

void note_model_limit(SessionSnapshot& snap) {
    if (snap.config.account.empty()) return;    // v1 holds nothing for a session with no account
    auto& limit = snap.model_limit;
    limit.waiting = true;
    limit.moving = false;
    limit.cut = true;
    note_spent(snap);
}

void note_account_limit(SessionSnapshot& snap, bool cut) {
    if (snap.config.account.empty()) return;
    snap.model_limit.moving = true;
    snap.model_limit.cut = snap.model_limit.cut || cut;
    note_spent(snap);
}

bool limit_holds(const SessionSnapshot& snap) {
    return awaits_choice(snap) || (snap.model_limit.moving && snap.model_limit.account == snap.config.account);
}

bool awaits_choice(const SessionSnapshot& snap) {
    return snap.model_limit.waiting && snap.model_limit.account == snap.config.account;
}

bool DriverSessionManager::take_model_choice(Runtime& rt) {
    if (!awaits_choice(rt.snap)) return false;
    auto& limit = rt.snap.model_limit;
    limit.waiting = false;
    owe_cut_work(rt, /*fresh=*/false);
    // This account may be offered again: it is another model's limit that would come next (v1 hub.cpp:3154).
    auto& spent = limit.spent_accounts;
    spent.erase(std::remove(spent.begin(), spent.end(), limit.account), spent.end());
    // The person's act, as their prompt: a driver a restart left down starts again.
    if (!rt.snap.sign_in_held && !rt.snap.credits.out()) rt.snap.driver_down = false;
    return true;
}

void DriverSessionManager::owe_cut_work(Runtime& rt, bool fresh) {
    auto& limit = rt.snap.model_limit;
    if (!std::exchange(limit.cut, false) || limit.request == 0) return;
    const auto request = std::find_if(rt.snap.transcript.rbegin(), rt.snap.transcript.rend(), [&](const auto& item) {
        return item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && item.turn == limit.request - 1;
    });
    auto& queue = rt.snap.queue;
    const bool known = request != rt.snap.transcript.rend();
    // The harness never took it in, and it was given back (give_back.h): it goes as it waits.
    if (known && !queue.empty() && queue.front().text == request->text) return;
    if (fresh && known) {
        queue.push_front(SessionSnapshot::QueuedPrompt{request->text, request->peer, false, /*shown=*/true});
    } else {
        queue.push_front(SessionSnapshot::QueuedPrompt{std::string(kSignInGoOn), false, /*is_wake=*/true});
    }
}

std::vector<std::string> DriverSessionManager::limits_reached() const {
    std::vector<std::string> out;
    for (const auto& [id, rt] : sessions_) {
        if (limit_holds(rt.snap) && !(rt.limit_left && awaits_choice(rt.snap)) && rt.snap.open_turn == 0 && session_is_live(id)) {
            out.push_back(id);
        }
    }
    return out;
}

Status DriverSessionManager::limit_left(const std::string& session_id, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (awaits_choice(rt.snap)) {
        rt.limit_left = true;  // the person's to choose
        return Status::ok();
    }
    if (!rt.snap.model_limit.moving) return Status::ok();
    rt.snap.model_limit.moving = false;
    rt.snap.model_limit.cut = false;  // the limit's own word to go on at the reset stands for it
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    return drain_queue_internal(rt, now_ms);
}

Status DriverSessionManager::switch_model_after_limit(const std::string& session_id, const std::string& model,
                                                      const std::string& notice, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms > 0) last_now_ms_ = now_ms;
    if (!awaits_choice(it->second.snap)) return Status::refused("no model's limit waits");
    if (!notice.empty()) {
        if (Status ns = append_mid_turn_notice(session_id, notice); !ns.is_ok()) return ns;
    }
    return set_model_or_effort(session_id, /*model=*/true, model);
}

void DriverSessionManager::go_on_after_choice(const std::string& session_id, Runtime& rt) {
    // The choice is made and stored; what it lets go stays held, in the store, when it cannot go now.
    Status gone = drain_queue_internal(rt, last_now_ms_);
    if (gone.is_ok() && rt.snap.open_turn == 0 && rt.snap.wake_pending && !rt.snap.driver_down && !rt.snap.sign_in_held &&
        !rt.snap.stopped_by_person) {
        gone = send_automated_wake(session_id, "Automated wake: another model was chosen; resuming held work.", last_now_ms_);
    }
    if (!gone.is_ok()) log_line("nexus drivers[" + session_id + "]: what waited for the model's choice waits on: " + gone.message());
}

} // namespace nexus::app::drivers
