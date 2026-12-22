#pragma once

#include "jobs/jobs.h"

#include <cstdint>
#include <string>

namespace nexus::app::drivers {
class DriverSessionManager;
}
namespace nexus::app::bus {
class BusEngine;
}
namespace nexus::app::broker {
struct CallerContext;
}

namespace nexus::app::engine {

// Conversations, waiting mail and presence for nexus_own list. Says when a store is missing
// instead of inventing working rows or a presence.
jobs::OwnLedgerFacts own_ledger_facts(drivers::DriverSessionManager* drivers, bus::BusEngine* bus,
                                      const std::string& server_guid, const broker::CallerContext& caller,
                                      std::uint64_t now_ms);

}  // namespace nexus::app::engine
