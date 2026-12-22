// nexus core: bounded local endpoint connect (platform.h, connect_local).
#pragma once

#include "platform/platform.h"

namespace nexus::core::platform {

// Connects to a Listener with an optional monotonic wait ceiling (timeout_ms < 0 waits without a timeout limit, as
// connect_local does; 0 refuses with Code::busy at once when every Windows pipe instance is taken or a POSIX local
// socket queue is full).
Status connect_local_timeout(const std::string& name, int timeout_ms, Handle& out);

}  // namespace nexus::core::platform
