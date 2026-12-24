// The importer's gate (row 5.3): once v1 is confirmed stopped, it gives v2 what the import held back from v2's live
// records while v1 might still be running (importer.h kV1GatedWakeKind, kV1PendingKind, and mail held with
// bus::kV1HoldReason), so that nothing runs in both servers and nothing v1 owed is lost.
//
// v1 confirmed stopped: v1.0.80's server holds an exclusive flock on its store directory for as long as it runs
// (src/store/store.cpp Store::open, src/store/posix_fs.cpp PosixLock). The gate opens <v1>/store read only
// (O_RDONLY | O_DIRECTORY | O_NOFOLLOW), takes that lock itself without waiting, and HOLDS it for the whole release: a
// v1 that starts meanwhile cannot open its store. Lock busy: refused, "v1 is still running", nothing changed. Nothing
// is ever written in v1's directory.
//
// v1 as it was imported: under that lock, v1's store/snapshot, store/log and notes/notes must be byte for byte what the
// import's receipt says it read. An import may be taken from a running v1, but v1 then goes on: it gives held mail, sends
// wakes and runs prompts itself, and releasing the older import would do those again and miss what v1 wrote since. So
// the import that is released is one taken after v1 stopped (or that v1 wrote nothing after): anything else is refused.
//
// The release is one transaction on the v2 store (<to>/store, opened with v2's own store lock, so a v2 engine that has
// it open makes the gate refuse), at `now_ms`, an argument:
//   wakes and timers      every kV1GatedWakeKind record becomes a bus.wake record, same key and bytes; v2 sends each
//                         when v1 would have (one already due goes at the bus's next tick).
//   what v1's driver owed  per session (its kV1PendingKind record and the mail v1 held for it), into the driver
//                         session record: v1's open turn (when it had one) as the record's open turn, so v2's restart
//                         recovery cuts it and owes the AI its RETURNED notice exactly as after a v2 restart; then, at
//                         the front of the driver's queue, in order: the continuation prompt, the prompts waiting for
//                         v1's driver, the person's queued prompts, the held mail in the order it was sent. The
//                         continuation, the waiting prompts and the held mail have their transcript entries already
//                         (v1 wrote them: src/server/supervisor.cpp effect(Prompt), src/sync/hub.cpp deliverBus), so
//                         they are queued shown and open their turn with no second entry, as v1's Hub::deliverHeld
//                         gives a held prompt (hub.cpp 2109-2139); the person's queued prompts get theirs when sent. A
//                         prompt is another AI's by v1's busPrompt rule (src/sync/bus_peer.h). A waiting goal clear
//                         (v1 kPendingGoalClear) is dropped, with a notice: goals are not carried.
//   held mail             each message Delivered, given and delivered at now_ms, its hold reason cleared.
//   the gated records     erased. A second release finds nothing and is Ok with every count 0.
//
// The state machine (v1 running or stopped, its lock, what is gated and what is live) is
// app/migration/models/V1Gate.tla; the walk app/migration/tests/importer_gate_walk.cpp binds it to this code.
#pragma once

#include "v1_types.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::store {
class Store;
}

namespace nexus::app::migration {

// Told each step of a release as it is taken (the walk records the code's state here): "locked" (v1's store lock is
// held; nothing else is checked and the v2 store is not open yet: `v2` is null), "committed" (the release's transaction is in the v2 store; `v2`
// is the store, still open, still under v1's lock). After "committed" the gate closes the v2 store and lets v1's lock
// go, and returns.
class GateObserver {
public:
    virtual ~GateObserver() = default;
    virtual void on_step(std::string_view step, const store::Store* v2) = 0;
};

struct GateOptions {
    std::string from;          // the v1 server directory
    std::string to;            // the v2 state directory the import wrote (complete)
    std::uint64_t now_ms = 0;  // the time of the release: when the held mail is given
    GateObserver* observer = nullptr;
};

struct GateReport {
    std::uint64_t wakes = 0;          // wakes and timers moved into the live bus
    std::uint64_t sessions = 0;       // driver session records given what v1 owed
    std::uint64_t open_turns = 0;     // v1 open turns handed to v2's restart recovery
    std::uint64_t shown_prompts = 0;  // queued with their entry already written (continuation, waiting)
    std::uint64_t person_prompts = 0; // the person's queued prompts
    std::uint64_t held_messages = 0;  // held mail given
    // What a reader of the release must know that the counts do not say, one line each.
    std::vector<std::string> notices;
};

// v1.0.80's busPrompt (src/sync/bus_peer.h): whether a prompt is another AI's message as the server gives it.
bool v1_bus_prompt(std::string_view prompt) noexcept;

// v1.0.80's kPendingGoalClear (src/server/supervisor.h): the head of a waiting entry that clears the AI's goal.
inline constexpr std::string_view kV1PendingGoalClear = "[nexus: the person's stop ends the goal] ";

// Releases what the import held back, once v1 is confirmed stopped. Refused, nothing changed: v1 still running (its
// store lock is held), v1 with no store directory (it cannot be confirmed stopped), v1's store or notes changed since the
// import, --to not a complete import, or the v2 store held by a running v2 engine.
[[nodiscard]] Status release_v1_gate(const GateOptions& opts, GateReport& report);

}  // namespace nexus::app::migration
