#pragma once

#include "types.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

struct WakeScheduleSpec {
    std::uint64_t due_at_ms = 0;
    std::uint64_t every_ms = 0;
};

Status parse_wake_schedule(std::string_view at, std::string_view in, std::string_view every,
                           std::string_view key, std::uint64_t now_ms, WakeScheduleSpec& out);

// v1 receipt words (src/server/drivers.cpp Drivers::postWake) for a scheduled wake or timer.
std::string schedule_receipt_text(const ScheduledWake& w, std::string_view replaced_id);

ScheduleReceipt schedule_wake(BusState& state, const ScheduleRequest& req, std::uint64_t now_ms,
                              BusFault fault = BusFault::None);
Status cancel_wake(BusState& state, std::string_view actor_ai, std::string_view wake_id, std::string& summary_out);
// Due wakes whose current occurrence (<id>@<due ms>) has not fired yet, earliest first.
std::vector<ScheduledWake> collect_due_wakes(const BusState& state, std::uint64_t now_ms);
std::uint64_t waiting_until_ms(const BusState& state, std::string_view ai_name);
// v1's `nexus_bus_status scheduled` (src/sync/notes.cpp scheduledText): "Pending <n>" then one line per wake, by due.
std::string format_scheduled_list(const BusState& state, std::string_view ai_name, std::uint64_t caller_session = 0);

// A wake's fired occurrences are bus messages named "<wake id>@<due ms>" (from_timer). Until one is delivered the
// wake is still pending, as in v1 where a wake leaves the notes only when its turn takes it (docs/notes.md):
//  - a one-time wake stays listed, cancellable and replaceable by its key until its turn takes it;
//  - a timer whose occurrence still waits (its AI busy, signed out, out of credits) fires no second one: the
//    times it missed come as that one delivery (RepeatWakes.tla NoBurst), and its cadence moves on;
//  - cancel and replace take back an occurrence not yet given to a turn (RepeatWakes.tla CancelFinal, OnePerKey).
std::string wake_occurrence_id(const ScheduledWake& w);
bool occurrence_undelivered(const BusState& state, std::string_view wake_id);
std::size_t retract_undelivered_occurrences(BusState& state, std::string_view wake_id);
// A one-time wake that fired and whose occurrence is no longer waiting: its turn took it (or it was refused).
bool wake_spent(const BusState& state, const ScheduledWake& w);
// An occurrence of a repeating timer: one per turn, never batched (v1: "Timers never batch"; RepeatWakes.tla Deliver).
ScheduledWake* repeating_timer_for(BusState& state, const BusMessage& m);

// A driver can still acknowledge a pending take after cancellation. Persist the reason for
// returning it on a negative answer, since that answer may only arrive after a restart.
// Legacy one-shots can have no schedule row even when they are still eligible for retry.
inline constexpr char kCancelledDuringDelivery[] = "scheduled wake cancelled during delivery";
std::size_t sweep_spent_wakes(BusState& state);

// Overdue one-time wakes (v1 src/sync/notes.cpp overdue, overduePrompt; docs/notes.md): a one-time wake given a
// minute or more past its time is marked OVERDUE; those of one turn come together, earliest first, at most 32.
inline constexpr std::uint64_t kOverdueMs = 60'000;
inline constexpr std::size_t kMaxOverduePerTurn = 32;
const ScheduledWake* overdue_wake(const BusState& state, const BusMessage& m, std::uint64_t now_ms);
// items: each overdue wake and its turn prompt (its envelope), earliest first.
std::string overdue_prompt(const std::vector<std::pair<const ScheduledWake*, std::string>>& items, std::uint64_t now_ms);

// What the person sees of a delivery (v1's Bus entries: src/sync/hub.cpp deliverBus, src/server/drivers.cpp
// serveWakes), an entry for each message and one for the overdue timed messages together: the sender on the first line,
// "nexus/<name>" for an AI of this nexus and the bare name for one outside it, then the text. `overdue` are the first
// of `batch`. An outside AI's own broadcast come back to it is not shown (v1 visibleBus). `again`: the places in the
// answer of messages given again after a cut turn. `ids`: which message each shows (envelope_id).
std::vector<std::string> shown_messages(const BusState& state, const std::vector<BusMessage*>& batch,
                                        const std::vector<const ScheduledWake*>& overdue, std::uint64_t now_ms,
                                        std::vector<std::size_t>& again, std::vector<std::string>& ids);

// Board operations (put on, take off; atomic single-winner CAS via BusEngine).
bool board_can_see(const BoardNote& note, std::string_view ai_name);
bool board_can_take(const BoardNote& note, std::string_view ai_name);
BoardPostReceipt post_board_note(BusState& state, const BoardPostRequest& req, std::uint64_t now_ms);
Status read_board_note(const BusState& state, std::string_view ai_name, std::string_view note_id,
                       BoardNote& out, std::string& formatted_out);
BoardTakeReceipt take_board_note(BusState& state, std::string_view ai_name, std::string_view note_id,
                                 std::uint64_t now_ms);
void drop_old_taken_notes(BusState& state, std::uint64_t now_ms);
std::vector<BoardNote> list_visible_board_notes(const BusState& state, std::string_view ai_name, bool include_taken);
std::string format_board_text(const BusState& state, std::string_view ai_name, bool include_taken);

} // namespace nexus::app::bus
