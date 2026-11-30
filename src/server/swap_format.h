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

} // namespace nexus::server
