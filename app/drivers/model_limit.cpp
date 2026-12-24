#include "model_limit.h"

#include "sessions.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

void note_model_limit(SessionSnapshot& snap) {
    if (snap.config.account.empty()) return;    // v1 holds nothing for a session with no account
    auto& limit = snap.model_limit;
    limit.waiting = true;
    limit.request = snap.next_turn;
    limit.account = snap.config.account;
    auto& spent = limit.spent_accounts;
    if (std::find(spent.begin(), spent.end(), limit.account) == spent.end()) spent.push_back(limit.account);
}

bool awaits_choice(const SessionSnapshot& snap) {
    return snap.model_limit.waiting && snap.model_limit.account == snap.config.account;
}

bool DriverSessionManager::take_model_choice(Runtime& rt) {
    if (!awaits_choice(rt.snap)) return false;
    auto& limit = rt.snap.model_limit;
    limit.waiting = false;
    // This account may be offered again: it is another model's limit that would come next (v1 hub.cpp:3154).
    auto& spent = limit.spent_accounts;
    spent.erase(std::remove(spent.begin(), spent.end(), limit.account), spent.end());
    // The person's act, as their prompt: a driver a restart left down starts again.
    if (!rt.snap.sign_in_held && !rt.snap.credits.out()) rt.snap.driver_down = false;
    return true;
}

Status DriverSessionManager::go_on_after_choice(const std::string& session_id, Runtime& rt) {
    if (Status ds = drain_queue_internal(rt, last_now_ms_); !ds.is_ok()) return ds;
    if (rt.snap.open_turn == 0 && rt.snap.wake_pending && !rt.snap.driver_down && !rt.snap.sign_in_held &&
        !rt.snap.stopped_by_person) {
        return send_automated_wake(session_id, "Automated wake: another model was chosen; resuming held work.", last_now_ms_);
    }
    return Status::ok();
}

} // namespace nexus::app::drivers
