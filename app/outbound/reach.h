// Whether a provider's sign-in host can be reached at all, and what a harness's own log says of the network, for a login
// refused in words that may be the network's (v1 drivers/rpc/nexus_rpc/reach.py probe and log_text). Nothing is sent: a
// TCP connection is opened and closed. Both block: a job's worker calls them, never the engine's loop.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace nexus::app::outbound {

inline constexpr std::uint64_t kReachMs = 3000;  // v1's 3 seconds, all in

// Empty when a connection to `host` opens within `budget_ms`; else the network's cause in a few words. The name's
// lookup is the system's and takes what it takes: the caller bounds the whole.
std::string unreachable_cause(const std::string& host, std::uint16_t port, std::uint64_t budget_ms,
                              const std::atomic<bool>& cancel);

// The end (16 KiB) of each regular file in `dir` written at or after `since_ms` (Unix milliseconds), joined. No link is
// followed.
std::string recent_log_text(const std::string& dir, std::uint64_t since_ms);

}  // namespace nexus::app::outbound
