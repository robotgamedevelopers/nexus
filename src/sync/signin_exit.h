#pragma once

namespace nexus::sync {

// A local setup problem and an inconclusive provider reply can both end the check.
inline constexpr char kMuseUnavailable[] = "Could not verify Muse sign-in. Try again later.";
inline constexpr char kMuseStartFresh[] = "Could not verify Muse sign-in again. Choose Sign In to start fresh.";

} // namespace nexus::sync
