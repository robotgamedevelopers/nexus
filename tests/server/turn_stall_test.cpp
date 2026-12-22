// The stall watch of one session's turn (src/server/turn_stall.h; rough edge re-f0f12c10): stalled only when a turn is
// open, quiet for the limit since its last output or its opening, with the limit's count of messages delivered into it
// since; any output, and a new turn, start it again. Pure: the time is an argument, moved by hand; no clock, files,
// sockets or processes.
#include <cstdio>
#include <optional>

#include "server/turn_stall.h"

namespace {
int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using nexus::server::StallLimits;
using nexus::server::TurnStall;
constexpr std::uint64_t kMin = 60'000;
constexpr std::uint64_t kT = 1'000'000;   // any start: nothing reads a clock
const StallLimits kLimits{20 * kMin, 2};

// No turn open: never stalled, whatever was delivered or however long.
void noTurnNeverStalls() {
    TurnStall w;
    w.turn(0, kT);
    w.delivered(0, kT);   // into no turn: not counted
    CHECK(w.unconsumed() == 0);
    CHECK(!w.stalled(kT + 600 * kMin, kLimits));
}

// The limits, each at its edge: 20 minutes and 2 messages, both needed.
void bothLimitsNeeded() {
    TurnStall w;
    w.turn(7, kT);
    w.delivered(7, kT + kMin);
    CHECK(!w.stalled(kT + 60 * kMin, kLimits));            // quiet an hour, one message: not stalled
    w.delivered(7, kT + 2 * kMin);
    CHECK(!w.stalled(kT + 20 * kMin - 1, kLimits));        // two messages, a millisecond short of 20 minutes
    const auto seen = w.stalled(kT + 20 * kMin, kLimits);  // quiet since its opening: 20 minutes exactly
    CHECK(seen && seen->quietSince == kT && seen->unconsumed == 2);
    CHECK(!w.stalled(kT + 20 * kMin, StallLimits{20 * kMin, 3}));   // the limits are the caller's (server_limits)
    CHECK(w.stalled(kT + 5 * kMin, StallLimits{5 * kMin, 1}));
}

// Output of any kind ends it: the watch restarts from that output, with nothing delivered since.
void outputEndsIt() {
    TurnStall w;
    w.turn(3, kT);
    w.delivered(3, kT);
    w.delivered(3, kT);
    CHECK(w.stalled(kT + 30 * kMin, kLimits));
    w.output(kT + 30 * kMin);
    CHECK(!w.stalled(kT + 30 * kMin, kLimits));
    CHECK(w.unconsumed() == 0 && w.quietSince() == kT + 30 * kMin);
    // Quiet again, with two more: stalled 20 minutes after that output, not after the messages.
    w.delivered(3, kT + 45 * kMin);
    w.delivered(3, kT + 46 * kMin);
    CHECK(!w.stalled(kT + 49 * kMin, kLimits));
    const auto again = w.stalled(kT + 50 * kMin, kLimits);
    CHECK(again && again->quietSince == kT + 30 * kMin && again->unconsumed == 2);
}

// Another turn (the next one, or one a delivery names) starts the watch again; the turn's end ends it.
void newTurnStartsAgain() {
    TurnStall w;
    w.turn(1, kT);
    w.delivered(1, kT);
    w.delivered(1, kT);
    w.turn(2, kT + 25 * kMin);
    CHECK(!w.stalled(kT + 25 * kMin, kLimits) && w.unconsumed() == 0 && w.open() == 2);
    w.turn(2, kT + 26 * kMin);                  // the same turn again: nothing changes
    CHECK(w.quietSince() == kT + 25 * kMin);
    w.delivered(3, kT + 27 * kMin);             // a delivery into a turn not yet seen: that turn, counted
    CHECK(w.open() == 3 && w.unconsumed() == 1 && w.quietSince() == kT + 27 * kMin);
    w.delivered(3, kT + 27 * kMin);
    CHECK(w.stalled(kT + 47 * kMin, kLimits));
    w.turn(0, kT + 48 * kMin);
    CHECK(!w.stalled(kT + 600 * kMin, kLimits));
}

// A clock that went back (a swap's new image starts its own): never stalled for it.
void clockBackNeverStalls() {
    TurnStall w;
    w.turn(4, kT);
    w.delivered(4, kT);
    w.delivered(4, kT);
    CHECK(!w.stalled(kT - 1, kLimits));
}
// Its harness takes in nothing written into the turn though its driver talks on (rough edge re-ad3be78a, 2026-12-18:
// Emma's Antigravity took a session/prompt at 20:44:00Z and never ran it; she kept working and sending, every message
// after it stayed with her driver, and nexus showed her working). Output does not clear it: only the harness taking
// them in does. The limits are the same two: the oldest held 20 minutes, two held.
void heldStallsWhileTalking() {
    using Held = TurnStall::Held;
    TurnStall w;
    w.turn(76, kT);
    // Her driver talks every minute: the silence watch never fires.
    for (std::uint64_t m = 1; m <= 90; ++m) w.output(kT + m * kMin);
    CHECK(!w.stalled(kT + 90 * kMin, kLimits));
    // Two held, the oldest written 19 minutes ago: not yet.
    CHECK(!w.stalled(kT + 90 * kMin, kLimits, Held{2, 19 * kMin}));
    // One held, however old: not stalled (one message a harness has not reached yet is a busy turn, not a stall).
    CHECK(!w.stalled(kT + 90 * kMin, kLimits, Held{1, 60 * kMin}));
    // No time known for any: never stalled for it.
    CHECK(!w.stalled(kT + 90 * kMin, kLimits, Held{5, std::nullopt}));
    // Two held, the oldest written 20 minutes ago exactly: stalled, held, since it was written.
    const auto seen = w.stalled(kT + 90 * kMin, kLimits, Held{2, 20 * kMin});
    CHECK(seen && seen->held && seen->quietSince == kT + 70 * kMin && seen->unconsumed == 2);
    // Emma at 21:33:40Z: 64 held, the oldest 49 minutes; more output changes nothing.
    w.output(kT + 91 * kMin);
    const auto emma = w.stalled(kT + 91 * kMin, kLimits, Held{64, 49 * kMin});
    CHECK(emma && emma->held && emma->unconsumed == 64 && emma->quietSince == kT + 42 * kMin);
    // The harness takes them in: nothing held, not stalled.
    CHECK(!w.stalled(kT + 92 * kMin, kLimits, Held{}));
    // No turn open: never, whatever is held.
    w.turn(0, kT + 93 * kMin);
    CHECK(!w.stalled(kT + 93 * kMin, kLimits, Held{64, 49 * kMin}));
}

// Quiet and held at once: the silence is what is said (its driver has said nothing), not held.
void quietWinsOverHeld() {
    TurnStall w;
    w.turn(9, kT);
    w.delivered(9, kT);
    w.delivered(9, kT);
    const auto seen = w.stalled(kT + 30 * kMin, kLimits, TurnStall::Held{2, 30 * kMin});
    CHECK(seen && !seen->held && seen->quietSince == kT && seen->unconsumed == 2);
}
}  // namespace

int main() {
    noTurnNeverStalls();
    bothLimitsNeeded();
    outputEndsIt();
    newTurnStartsAgain();
    clockBackNeverStalls();
    heldStallsWhileTalking();
    quietWinsOverHeld();
    if (failures != 0) std::fprintf(stderr, "turn_stall_test: %d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
