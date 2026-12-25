#pragma once

// The recovery a session is owed after a failure, as v1.0.80's Supervisor (src/server/supervisor.h:118-138;
// supervisor.cpp owe, recover, recoveryDue, forgetDue): a driver that died, or a turn that ended in an error of its
// harness's. After a wait the failure shown is cleared and, when the AI was at work, it is told to go on. The wait
// grows with the recoveries already run; after kMaxRecoveries none is owed until the window has passed with the AI well.
// Any turn that opens settles it. In memory only: SessionSnapshot::go_on_owed is the mark the next server reads.
// Model: models/AppOwedWork.tla (rec, work, left, runs, window), bound to this code by tests/owed_work_walk.cpp.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace nexus::app::drivers {

inline constexpr std::uint64_t kRecoveryBackoffMs[] = {5'000, 30'000, 120'000};
inline constexpr std::uint32_t kMaxRecoveries = 3;
inline constexpr std::uint64_t kRecoveryWindowMs = 10 * 60'000;
// From a stop to the end of the stopped turn; then its driver is ended (v1 Timing::stop, supervisor.h:80).
inline constexpr std::uint64_t kStopTurnMs = 10'000;

struct Recovery {
    bool owed = false;
    bool work = false;             // the AI was at work: it is told to go on
    std::uint64_t at_ms = 0;       // when it runs
    std::uint64_t wait_ms = 0;     // the wait it was given
    std::uint32_t run = 0;         // recoveries run in the window
    std::uint64_t forget_ms = 0;   // when the window ends

    bool spent() const { return run >= kMaxRecoveries; }
    void owe(bool was_at_work, std::uint64_t now_ms) {
        if (spent()) return;
        if (!owed) {
            wait_ms = kRecoveryBackoffMs[std::min<std::size_t>(run, std::size(kRecoveryBackoffMs) - 1)];
            at_ms = now_ms + wait_ms;
        }
        owed = true;
        work = work || was_at_work;
    }
    // The clock is the polls': one set back makes nothing wait longer than its own wait.
    void clock_stepped_back(std::uint64_t now_ms) {
        at_ms = std::min(at_ms, now_ms + wait_ms);
        forget_ms = std::min(forget_ms, now_ms + kRecoveryWindowMs);
    }
    void settle() {
        owed = false;
        work = false;
    }
    void ran(std::uint64_t now_ms) {
        if (run == 0) forget_ms = now_ms + kRecoveryWindowMs;
        ++run;
        settle();
    }
};

}  // namespace nexus::app::drivers
