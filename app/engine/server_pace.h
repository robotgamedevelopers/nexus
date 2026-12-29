// How long the server child waits for a message before it looks at its drivers again (audit 03-window M1: it looked
// only when a message came, so a reply reached the window on the parent's one-second heartbeat). v1's server wakes on
// a driver's output itself (src/server/server.cpp's poll set).
#pragma once

#include "core/platform/platform.h"

#include <cstdint>
#include <vector>

namespace nexus::app::engine {

// While a turn runs, a harness's words are pushed within this of their coming.
inline constexpr int kDriversAtWorkWaitMs = 4;
// With no turn, no child agent and nothing queued: a wake or a mail still starts a turn soon.
inline constexpr int kDriversQuietWaitMs = 50;

inline constexpr int server_wait_ms(bool drivers_at_work) {
    return drivers_at_work ? kDriversAtWorkWaitMs : kDriversQuietWaitMs;
}

// Returns when `connection`, or one of `sockets`, has something to read (or has ended), or after `timeout_ms`: false
// only when it is known that nothing came.
bool wait_for_message(const core::platform::Handle& connection, int timeout_ms,
                      const std::vector<std::intptr_t>& sockets = {});

}  // namespace nexus::app::engine
