// Test-only seam. Not a method of McpServer: production callers have no fail-next-write.
#pragma once

#include "app/broker/mcp_server.h"

#include <string>

namespace nexus::app::broker {

void house_test_fail_next_write(McpServer& server, std::string problem);

}  // namespace nexus::app::broker
