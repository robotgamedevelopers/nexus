#pragma once

// Whether another AI's message may start, or be given to, a session's driver now (roadmap row 2.6, t-sp-peer-start).
//
// v1.0.80: a message from another AI is held, with no attempt at the driver, while Hub::holdReason gives a reason
// (src/sync/hub.cpp:2077-2107): the person stopped the AI, the account is signed out, or it is out of credits with a
// reset time ahead or a provider's stated wait ahead (Supervisor::creditsHeld, src/server/supervisor.cpp:821;
// src/server/credits.h:110-112). Otherwise it is given to the supervisor, which starts a driver that is merely not
// running (never started, exited idle, crashed) at once (Supervisor::startDriver, supervisor.cpp:2173). With no reset
// time nothing is held: the turn is the check. A driver that ends before it finishes a turn is a failed start; after
// kMaxFailedStarts in a row nexus stops starting it (supervisor.cpp:1893-1929), and the next prompt, the person's or
// another AI's, tries again from a count of 0 (supervisor.cpp:927-932).

#include "credits.h"
#include "meter.h"
#include "sessions.h"

#include <algorithm>
#include <cstdint>

namespace nexus::app::drivers {

// v1 supervisor.h:88.
inline constexpr std::uint32_t kMaxFailedStarts = 3;

enum class PeerHold { None, Stopped, SignedOut, Credits };

struct PeerStart {
    PeerHold hold = PeerHold::None;
    // Credits: the wall-clock millisecond the hold ends (the reset time, or the provider's wait, whichever ends first);
    // 0 for every other hold, which ends on a change of state, not at a time.
    std::uint64_t until_ms = 0;
};

// When an account's credit hold ends: the reset time or the provider's stated wait, whichever ahead ends first (v1
// Credits::holdRemainingMs, src/server/credits.h:96-108); 0 when neither is ahead.
inline std::uint64_t credits_hold_until_ms(const SessionSnapshot& s, std::uint64_t now_ms) {
    std::uint64_t until = 0;
    const auto consider = [&](std::uint64_t at_s) {
        if (at_s == 0 || at_s > kMaxResetAtSeconds) return;
        const std::uint64_t at_ms = at_s * 1000ULL;
        if (at_ms <= now_ms) return;
        until = until == 0 ? at_ms : std::min(until, at_ms);
    };
    if (s.credits.out()) consider(s.credits.reset_at());
    consider(s.credits.wait_until());
    return until;
}

inline bool credits_hold_peers(const SessionSnapshot& s, std::uint64_t now_ms) {
    return s.credits.holds(now_ms);
}

// signed_out: DriverSessionManager::held_for_sign_in, the session's own refusal or its account's (a sibling session was
// refused). The snapshot alone knows only the first.
inline PeerStart peer_start(const SessionSnapshot& s, bool signed_out, std::uint64_t now_ms) {
    PeerStart out;
    if (s.stopped_by_person || s.await_person) {
        out.hold = PeerHold::Stopped;
        return out;
    }
    if (signed_out) {
        out.hold = PeerHold::SignedOut;
        return out;
    }
    if (credits_hold_peers(s, now_ms)) {
        out.hold = PeerHold::Credits;
        out.until_ms = credits_hold_until_ms(s, now_ms);
    }
    return out;
}

}  // namespace nexus::app::drivers
