// Raw pre-poll facts for the driver trace walks. The trace models decide what a poll does with them.
#pragma once

#include "peer_start.h"
#include "sessions.h"

namespace nexus::app::drivers {

struct DriverRecoveryWalkProbe {
    struct Facts {
        std::int64_t pid;
        Recovery recovery;
        bool work_owed;
        bool polled;
        bool down;
        bool held;
        bool starts_held;
        bool reaping;
        bool closing;
        bool failed_start_limit;
    };

    static bool recovery_closing(const DriverSessionManager& mgr, const std::string& session) {
        const auto& rt = mgr.sessions_.at(session);
        return rt.upgrade_ending && rt.closing_since_ms.has_value();
    }

    static Facts read(const DriverSessionManager& mgr, const std::string& session) {
        const auto& rt = mgr.sessions_.at(session);
        const auto& snap = rt.snap;
        const bool held = snap.stopped_by_person || snap.starts_held || snap.await_person || snap.sign_in_held ||
                          rt.login_wait || rt.definition == DriverSessionManager::DefinitionWait::Wanted ||
                          rt.definition == DriverSessionManager::DefinitionWait::Loading || rt.start_refused;
        return {
            rt.proc ? rt.proc->pid() : -1,
            rt.recovery,
            rt.work_owed,
            rt.polled_since_open,
            snap.driver_down,
            held,
            snap.starts_held,
            rt.codex_boot_reaping,
            rt.closing_since_ms.has_value(),
            !rt.finished_since_start && snap.failed_starts + 1 >= kMaxFailedStarts,
        };
    }
};

}  // namespace nexus::app::drivers
