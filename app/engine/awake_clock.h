// A steady clock that stands still while the machine sleeps, for a deadline another process has to meet: a laptop closed
// with a frame or a heartbeat on its way is not a child that hung. std::chrono::steady_clock goes on through a sleep on
// macOS (libc++ reads CLOCK_MONOTONIC_RAW); Linux's CLOCK_MONOTONIC does not count one.
#pragma once

#include <chrono>
#if defined(__APPLE__)
#include <time.h>
#endif

namespace nexus::app::engine {

struct AwakeClock {
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<AwakeClock>;
    static constexpr bool is_steady = true;

    static time_point now() noexcept {
#if defined(__APPLE__)
        return time_point(duration(static_cast<rep>(::clock_gettime_nsec_np(CLOCK_UPTIME_RAW))));
#else
        return time_point(std::chrono::duration_cast<duration>(std::chrono::steady_clock::now().time_since_epoch()));
#endif
    }
    static double seconds() noexcept { return std::chrono::duration<double>(now().time_since_epoch()).count(); }
};

}  // namespace nexus::app::engine
