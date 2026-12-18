// A turn that has stopped answering (rough edge re-f0f12c10, 2026-12-18: Aurora's turn wedged at 05:01Z, and messages
// piled up unconsumed for more than two hours while nexus showed her working). A session's turn is stalled when it has
// been open for `quietMs` with no output of any kind from its driver (no text, no tool call, no child agent coming or
// going, no turn end) while `messages` or more messages were delivered into it since its last output and none was
// answered. Nothing is ended for it: nexus_bus_status who shows it stalled, and the admin AI is told (friend-status
// kind "stalled"), which may restart it (nexus_bus_status restart). models/Supervisor.tla StallTruthful, stall.
//
// The prompt that opened the turn is not counted: only what came into the turn after it (written into it, or waiting
// behind it). The limits are server_limits turn_stall_ms and turn_stall_messages (docs/policy.md).
//
// Pure: no clock (time is an argument), no files, no processes.
#pragma once

#include <cstdint>
#include <optional>

namespace nexus::server {

struct StallLimits {
    std::uint64_t quietMs = 20 * 60'000;   // server_limits turn_stall_ms
    std::uint32_t messages = 2;            // server_limits turn_stall_messages
};

class TurnStall {
public:
    using Millis = std::uint64_t;

    // The session's open turn as the supervisor holds it now (0: none). A turn that is not the one watched starts the
    // watch again from `now`, with nothing delivered into it.
    void turn(std::uint64_t open, Millis now) {
        if (open == open_) return;
        open_ = open;
        quietSince_ = now;
        unconsumed_ = 0;
    }
    // The driver said something of its own: text, a tool call (nexus's own tools included), a child agent's change,
    // the turn's end. What came before it was taken in.
    void output(Millis now) {
        quietSince_ = now;
        unconsumed_ = 0;
    }
    // A message was delivered into turn `open` (written into it, or waiting behind it): one more not yet answered.
    void delivered(std::uint64_t open, Millis now) {
        if (open == 0) return;
        turn(open, now);
        ++unconsumed_;
    }

    struct Seen {
        Millis quietSince = 0;           // its last output, or its opening when it has said nothing
        std::uint32_t unconsumed = 0;    // messages delivered into it since
        bool operator==(const Seen&) const = default;
    };
    // Stalled at `now`: a turn open, quiet for at least `quietMs`, with at least `messages` delivered since.
    std::optional<Seen> stalled(Millis now, const StallLimits& limits) const {
        if (open_ == 0 || now < quietSince_ || now - quietSince_ < limits.quietMs || unconsumed_ < limits.messages ||
            unconsumed_ == 0)
            return std::nullopt;
        return Seen{quietSince_, unconsumed_};
    }

    std::uint64_t open() const { return open_; }
    Millis quietSince() const { return quietSince_; }
    std::uint32_t unconsumed() const { return unconsumed_; }

private:
    std::uint64_t open_ = 0;
    Millis quietSince_ = 0;
    std::uint32_t unconsumed_ = 0;
};

}  // namespace nexus::server
