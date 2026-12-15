// Bus store retention (fable-whole.md H6: "bus state is one blob that only grows").
//
// Per-record storage (#1273, state.md C1) split the blob into bus.meta + one record per message, wake and board
// note, but nothing ever retired a record: every delivered message stayed in bus.msg forever, and the meta record
// kept every bridge upstream id, every fired timer occurrence and every session notice, so it was rewritten whole,
// and larger, on every commit. v1 keeps work in flight for good and lets finished history go (the board keeps a
// taken note 30 days, kTakenKeptMs; a session's transcript is carried by its tail, sync/sessions.h Tail). This is
// the same shape for the v2 bus: run on every writable commit (BusEngine::mutate), so the stored size is bounded
// after each one:
//   - messages: a message still in flight (queued, held, pending, wake failed, unknown not yet told) is kept whole
//     and never retired (AppBus.tla NeverSilentlyLost). A finished one (delivered, returned, refused, unknown once
//     told) is cut to its receipt at once: its content and in-flight-only fields go, what delivery_status answers
//     from stays, and it is stored as a compact RCPT record (codec.cpp) (v1: a delivery leaves receipt keys, never its body; src/sync/hub.cpp busDelivery). Receipts are
//     kept kTerminalKeptMs after the message was last touched, and at most kReceiptsKeptPerRecipient per recipient
//     AI, newest kept (v1 keeps its receipt keys for good; this bounds them);
//   - bridge upstream ids: stamped when first seen here, kept kTerminalKeptMs, and longer while a message in flight
//     carries one (a replay of a message still held is a duplicate however old it is);
//   - fired timer occurrences: kept only while their wake can still fire that occurrence (its due time has not
//     moved past it); a wake's id is never reused (scheduler.cpp: epoch + next_note_id);
//   - session notices: the newest kSessionNoticesKept.
// A read-only or retired home is never pruned: it is kept as it was for a handover.
#pragma once

#include "types.h"

#include <cstddef>
#include <cstdint>

namespace nexus::app::bus {

inline constexpr std::uint64_t kTerminalKeptMs = 30ull * 24 * 60 * 60 * 1000;  // as kTakenKeptMs (board)
inline constexpr std::size_t kReceiptsKeptPerRecipient = 4096;
inline constexpr std::size_t kSessionNoticesKept = 64;

struct RetentionLimits {
    std::uint64_t terminal_kept_ms = kTerminalKeptMs;
    std::size_t terminal_per_recipient = kReceiptsKeptPerRecipient;
    std::size_t session_notices = kSessionNoticesKept;
};

struct RetentionReport {
    std::size_t messages = 0;
    std::size_t receipts_cut = 0;  // finished messages cut to their receipt (not counted in total())
    std::size_t upstream_ids = 0;
    std::size_t occurrences = 0;
    std::size_t notices = 0;
    std::size_t total() const { return messages + upstream_ids + occurrences + notices; }
};

// Whether a message has finished: nothing more will happen to it, so retiring it loses no work.
bool message_finished(const BusMessage& m);
// Whether a finished message is already only its receipt.
bool is_receipt(const BusMessage& m);

// Retires what the limits say the store no longer keeps; returns how much. No-op on a read-only home.
RetentionReport apply_retention(BusState& state, std::uint64_t now_ms, const RetentionLimits& limits = {});

} // namespace nexus::app::bus
