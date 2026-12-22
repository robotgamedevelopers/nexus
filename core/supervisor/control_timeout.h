// nexus core: bounded request to the running daemon's control channel (supervisor.h, control_request).
#pragma once

#include "supervisor/supervisor.h"

namespace nexus::core::supervisor {

inline constexpr int kControlStatusTimeoutMs = 3000;
inline constexpr int kControlDefaultTimeoutMs = 60000;

Status control_request_timeout(const std::string& root, const std::string& request, std::string& reply, int timeout_ms);

}  // namespace nexus::core::supervisor
