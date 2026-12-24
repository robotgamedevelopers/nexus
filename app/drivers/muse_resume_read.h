#pragma once

// What a read of a Muse session's log (session.jsonl) before a resume notes, for the driver's log alone (row 2.13,
// part 3; v1 drivers/rpc/nexus_rpc/muse_account.py Settled and settle_session_subagents, main at e83970d9a, #2149).
//
// Aurora, 2026-12-21: Muse resumed her session from an older checkpoint (the last two session.resumed records'
// prior_turn_count went from 74 to 65; what that field counts was never recorded, so alone it says nothing), its
// sub-agent id counter went back with it, and each spawn whose reused id collided with an owner Muse still held was
// admitted and never started. The read notes both: the turn count gone down, and the children whose last attempt was
// admitted and never started (an ordinary spawn its host's end cut off leaves the same, and they stay in the log for
// the session's life). Neither is a spawn seen to fail, so nothing of them goes to the AI (models/MuseSpawns.tla
// SaidOnSight; WMuseSpawnsUnseen is the driver that said it): settle_muse_session_subagents (wall_spec.h) fills one of
// these as it reads, writes nothing to Muse's file for it, and the session manager logs its lines.
//
// Nothing here does I/O.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

struct MuseResumeRead {
    // The last two session.resumed records' prior_turn_count, when both are given and the later is the lower.
    std::optional<std::pair<std::int64_t, std::int64_t>> rewound;
    // The children whose last control record is attempt_admitted, or that and then closed, in the log's order.
    std::vector<std::string> dangling;
};

// Reads a session.jsonl's whole text. A line that is not JSON makes the whole read empty, and one that is JSON and no
// object is passed over, as in v1's read.
MuseResumeRead read_muse_session_log(std::string_view content);

// The driver's log lines for what the read saw, one each, none when it saw nothing.
std::vector<std::string> muse_resume_log_lines(std::string_view session_id, const MuseResumeRead& read);

} // namespace nexus::app::drivers
