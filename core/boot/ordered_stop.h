// An ordinary stop: core closes its connection to each side of the application, which is how a side is asked to end (it
// saves, ends what it started, closes its store and exits), waits, and only then kills. The launcher closes core's
// lifeline the same way and waits longer than core does, so core is never killed while it still waits for the engine.
// Core kills at once only what is not an ordinary stop: a side that hung, or a build that is rolled back.
//
// Time is an argument, in milliseconds of a clock that never goes back.
// Model: core/models/CoreStop.tla, walked by core/tests/ordered_stop_walk.cpp.
#pragma once

#include <cstdint>

namespace nexus::core::boot {

// The window only saves what was typed.
inline constexpr std::int64_t kWindowEndMs = 2000;
// v1.0.80 src/server/install.h kSupervisorEndMs: what an outside supervisor gives the server from SIGTERM to SIGKILL. The
// server's own part of it is its drivers' end, at most 4 s (app/drivers/driver_ending.h).
inline constexpr std::int64_t kServerEndMs = 10000;
// The launcher's wait for core. launchd kills a job 20 s after it asked (ExitTimeOut), systemd after 90 s.
inline constexpr std::int64_t kCoreEndMs = 14000;
static_assert(kCoreEndMs >= kServerEndMs + 2000 && kCoreEndMs < 20000, "each waits longer than the one it waits for");

class OrderedStop {
public:
    // Both sides were asked at `now`.
    explicit OrderedStop(std::int64_t now) : asked_(now) {}

    // Which sides are to be killed now: each once, when it has not ended in its time.
    struct Kill { bool server = false, window = false; };
    Kill due(std::int64_t now, bool server_ended, bool window_ended) noexcept {
        Kill out;
        out.server = !server_ended && !server_killed_ && now - asked_ >= kServerEndMs;
        out.window = !window_ended && !window_killed_ && now - asked_ >= kWindowEndMs;
        server_killed_ |= out.server;
        window_killed_ |= out.window;
        return out;
    }

private:
    std::int64_t asked_;
    bool server_killed_ = false, window_killed_ = false;
};

}  // namespace nexus::core::boot
