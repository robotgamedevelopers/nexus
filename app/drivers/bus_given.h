// Row 3.8 (t-sp-after-commit), part 2, area bus: the restart half of BUS-1 / ENG-1 (audit 06 M1).
//
// The bus gives a driver a batch in three steps: the take commits (TakenPending, attempt A), the driver is handed the
// prompt, then the finish commits the driver's answer. A finish the store refuses is kept in memory and recorded later
// (BusEngine::unrecorded_finishes_); a restart loses it, and the take is still TakenPending. The bus then asks the
// engine's probe whether the driver took attempt A.
//
// The answer is evidence, never the driver's liveness: the store transaction in which the driver's session record first
// takes the bus's prompt also writes this record: kind kBusGivenKind, key the bus session id, value the bus attempt and
// what the record says of it. It is read back by key after a restart (an uncertain final directory sync included: the
// batch is durable on reopen or it is not).
//  - Queued: the prompt itself is in the record (the driver's queue), and the driver sends it: it has the message.
//  - Sending: the record was stored before the prompt's line is written (row 3.8, DRV-1 and DRV-2), and does not hold
//    the text. A restart that finds it cannot tell a line written from one that was not: the driver may have had it.
// When the write fails, the prompt never reached the driver: the record is taken back and this evidence with it, in one
// transaction. The bus's take guard keeps one attempt per bus session between its take and its finish, so the latest
// attempt per bus session is enough.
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
    bool contains_mail = true;  // a self-wake-only attempt is settled by the timer ledger
    std::uint64_t replay_order = 0;
    bool stage_replay = false;
    // A person's stop cancels self-wakes but keeps other mail. Never park both as one opaque prompt.
    bool must_write_now = false;
    std::vector<std::string> ids{};  // of what the person is shown of it, one each (SessionSnapshot::TranscriptItem::source)
};

enum class BusGivenAs { Sending, Queued };

struct BusGiven {
    std::uint64_t attempt = 0;  // 0: none recorded
    BusGivenAs as = BusGivenAs::Sending;
};

// Writes the evidence in the caller's transaction (the one that stores the driver's record).
Status put_bus_given(store::Transaction& tx, const BusGive& give, BusGivenAs as);

// Takes the evidence back, in the transaction that takes back the record: the prompt never reached the driver.
Status erase_bus_given(store::Transaction& tx, const BusGive& give);

// What the store records for this bus session.
BusGiven bus_given(const store::Store& store, std::uint64_t bus_session);

// The same for what the person sent: the window's outbox (sync/prompt_outbox.h) hands a prompt over in the same steps, and a
// server that dies between them asks this at its next start. The record that first holds the prompt, in the queue or as the
// open turn, holds the outbox's request too: key the session, value the request. The outbox hands over one at a time.
inline constexpr std::string_view kPersonGivenKind = "driver_person_given";
Status put_person_given(store::Transaction& tx, const std::string& session_id, const std::string& request);
Status erase_person_given(store::Transaction& tx, const std::string& session_id);
std::string person_given(const store::Store& store, const std::string& session_id);

}  // namespace nexus::app::drivers
