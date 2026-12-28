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
// server allows about 6.1 s for driver grace periods and the last background job sweep, plus polling and I/O
// (app/drivers/restart.cpp and app/drivers/ended_work.h).
inline constexpr std::int64_t kServerEndMs = 10000;
// A committed login renewal can still be exchanging the old grant or saving its replacement. Its worker
// runs alongside the drivers. Leave two seconds to finish closing after the last write. Both budgets start
// when the parent asks, even if it sees the notice later. A missing or invalid notice changes nothing.
inline constexpr std::uint64_t kLoginSaveMaxMs = 50000;
constexpr std::int64_t server_end_ms(std::uint64_t saving_ms) noexcept {
    if (saving_ms > kLoginSaveMaxMs) return kServerEndMs;
    const auto end = static_cast<std::int64_t>(saving_ms) + 2000;
    return end > kServerEndMs ? end : kServerEndMs;
}
// The launcher's wait for core. It is longer by what core is likely to be in the middle of when its lifeline closes, one side's
// slow start (5 s), and by its held processes' end; both sides nearly timing out in the same start would take more.
inline constexpr std::int64_t kCoreEndMs = 62000;
// The service manager's wait for the launcher, written in the service file (service_text): launchd's own is the system's
// to choose, and systemd, left to itself, sends every process of the service SIGTERM at once.
inline constexpr int kServiceEndSeconds = 72;
static_assert(kCoreEndMs >= server_end_ms(kLoginSaveMaxMs) + 5000 && kServiceEndSeconds * 1000 >= kCoreEndMs + 5000,
              "each waits longer than the one it waits for");

class OrderedStop {
public:
    // Both sides were asked at `now`.
    explicit OrderedStop(std::int64_t now) : asked_(now) {}

    // Which sides are to be killed now: each once, when it has not ended in its time.
    struct Kill { bool server = false, window = false; };
    Kill due(std::int64_t now, bool server_ended, bool window_ended, std::uint64_t saving_ms = 0) noexcept {
        Kill out;
        out.server = !server_ended && !server_killed_ && now - asked_ >= server_end_ms(saving_ms);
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
