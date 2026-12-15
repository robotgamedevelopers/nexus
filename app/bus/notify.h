// Which friend notes an AI gets (nexus_bus_status notify), ported from v1 (src/sync/hub.cpp "notify",
// Hub::notifyOff, Hub::carryNotifyKinds; v1.0.17 notify, v1.0.69 #1340/#1342 kind split). Glenn, 2026-12-02: "OK so
// each AI can filter them then". Every kind is on unless the AI turned it off; the setting lives in BusState so a
// restart keeps it. The notes themselves are FriendNotes (presence.h), held and given at the start of the AI's next
// turn, never into one that runs. Pure functions over BusState: nothing here reads a clock or does I/O.
#pragma once

#include "types.h"

#include <string>
#include <string_view>

namespace nexus::app::bus {

// Every kind, by name, in NoteKind order, comma separated: "working, turn-ended, ..., blocked".
std::string notify_kind_list();

// The kinds `ai` turned off, as bits of NoteKind; 0 is every kind on, the default. Before the settings kept when
// stopped meant a turn ending were carried (BusState::notify_carried), they are read as carry_notify_kinds would
// leave them, so a reading never depends on whether the carry was written yet.
KindsOff notify_off(const BusState& state, std::string_view ai);

// Before 2026-12-11 the kind stopped meant a turn ending, a session breaking or going off duty; now it is the
// person's stop alone. An AI that had turned the old stopped off gets what it meant then: turn-ended, session-broke
// and off-duty off, and stopped (new to it) on. The removed kind human is let go. Once per store: notify_carried
// says it was done, so a stopped an AI turns off later is never carried. Returns whether it changed `state`.
bool carry_notify_kinds(BusState& state);

struct NotifyAnswer {
    std::string text;          // what the AI reads back
    bool changed = false;      // `state` was changed and must be kept
    bool refused = false;      // an unknown kind or a malformed action: nothing changed
    KindsOff off = 0;          // the AI's kinds off after the action
};

// One notify action for `ai`, as v1 takes it: "notify" (show), "notify on <kinds>" or "notify off <kinds>", kinds
// comma separated (spaces around each allowed). An unknown kind is refused with the list of kinds, and nothing
// changes. A change carries the old settings first (carry_notify_kinds), as v1 did, so no later setting is ever
// read as an old one.
NotifyAnswer notify_apply(BusState& state, std::string_view ai, std::string_view action);

} // namespace nexus::app::bus
