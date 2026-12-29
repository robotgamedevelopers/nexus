// How a server that stops ends one driver (v1.0.80 src/server/supervisor.h Timing, Supervisor::shutdown): its input is
// closed, which is how a harness is told that its conversation is over; 2 s later it is sent SIGTERM; 2 s after that it is
// killed. Time is an argument, in milliseconds of a clock that never goes back.
//
// Model: app/drivers/models/AppDriverEnding.tla, walked by app/drivers/tests/driver_ending_walk.cpp.
#pragma once

#include <cstdint>

namespace nexus::app::drivers {

class DriverEnding {
public:
    static constexpr std::uint64_t kEndGraceMs = 2000;    // from closing its input to SIGTERM
    static constexpr std::uint64_t kTermGraceMs = 2000;   // from SIGTERM to SIGKILL
    enum class Act : std::uint8_t { wait, terminate, kill, done };

    explicit DriverEnding(std::uint64_t input_closed_ms) : since_(input_closed_ms) {}

    // What to do now. `done` once it has exited, or was killed.
    Act step(std::uint64_t now_ms, bool exited) noexcept {
        if (exited || phase_ == Phase::killed) return Act::done;
        if (phase_ == Phase::closed && now_ms - since_ >= kEndGraceMs) {
            phase_ = Phase::termed;
            since_ = now_ms;
            return Act::terminate;
        }
        if (phase_ == Phase::termed && now_ms - since_ >= kTermGraceMs) {
            phase_ = Phase::killed;
            return Act::kill;
        }
        return Act::wait;
    }

private:
    enum class Phase : std::uint8_t { closed, termed, killed };
    Phase phase_ = Phase::closed;
    std::uint64_t since_;
};

}  // namespace nexus::app::drivers
