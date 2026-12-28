// Swap row 3.10 (t-sp-upgrade-keeps): the drivers' half of an upgrade's drain, as v1.0.80's drain
// (src/server/drain.h:3-10). A draining build waits only for work: an open turn, a background agent its driver
// reports, or a driver starting, ending or restarting (v1 Supervisor::holdsWork, supervisor.h:629-631, and
// Drivers::busy, drivers.cpp:1813-1816). A drain only sets a deadline (v1 server.cpp:1591-1598): every driver runs on
// until the quiet point, when every one is stopped quietly, as v1 ends a driver with no turn open
// (Supervisor::endQuietly through shutdown, supervisor.cpp:2023-2040): nothing in the transcript, no RETURNED owed,
// not down. Its next prompt starts it again (open_turn_internal starts a driver that is not alive), on the same
// vendor session (the launch's --resume, as v1 supervisor.cpp:2234).
#include "upgrade_drain.h"

#include <vector>

namespace nexus::app::drivers {

std::string DriverSessionManager::upgrade_work(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const Runtime& rt = it->second;
    if (rt.snap.open_turn != 0) return "an open turn";
    if (rt.snap.child_count > 0) return "a background agent";
    if (rt.restart) return "a driver restarting";
    if (rt.closing_since_ms) return kUpgradeWorkEnding;
    if (rt.proc != nullptr && rt.adapter && rt.adapter->harness_busy(last_now_ms_))
        return "finished background work being handed over";
    if (rt.proc != nullptr && rt.codex_boot != Runtime::CodexBoot::Ready) return "a driver starting";
    return {};
}

Status DriverSessionManager::stop_idle_for_upgrade(const std::string& session_id, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (const std::string work = upgrade_work(session_id); !work.empty()) {
        return Status::conflict("session " + session_id + " holds work: " + work);
    }
    // No process of its own: none runs, or it was detached and belongs to the handover (detach_session_for_handover
    // keeps the live mark with the held process).
    if (rt.proc == nullptr) return Status::ok();
    // The record first, as the next build should find it. A failed write stops nothing: the driver runs on and the
    // next ask tries again (a stop torn down before its write would leave a live mark for the next build to read as
    // a crash, and nothing to retry).
    SessionSnapshot next = rt.snap;
    next.driver_alive = false;
    next.durable_live = false;
    next.driver_down = false;
    next.last_exit_status.reset();
    if (Status ps = persist_session(next); !ps.is_ok()) return ps;
    // Then gently, as v1's endQuietly (supervisor.cpp:2138-2145): the input closed, and the exit path (poll_session)
    // reaps it when it exits or ends it after kUpgradeEndGraceMs. Until then upgrade_work says kUpgradeWorkEnding.
    (void)rt.proc->close_stdin();
    rt.closing_since_ms = now_ms;
    rt.closing_polls = 0;
    rt.upgrade_ending = true;
    rt.snap.driver_down = false;
    return Status::ok();
}

bool DriverSessionManager::poll_upgrade_cleanup(std::uint64_t now_ms) {
    if (now_ms > 0) last_now_ms_ = now_ms;
    poll_reaps(last_now_ms_);
    sweep_jobs(last_now_ms_);
    return !reaping_.empty() || !job_sweeps_.empty();
}

UpgradeDrain::Answer UpgradeDrain::ask(DriverSessionManager& drivers, std::uint64_t now_ms) {
    Answer a;
    // A drain past its deadline that nobody has asked about for a whole drain is over (v1 withdraws it at its deadline
    // whether asked or not): this ask starts a new one.
    if (deadline_ms_ != 0 && now_ms >= deadline_ms_ && now_ms - last_ask_ms_ >= limit_ms_) deadline_ms_ = 0;
    if (deadline_ms_ == 0) deadline_ms_ = now_ms + limit_ms_;
    last_ask_ms_ = now_ms;
    std::vector<std::string> idle;
    bool work = false;
    bool ending = false;
    for (const auto& id : drivers.session_ids()) {
        std::string w = drivers.upgrade_work(id);
        if (faults_.waits_on_idle && w.empty() && drivers.driver_pid(id) > 0) w = "a live driver";
        if (w == DriverSessionManager::kUpgradeWorkEnding) {
            ending = true;
            continue;
        }
        if (w.empty()) {
            if (drivers.driver_pid(id) > 0) idle.push_back(id);
            continue;
        }
        if (faults_.stops_busy && !faults_.waits_on_idle) {
            (void)drivers.handle_driver_crash(id, "the upgrade stopped it");
            continue;
        }
        work = true;
    }
    const auto close_idle = [&] {
        for (const auto& id : idle) {
            const Status st = faults_.marks_down ? drivers.handle_driver_crash(id, "the upgrade stopped it")
                                                 : drivers.stop_idle_for_upgrade(id, now_ms);
            if (st.is_ok()) {
                if (!faults_.marks_down) ending = true;
            } else {
                a.stop_failed = true;
            }
        }
    };
    if (work) {
        // Before the quiet point nothing is stopped (v1 server.cpp:1591-1598: a drain only sets a deadline).
        if (faults_.stops_early) close_idle();
        a.work = true;
        if (!faults_.no_deadline && now_ms >= deadline_ms_) {
            deadline_ms_ = 0;
            a.verdict = Verdict::withdrawn;
            return a;
        }
        a.verdict = Verdict::wait;
        return a;
    }
    // At the quiet point every idle driver is ended. Finish reaping and job sweeps before handing over so the
    // terminal close can reply within core's deadline. A retry advances cleanup even with no session to poll.
    close_idle();
    if (ending || a.stop_failed || drivers.poll_upgrade_cleanup(now_ms)) {
        a.verdict = Verdict::wait;
        return a;
    }
    deadline_ms_ = 0;
    a.verdict = Verdict::hand_over;
    return a;
}

}  // namespace nexus::app::drivers
