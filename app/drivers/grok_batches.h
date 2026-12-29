#pragma once

// A Grok session's child batch in the session manager (grok_batch.h has the state, the ledger and a worker's
// conversation): v1's drivers/rpc/nexus_rpc/driver.py grok_batch(), its bind at each host's start and its ends.
//
// The runner lives as long as the session. Its workers are the driver's: they use the child connection the driver's
// start made, so they end with it, each told why. Two differences from v1, whose batch had a driver process of its own
// where this one shares the engine's loop: workers start a few at each poll, not all in the submit's call
// (ProcessGrokWorkerHost::kStartsPerPump), and what one poll changes is saved once, before any of it is answered or
// shown (GrokBatchRunner::hold).

#include "grok_batch.h"
#include "protocol.h"

#include <cstdint>
#include <string>

namespace nexus::app::drivers {

struct GrokBatch {
    GrokBatch(unsigned max_subagents, grok_batch::ProcessGrokWorkerHost::Spawn spawn, grok_batch::GrokBatchRunner::Sweep sweep);

    double seconds = 0.0;             // the polls' time, never back
    std::uint64_t driver = 0;         // the driver its workers belong to (Runtime::driver_number)
    std::string conversation;         // whose ledger it is bound to
    bool changed = false;             // what runs has changed since it was last counted
    proto::ChildAgents own;           // the children Grok started itself, as its driver last reported them
    grok_batch::ProcessGrokWorkerHost host;
    grok_batch::GrokBatchRunner runner;

    // Grok's own children and then the batch's, as v1 reports them together (driver.py child_agents).
    proto::ChildAgents together() const;
};

}  // namespace nexus::app::drivers
