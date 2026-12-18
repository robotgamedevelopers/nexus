// The stall watch of one session's turn (src/server/turn_stall.h; rough edge re-f0f12c10): stalled only when a turn is
// open, quiet for the limit since its last output or its opening, with the limit's count of messages delivered into it
// since; any output, and a new turn, start it again. Pure: the time is an argument, moved by hand; no clock, files,
// sockets or processes.
#include <cstdio>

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
}  // namespace

int main() {
    noTurnNeverStalls();
    bothLimitsNeeded();
    outputEndsIt();
    newTurnStartsAgain();
    clockBackNeverStalls();
    if (failures != 0) std::fprintf(stderr, "turn_stall_test: %d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
