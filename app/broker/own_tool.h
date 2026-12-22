#pragma once

#include "app/broker/ssh_github.h"

namespace nexus::app::broker {

// nexus_own answered from a store that outlives this process. Null on BrokerConfig keeps the
// in-memory ledger on McpServer.
class OwnPort {
public:
    virtual ~OwnPort() = default;
    virtual BrokerInfraResult call(const CallerContext& caller, const JsonValue& args) = 0;
};

}  // namespace nexus::app::broker
