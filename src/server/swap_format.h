// The swap's format (docs/builds.md, "The swap"): the version of the swap record a server writes when it execs a build
// in place of itself, and reads when it is exec'd so. A build states it in its `formats` file as the format
// `server-swap` (`format server-swap <writes> <reader>`, written by `nexus-server builds formats`); a build that states
// none was made before the swap, and is never swapped to (models/handover/Handover.tla Swappable, NoOrphanDriver).
// Kept apart from server/swap_record.h, which needs the supervisor, so that the builds library can state it.

#pragma once

#include <cstdint>

namespace nexus::server {

constexpr std::uint32_t kSwapRecordVersion = 1;
constexpr const char* kSwapFormatName = "server-swap";

// The supervisor's side of the swap: a build that states supervise-swap at version 1 or later runs a supervisor
// (nexus-server supervise) that judges its child by the build the child reports, looks again just before it drains,
// and never kills a child that still serves when a drain passes its deadline (models/supervision/Supervision.tla
// NeverDrainsCurrent, SupNeverCutsWork). Install swaps only a server whose service manager job runs such a
// supervisor: an older one drains the swapped server as stale and then kills it with its work (the studio,
// 2026-11-30; models/Install.tla, witness swap-stale).
constexpr std::uint32_t kSuperviseSwapVersion = 1;
constexpr const char* kSuperviseSwapFormatName = "supervise-swap";

} // namespace nexus::server
