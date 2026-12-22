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
// A turn is stalled too when its harness no longer takes in what is written into it, though its driver still talks
// (rough edge re-ad3be78a, 2026-12-18: Emma's Antigravity took a session/prompt at 20:44:00Z and never ran it; every
// message after it stayed with her driver, untaken, while she kept working, until her turn held 64 and the rest
// waited for a next turn that her 130 sub-agents kept from coming). That is `held`: the messages written into the open
// turn that the harness has not taken in (Supervisor::held), at least `messages` of them, the oldest written at least
// `quietMs` ago. Output does not clear it; only the harness taking them in does. Seen::held says which it was.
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

// What the harness has not taken in of what was written into the open turn (Supervisor::held): how many, and how long
// ago the oldest of them was written, in milliseconds (none: nothing held, or no time known for it).
struct StallHeld {
    std::uint32_t count = 0;
    std::optional<std::uint64_t> oldestAge;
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
        Millis quietSince = 0;           // its last output, or its opening when it has said nothing; held: when the
                                         // oldest message its harness has not taken in was written
        std::uint32_t unconsumed = 0;    // messages delivered into it since; held: those its harness has not taken in
        bool held = false;               // stalled for messages its harness does not take in, its driver still talking
        bool operator==(const Seen&) const = default;
    };
    using Held = StallHeld;
    // Stalled at `now`: a turn open, quiet for at least `quietMs`, with at least `messages` delivered since; or, its
    // driver talking or not, at least `messages` written into it that its harness has not taken in, the oldest written
    // at least `quietMs` ago (`held`).
    std::optional<Seen> stalled(Millis now, const StallLimits& limits, const Held& held = {}) const {
        if (open_ == 0) return std::nullopt;
        if (now >= quietSince_ && now - quietSince_ >= limits.quietMs && unconsumed_ >= limits.messages &&
                unconsumed_ != 0)
            return Seen{quietSince_, unconsumed_, false};
        if (held.count != 0 && held.count >= limits.messages && held.oldestAge && *held.oldestAge >= limits.quietMs &&
                now >= *held.oldestAge)
            return Seen{now - *held.oldestAge, held.count, true};
        return std::nullopt;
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
