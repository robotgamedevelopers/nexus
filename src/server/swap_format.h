// The swap's format (docs/builds.md, "The swap"): the version of the swap record a server writes when it execs a build
// in place of itself, and reads when it is exec'd so. A build states it in its `formats` file as the format
// `server-swap` (`format server-swap <writes> <reader>`, written by `nexus-server builds formats`); a build that states
// none was made before the swap, and is never swapped to (models/handover/Handover.tla Swappable, NoOrphanDriver).
// Kept apart from server/swap_record.h, which needs the supervisor, so that the builds library can state it.

#pragma once

#include <cstdint>

namespace nexus::server {

// Version 2 adds each supervisor's driver-line (the drivers-file line its driver alive was started on); a version 1
// record reads with that line empty (an adopted driver of no known harness: Drivers::adoptedHarness).
constexpr std::uint32_t kSwapRecordVersion = 2;
// The oldest swap record version this build's decoder reads, and writes. A build reads every version of a format from
// its oldest up to the one it writes (build_manifest.h Format), so a build that writes a later version keeps a reader for
// each older one; and it writes down to the version a target states (swapRecordVersionFor), so a swap to an older build
// (a rollback) still hands its drivers over: what the older version cannot carry (a driver's line) is left out, and
// the older build judges that driver as it always did. Raising this is a format break, which takesSwap and the decoder
// then refuse alike.
constexpr std::uint32_t kSwapRecordOldest = 1;
// The one rule for which record versions a build reads, shared by the decoder (decodeSwapRecord) and the preflight
// that asks a target build to adopt a record (takesSwap, through the version the target states it writes).
constexpr bool readsSwapRecord(std::uint32_t version, std::uint32_t writes = kSwapRecordVersion,
                               std::uint32_t oldest = kSwapRecordOldest) {
    return oldest <= version && version <= writes;
}
constexpr const char* kSwapFormatName = "server-swap";
// The version of the record a swap to a target that states server-swap at targetWrites is written in: the latest both
// read, the target's own or this build's; 0 when none is (the target is never swapped to: takesSwap).
constexpr std::uint32_t swapRecordVersionFor(std::uint32_t targetWrites) {
    const std::uint32_t v = targetWrites < kSwapRecordVersion ? targetWrites : kSwapRecordVersion;
    return readsSwapRecord(v) ? v : 0;
}

// The supervisor's side of the swap: a build that states supervise-swap at version 1 or later runs a supervisor
// (nexus-server supervise) that judges its child by the build the child reports, looks again just before it drains,
// and never kills a child that still serves when a drain passes its deadline (models/supervision/Supervision.tla
// NeverDrainsCurrent, SupNeverCutsWork). Install swaps only a server whose service manager job runs such a
// supervisor: an older one drains the swapped server as stale and then kills it with its work (the studio,
// 2026-11-30; models/Install.tla, witness swap-stale).
constexpr std::uint32_t kSuperviseSwapVersion = 1;
constexpr const char* kSuperviseSwapFormatName = "supervise-swap";

} // namespace nexus::server
