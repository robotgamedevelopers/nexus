// The swap's format (docs/builds.md, "The swap"): the version of the swap record a server writes when it execs a build
// in place of itself, and reads when it is exec'd so. A build states it in its `formats` file as the format
// `server-swap` (`format server-swap <writes> <reader>`, written by `nexus-server builds formats`); a build that states
// none was made before the swap, and is never swapped to (models/handover/Handover.tla Swappable, NoOrphanDriver).
// Kept apart from server/swap_record.h, which needs the supervisor, so that the builds library can state it.

#pragma once

#include <cstdint>

namespace nexus::server {

constexpr std::uint32_t kSwapRecordVersion = 2;  // native goal provenance on waiting, open and steered prompts
// The oldest swap record version this build's decoder reads. A build reads every version of a format from its oldest up
// to the one it writes (build_manifest.h Format), so a build that writes a later version keeps a reader for each older
// one; raising this is a format break, which takesSwap and the decoder then refuse alike.
constexpr std::uint32_t kSwapRecordOldest = 1;
// The one rule for which record versions a build reads, shared by the decoder (decodeSwapRecord) and the preflight
// that asks a target build to adopt a record (takesSwap, through the version the target states it writes).
constexpr bool readsSwapRecord(std::uint32_t version, std::uint32_t writes = kSwapRecordVersion,
                               std::uint32_t oldest = kSwapRecordOldest) {
    return oldest <= version && version <= writes;
}
constexpr const char* kSwapFormatName = "server-swap";

// The supervisor's side of the swap: a build that states supervise-swap at version 1 or later runs a supervisor
// (nexus-server supervise) that judges its child by the build the child reports, looks again just before it drains,
// and never kills a child that still serves when a drain passes its deadline (models/supervision/Supervision.tla
// NeverDrainsCurrent, SupNeverCutsWork). Install swaps only a server whose service manager job runs such a
// supervisor: an older one drains the swapped server as stale and then kills it with its work (the studio,
// 2026-11-30; models/Install.tla, witness swap-stale).
constexpr std::uint32_t kSuperviseSwapVersion = 1;
constexpr const char* kSuperviseSwapFormatName = "supervise-swap";

// Only an image that accepts this supervisor continuation may inherit the lock and watch.
constexpr std::uint32_t kSupervisorExecVersion = 1;
constexpr const char* kSupervisorExecFormat = "supervisor-exec";

} // namespace nexus::server
