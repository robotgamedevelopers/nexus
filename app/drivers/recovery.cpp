// A session that breaks while the server runs carries on by itself (recovery.h; v1.0.80 src/server/supervisor.cpp owe
// 2655-2670, recover 2677-2712, recoveryDue 813-820, and the stop's deadline, tick 2004-2019). What it leaves queued is
// started by start_owed_work (restart.cpp), as what a server's restart left is.
#include "recovery.h"

#include "sessions.h"

#include <algorithm>
#include <string>
#include <tuple>
#include <utility>

namespace nexus::app::drivers {

namespace {
constexpr std::string_view kErrorTold = "nexus: Your last turn ended in an error its driver reported: ";
}  // namespace

bool DriverSessionManager::mark_go_on(Runtime& rt, bool work) const {
    if (faults_.recover_forever && rt.recovery.spent()) rt.recovery.run = kMaxRecoveries - 1;
    if (faults_.no_recovery || rt.recovery.spent()) return false;
    if (work) rt.snap.go_on_owed = true;
    return true;
}

void DriverSessionManager::owe_recovery(Runtime& rt, bool work, std::uint64_t now_ms) const {
    if (faults_.no_recovery) return;
    rt.recovery.owe(work, now_ms);
    if (faults_.recover_at_once && rt.recovery.owed) rt.recovery.at_ms = now_ms;
}

Status DriverSessionManager::drain_or_down(Runtime& rt, std::uint64_t now_ms) {
    const Status ds = drain_queue_internal(rt, now_ms);
    if (ds.is_ok() || rt.proc || store_.failed()) return ds;
    rt.snap.driver_down = true;  // no driver: down, not at work
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    return ds;
}

void DriverSessionManager::start_what_waits(Runtime& rt) const {
    rt.work_owed = !rt.snap.queue.empty() && !faults_.owed_never_starts;
    rt.polled_since_open = true;
}

bool DriverSessionManager::recovery_can_run(const Runtime& rt, std::uint64_t now_ms) const {
    const SessionSnapshot& s = rt.snap;
    // v1 recoveryDue: no driver or an idle one, and nothing that keeps drivers from starting. It is a turn the person
    // did not type, so it waits for the credits, and never goes to an AI they stopped or have just restarted. Out
    // with no reset ahead, the queue waits for a new prompt: no recovery runs, unless the new prompt's pass lifts it
    // (no_reset_pass, as start_owed_work reads it).
    return s.open_turn == 0 && s.limit.waits == SessionSnapshot::Limit::Waits::No && !rt.closing_since_ms && rt.codex_boot == Runtime::CodexBoot::Ready &&
           !rt.codex_boot_reaping && !rt.restart && !rt.start_owed && !waits_to_start(rt) && !rt.start_refused && !s.starts_held && !held_for_sign_in(rt) &&
           !turn_waits_for_network(rt) && !login_changes(rt) &&  // sign_in.cpp goes on from those
           !s.await_person && !s.stopped_by_person && !old_driver_ending(s.config.session_id) && !account_driver_ends(rt) &&
           (!s.credits.out_without_reset() || rt.no_reset_pass) &&
           s.credits.can_auto_send(now_ms, s.config.harness, s.config.account_has_fallback);
}

Status DriverSessionManager::run_recovery(Runtime& rt, std::uint64_t now_ms, bool& poll_over) {
    poll_over = false;
    rt.recovery.clock_stepped_back(now_ms);
    if (!rt.recovery.owed) {
        // v1 forgetDue: the window has passed with the AI well.
        if (rt.recovery.run != 0 && now_ms >= rt.recovery.forget_ms && !rt.snap.driver_down && !rt.snap.last_turn_errored)
            rt.recovery.run = 0;
        return Status::ok();
    }
    if (now_ms < rt.recovery.at_ms) return Status::ok();
    if (!recovery_can_run(rt, now_ms)) return Status::ok();
    if (!session_is_live(rt.snap.config.session_id)) {
        rt.recovery.settle();  // a tab closed meanwhile is owed nothing
        rt.snap.go_on_owed = false;
        return persist_session(rt.snap);
    }
    if (ai_stopped_ && ai_stopped_(rt.snap.config.ai_name)) return Status::ok();

    SessionSnapshot& s = rt.snap;
    const bool work = rt.recovery.work;
    // A driver that keeps its harness at work after the failed turn is kept, and told to go on: ending it would end
    // every sub-agent and background program the AI started (v1 supervisor.cpp:2670-2676). An idle one is ended, gently,
    // and a fresh one resumes the harness's session.
    const bool at_work = rt.proc && (s.child_count != 0 || rt.adapter->harness_busy(now_ms));
    const bool fresh = work && rt.proc && !at_work;
    const bool told = !s.queue.empty() && (s.queue.front().is_wake || s.queue.front().unfinished);

    const auto before = std::make_tuple(s.driver_down, s.last_turn_errored, s.last_error_code, s.last_error_message,
                                        s.last_exit_status, s.go_on_owed, s.durable_live, s.return_owed,
                                        s.return_sent_count, s.last_return_notice);
    // Why it is told to go on (v1 recoveredWhy, supervisor.cpp:2714-2729), made afresh at each recovery: one of its own
    // still owed is replaced. What a driver that died or a restart owes is kept.
    if (work && (s.return_owed == 0 || s.last_return_notice.rfind(kErrorTold, 0) == 0)) {
        std::string said = s.last_error_message.empty() ? std::string("no cause given") : s.last_error_message;
        while (!said.empty() && said.back() == '.') said.pop_back();
        s.last_return_notice =
            std::string(kErrorTold) + said + ". " +
            (at_work ? "Your harness is still up, and the sub-agents and background work it runs went on: nexus ended "
                       "none of them."
                     : "nexus started your driver again (your harness resumes its saved conversation) and restarted none "
                       "of your background work.");
        s.return_owed = 1;
        s.return_sent_count = 0;
    }
    s.driver_down = false;
    s.last_turn_errored = false;
    s.last_error_code.clear();
    s.last_error_message.clear();
    s.last_exit_status.reset();
    s.go_on_owed = false;
    if (fresh) s.durable_live = false;  // a server that ends meanwhile finds no driver it did not see end
    const bool tell = work && !told;
    if (tell) s.queue.push_front(SessionSnapshot::QueuedPrompt::go_on(std::string(kInterruptedPrompt)));
    if (Status ps = persist_session(s); !ps.is_ok()) {
        if (tell) s.queue.pop_front();
        std::tie(s.driver_down, s.last_turn_errored, s.last_error_code, s.last_error_message, s.last_exit_status,
                 s.go_on_owed, s.durable_live, s.return_owed, s.return_sent_count, s.last_return_notice) = before;
        return ps;
    }
    rt.recovery.ran(now_ms);
    if (!rt.proc) {
        start_what_waits(rt);
    } else if (fresh) {
        // As an upgrade ends an idle driver: the exit path reaps it when it goes, or ends it after the grace.
        (void)rt.proc->close_stdin();
        rt.closing_since_ms = now_ms;
        rt.closing_polls = 0;
        rt.upgrade_ending = true;
        poll_over = true;
    }
    return Status::ok();
}

void DriverSessionManager::arm_stop_deadline(Runtime& rt) const {
    if (rt.snap.open_turn == 0 && !rt.snap.stopped_children) return;
    if (rt.stop_deadline_next_turn == rt.snap.next_turn) return;  // repeated stop, including after Done
    rt.stop_deadline_next_turn = rt.snap.next_turn;
    rt.stop_deadline_ms = last_now_ms_ == 0 ? 0 : last_now_ms_ + kStopTurnMs;
}

bool DriverSessionManager::end_hung_stop(Runtime& rt, std::uint64_t now_ms, Status& status) {
    status = Status::ok();
    if (faults_.hung_stop || now_ms == 0 || rt.stop_deadline_next_turn != rt.snap.next_turn || !rt.proc ||
        rt.closing_since_ms) {
        return false;
    }
    const bool children_only = rt.snap.open_turn == 0;
    if (children_only && !rt.snap.stopped_children) return false;
    // The clock may be unknown at stop or have stepped back since then.
    if (rt.stop_deadline_ms == 0 || rt.stop_deadline_ms > now_ms + kStopTurnMs)
        rt.stop_deadline_ms = now_ms + kStopTurnMs;
    if (now_ms < rt.stop_deadline_ms) return false;
    const char* what = children_only ? "stop its background work" : "end the stopped turn";
    end_driver_by_person(rt, now_ms, rt.snap.config.ai_name + "'s driver did not " + what + " within " +
                                         std::to_string(kStopTurnMs / 1000) + " seconds, so it was ended.");
    start_what_waits(rt);
    status = persist_session(rt.snap);
    return true;
}

}  // namespace nexus::app::drivers
