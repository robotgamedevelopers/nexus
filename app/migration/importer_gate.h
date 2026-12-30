// The importer's gate (row 5.3): once v1 is confirmed stopped, it gives v2 what the import held back from v2's live
// records while v1 might still be running (importer.h kV1GatedWakeKind, kV1PendingKind, kV1GatedMailKind), so that nothing runs in both servers and nothing v1 owed is lost.
//
// v1 confirmed stopped: v1.0.80's server holds an exclusive flock on its store directory for as long as it runs
// (src/store/store.cpp Store::open, src/store/posix_fs.cpp PosixLock). The gate opens <v1>/store read only
// (O_RDONLY | O_DIRECTORY | O_NOFOLLOW), takes that lock itself without waiting, and HOLDS it for the whole release: a
// v1 that starts meanwhile cannot open its store. Lock busy: refused, "v1 is still running", nothing changed. Nothing
// is ever written in v1's directory.
//
// The whole of v1: an import made while v1 ran carries no secret, no sign-in and nothing else that moves only at the
// switch (importer.h V1Source::stopped); one made without --home carries nothing of the login's secret store. The receipt
// says so of both, and neither is ever released.
//
// v1 as it was imported: under that lock, --from must be the directory the import was made from, and what the import read
// of its store, notes, config and house must be byte for byte what the import's receipt says it read. An import may be taken from a running v1, but v1 then goes on: it gives held mail, sends
// wakes and runs prompts itself, and releasing the older import would do those again and miss what v1 wrote since. So
// the import that is released is one taken after v1 stopped (or that v1 wrote nothing after): anything else is refused.
//
// The release is one transaction on the v2 store (<to>/store, opened with v2's own store lock, so a v2 engine that has
// it open makes the gate refuse):
//   wakes and timers      every kV1GatedWakeKind record becomes a bus.wake record, same key and bytes; v2 sends each
//                         when v1 would have (one already due goes at the bus's next tick).
//   held mail             every kV1GatedMailKind record becomes a bus.msg record, Queued: from then on it is mail like any
//                         other in v2, given (and held, for an AI that is stopped, off duty or busy) by the bus, which
//                         says so to its sender. v1 wrote its transcript entry when it arrived, and it stays there: the
//                         entry says which message it is, and v2 writes no second one when it is given. Mail for an archived session is Held, as v1 keeps it, with a notice.
//   what v1's driver owed  each kV1PendingKind record into its driver session record, as v1's own start would have it
//                         (src/server/drivers.cpp startSession, src/server/supervisor.cpp the constructor): v1's open
//                         turn (when it had one) cut, and the AI owed its RETURNED notice, by the code v2's restart
//                         recovery uses (SessionSnapshot::cut_by_restart); then, at the front of the driver's
//                         queue, in order: the word to go on, for an AI cut at work that the person had not stopped; a request still to be continued (only when no turn was open: one that was may
//                         have run already), the prompts waiting for v1's driver, the person's queued prompts. The first
//                         two have their transcript entries already (v1 wrote them: src/server/supervisor.cpp
//                         effect(Prompt), src/sync/hub.cpp deliverBus), so they are queued shown and open their turn with
//                         no second entry; the person's queued prompts get theirs when sent. A prompt is another AI's by
//                         v1's busPrompt rule (src/sync/bus_peer.h). A waiting goal clear (v1 kPendingGoalClear) is
//                         dropped, with a notice: v2 pursues no goals.
//   ended work            each kV1GatedEndedWorkKind record is what its session's driver is owed first (SessionSnapshot::ended),
//                         given ahead of its next prompt and opening no turn. When v1 had a turn open as well, that turn is
//                         cut here, in the words of v2's restart recovery, which would write them over the notice.
//   the gated records     erased. A second release finds nothing and is Ok with every count 0.
//
// The state machine (v1 running or stopped, its lock, what is gated and what is live) is
// app/migration/models/V1Gate.tla; the walk app/migration/tests/importer_gate_walk.cpp binds it to this code.
#pragma once

#include "v1_types.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::store {
class Fs;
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
    GateObserver* observer = nullptr;
    store::Fs* store_fs = nullptr;  // the v2 store's file system in a test that makes one of its writes fail
    std::function<void(store::Store&)> opened;  // a test's: called once the v2 store is open
    std::size_t piece_bytes = 0;    // how much of the transcripts goes in one transaction (drivers::SessionRecords); 0: its own
};

struct GateReport {
    std::uint64_t wakes = 0;          // wakes and timers moved into the live bus
    std::uint64_t sessions = 0;       // driver session records given what v1 owed
    std::uint64_t open_turns = 0;     // v1 open turns cut, their RETURNED owed
    std::uint64_t shown_prompts = 0;  // queued with their entry already written (continuation, waiting)
    std::uint64_t person_prompts = 0; // the person's queued prompts
    std::uint64_t held_messages = 0;  // held mail put into the bus
    std::uint64_t ended_work = 0;     // sessions owed the notice of their last driver's ended work
    std::uint64_t interrupted = 0;    // sessions that were working with no turn open, owed the word of it
    // What a reader of the release must know that the counts do not say, one line each.
    std::vector<std::string> notices;
};

// v1.0.80's busPrompt (src/sync/bus_peer.h): whether a prompt is another AI's message as the server gives it.
bool v1_bus_prompt(std::string_view prompt) noexcept;

// v1.0.80's kPendingGoalClear (src/server/supervisor.h): the head of a waiting entry that clears the AI's goal.
inline constexpr std::string_view kV1PendingGoalClear = "[nexus: the person's stop ends the goal] ";

// v1.0.80's own words, put with a prompt as v1 puts them: Hub::replayPrompt (src/sync/hub.cpp), after a message written
// in a turn a restart cut; Supervisor's continuation (src/server/supervisor.cpp), before a request the provider stopped in.
inline constexpr std::string_view kV1ReplayNote =
    "\n\n(From nexus: this message is given to you again. A restart of nexus cut the turn it was first given in, so you "
    "may already have read it and acted on it. Check what you did before you act on it again, above all before anything "
    "that goes outside nexus.)";
// The names the import gives the entries of the prompts v1 had shown and not yet sent (SessionSnapshot::TranscriptItem::source):
// by the prompt's place among the waiting ones of the session's kV1PendingKind record, and of the one v1 was to go on with.
inline std::string v1_waiting_source(std::size_t place) { return "v1-waiting-" + std::to_string(place); }
inline constexpr std::string_view kV1ContinuedSource = "v1-continued";
inline constexpr std::string_view kV1ContinueNote =
    "[nexus: Continue the unfinished request below from the point where the provider stopped. Use the recorded replies "
    "and tool activity as progress. Check the current workspace or external state before repeating any operation whose "
    "outcome is uncertain. Do not repeat completed work.]\n\n";
// Prompts of v1's server's own (src/server/supervisor.h isServerPrompt).
inline constexpr std::string_view kV1InterruptedPrompt = "The session was interrupted. Please continue";
inline constexpr std::string_view kV1SwitchedPrompt = "Switched to another account. Please continue";

// Releases what the import held back, once v1 is confirmed stopped. Refused, nothing changed: v1 still running (its
// store lock is held), v1 with no store directory (it cannot be confirmed stopped), v1's store or notes changed since the
// import, --to not a complete import, or the v2 store held by a running v2 engine.
[[nodiscard]] Status release_v1_gate(const GateOptions& opts, GateReport& report);

}  // namespace nexus::app::migration
