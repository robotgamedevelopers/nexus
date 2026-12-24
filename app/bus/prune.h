// Swap row 3.1 (t-sp-bus-idle), part 3: what the bus forgets, and the one rule each forget keeps.
//
// v1.0.80 deletes nothing a delivery or a dedupe depends on (docs/store-growth.md:19-20: erasing a receipt just
// because it is old can admit a duplicate). What it stops answering for is the mail of a closed conversation:
// Hub::busDelivery reads open sessions only (src/sync/hub.cpp:2277-2279). v2 keeps whole messages, not v1's small
// receipt keys, and every tick reads them, so v2 forgets exactly what v1 no longer answers for, and what can
// never come back:
//   - A message whose delivery is finished (DELIVERED or REFUSED), once the session it went to is archived and
//     the session it came from is archived or was none (nexus, a bridge). RETURNED stays: v1 answers it forever
//     (src/sync/hub.h:767-772). Waiting, taken, failed and unknown mail never goes.
//   - A timer's fired-occurrence mark, once its wake is gone or has moved past that occurrence. A wake set aside
//     (its record one this build cannot read, bus.quarantine) is not gone: a build that can read it brings it back, so
//     every mark of it stays. A wake id is never
//     reused ("nw-<epoch>-<counter>", scheduler.cpp) and a timer's due time only moves forward, so that occurrence
//     can never come due again. The mark of the occurrence a wake now waits on stays.
// Archived sessions themselves stay, as in v1 (src/store/store.h:21-23: a session is never removed): their ids and
// addresses still forward a wake and refuse a reused tab address. Bridge dedupe ids stay, as in v1. Taken board
// notes go after 30 days (drop_old_taken_notes; v1 src/sync/notes.cpp:542-544).
//
// An archive may be undone: the person's load (BusEngine::restore_session). What was pruned while both ends were closed
// stays forgotten: it was finished, so nothing is given twice and nothing waiting is lost, and a question about it is
// answered as one about a message the bus does not hold (delivery_status). v1 answers for it again after a load; keeping it
// would mean keeping every closed conversation's mail for good, for any of them may be loaded. A loaded session's mail is
// kept again from the load on.
//
// A prune removes only records the bus decoded and named; it never deletes a record it did not read.
// app/bus/models/AppBusPrune.tla states the rules (Tick); NeverPruneUndelivered, PrunedOnlyClosed, FiresOnce and
// OccurrenceGivenOnce are its checks,
// and app_bus_prune_walk binds them to this code.
#pragma once

#include "types.h"

#include <cstddef>

namespace nexus::app::bus {

struct PruneCounts {
    std::size_t messages = 0;
    std::size_t fired = 0;
};

// Whether a message may be forgotten under the rule above.
bool message_prunable(const BusState& state, const BusMessage& m);
// Forgets every prunable message. take_live is a reversed witness only (BusFault::PruneLive): it also takes the
// waiting mail of an archived session, which AppBusPrune.tla must refuse.
std::size_t prune_finished_messages(BusState& state, bool take_live = false);
// Forgets every fired-occurrence mark that can never be needed again. take_current is a reversed witness only
// (BusFault::PruneCurrent): it also drops the mark a wake still waits on, so that occurrence fires again.
// take_aside is another (BusFault::PruneAsideMark): it drops the marks of a wake set aside, which then fires again when
// it comes back.
std::size_t prune_spent_occurrences(BusState& state, bool take_current = false, bool take_aside = false);
// Both, as BusEngine::tick runs them; fault is BusFault::None outside the walks.
PruneCounts prune_bus(BusState& state, BusFault fault = BusFault::None);

} // namespace nexus::app::bus
