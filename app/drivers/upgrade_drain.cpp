// Swap row 3.10 (t-sp-upgrade-keeps): the drivers' half of an upgrade's drain, as v1.0.80's drain
// (src/server/drain.h:3-10). A draining build waits only for work: an open turn, a background agent its driver
// reports, or a driver starting, ending or restarting (v1 Supervisor::holdsWork, supervisor.h:629-631, and
// Drivers::busy, drivers.cpp:1813-1816). Every other live driver is stopped at once and quietly, as v1 ends a driver
// with no turn open (Supervisor::endQuietly through shutdown, supervisor.cpp:2023-2040): nothing in the transcript,
// no RETURNED owed, not down. Its next prompt starts it again (open_turn_internal starts a driver that is not
// alive), on the same vendor session (the launch's --resume, as v1 supervisor.cpp:2234).
#include "upgrade_drain.h"

namespace nexus::app::drivers {

std::string DriverSessionManager::upgrade_work(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const Runtime& rt = it->second;
    if (rt.snap.open_turn != 0) return "an open turn";
    if (rt.snap.child_count > 0) return "a background agent";
    if (rt.restart_pending) return "a driver restarting";
    if (rt.closing_since_ms) return "a driver ending";
    if (rt.proc != nullptr && rt.codex_boot != Runtime::CodexBoot::Ready) return "a driver starting";
    return {};
}

Status DriverSessionManager::stop_idle_for_upgrade(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (const std::string work = upgrade_work(session_id); !work.empty()) {
        return Status::conflict("session " + session_id + " holds work: " + work);
    }
    // No process of its own: none runs, or it was detached and belongs to the handover (detach_session_for_handover
    // keeps the live mark with the held process).
    if (rt.proc == nullptr) return Status::ok();
    (void)rt.proc->terminate(true);
    rt.proc.reset();
    rt.started_key.clear();
    // The driver's in-memory state goes with it (reset_dead_driver also clears driver_alive and the live mark); the
    // session's queue, its stop, its holds and what it is owed stay as they were.
    reset_dead_driver(rt);
    rt.snap.driver_down = false;
    rt.snap.last_exit_status.reset();
    return persist_session(rt.snap);
}

UpgradeDrain::Answer UpgradeDrain::ask(DriverSessionManager& drivers, std::uint64_t now_ms) {
    Answer a;
    if (deadline_ms_ == 0) deadline_ms_ = now_ms + limit_ms_;
    const auto add = [&a](const std::string& who, const std::string& work) {
        if (!a.waiting.empty()) a.waiting += ", ";
        a.waiting += who + " (" + work + ")";
    };
    for (const auto& id : drivers.session_ids()) {
        const SessionSnapshot* snap = drivers.session(id);
        const std::string who = snap != nullptr ? snap->config.ai_name : id;
        std::string work = drivers.upgrade_work(id);
        if (faults_.waits_on_idle) {
            if (work.empty() && drivers.driver_pid(id) > 0) work = "a live driver";
            if (!work.empty()) add(who, work);
            continue;
        }
        if (!work.empty()) {
            if (faults_.stops_busy) {
                (void)drivers.handle_driver_crash(id, "the upgrade stopped it");
                continue;
            }
            add(who, work);
            continue;
        }
        const Status st = faults_.marks_down
                              ? (drivers.driver_pid(id) > 0 ? drivers.handle_driver_crash(id, "the upgrade stopped it")
                                                            : Status::ok())
                              : drivers.stop_idle_for_upgrade(id);
        if (!st.is_ok()) {
            if (!a.stop_failed.empty()) a.stop_failed += "; ";
            a.stop_failed += who + ": " + st.message();
        }
    }
    if (a.waiting.empty() && a.stop_failed.empty()) {
        a.verdict = Verdict::hand_over;
        return a;
    }
    if (!faults_.no_deadline && now_ms >= deadline_ms_) {
        deadline_ms_ = 0;
        a.verdict = Verdict::withdrawn;
        return a;
    }
    a.verdict = Verdict::wait;
    return a;
}

}  // namespace nexus::app::drivers
