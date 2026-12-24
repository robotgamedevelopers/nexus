// Row 3.8 (t-sp-after-commit), part 2, area bus: the restart half of BUS-1 / ENG-1 (audit 06 M1).
//
// The bus gives a driver a batch in three steps: the take commits (TakenPending, attempt A), the driver is handed the
// prompt, then the finish commits the driver's answer. A finish the store refuses is kept in memory and recorded later
// (BusEngine::unrecorded_finishes_); a restart loses it, and the take is still TakenPending. The bus then asks the
// engine's probe whether the driver took attempt A.
//
// The answer is evidence, never the driver's liveness: when the driver's session record first holds the bus's
// prompt (the turn it opened, the steer it sent, or the queue it joined), the same store transaction also writes this
// record: kind kBusGivenKind, key the bus session id, value the bus attempt. So the attempt is in the store exactly
// when the driver's record holds the prompt, and after a restart (an uncertain final directory sync included: the
// batch is durable on reopen or it is not) it is read back by key. The bus's take guard keeps one attempt per bus
// session between its take and its finish, so the latest attempt per bus session is enough.
//
// The record is stored before the prompt's line is written (row 3.8, DRV-1 and DRV-2). When that write then fails,
// the prompt never reached the driver: the record is taken back and this evidence with it, in one transaction.
#pragma once

#include "status.h"

#include "../store/store.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

inline constexpr std::string_view kBusGivenKind = "driver_bus_given";

// One prompt the bus hands a driver: the bus session it was taken for and the take's attempt.
struct BusGive {
    std::uint64_t bus_session = 0;
    std::uint64_t attempt = 0;
};

// Writes the evidence in the caller's transaction (the one that stores the driver's record holding the prompt).
Status put_bus_given(store::Transaction& tx, const BusGive& give);

// Takes the evidence back, in the transaction that takes back the record: the prompt never reached the driver.
Status erase_bus_given(store::Transaction& tx, const BusGive& give);

// The attempt the store records as given for this bus session, or 0 when none is.
std::uint64_t bus_attempt_given(const store::Store& store, std::uint64_t bus_session);

}  // namespace nexus::app::drivers
