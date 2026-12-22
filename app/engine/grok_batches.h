#pragma once

#include "app/broker/traits.h"
#include "app/drivers/grok_batch.h"
#include "app/drivers/sessions.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace nexus::app::engine {

// One walled Grok worker host per live parent session. The broker's child-batch lookup
// returns the runner; tick and a waiting RPC pump it. Wall fds stay open until the slot dies.
class GrokBatchRegistry {
public:
    GrokBatchRegistry(drivers::DriverSessionManager& drivers, drivers::ProcessHost& host);
    ~GrokBatchRegistry();

    GrokBatchRegistry(const GrokBatchRegistry&) = delete;
    GrokBatchRegistry& operator=(const GrokBatchRegistry&) = delete;

    drivers::grok_batch::GrokBatchRunner* lookup(const broker::CallerContext& caller);
    void pump();

private:
    struct Slot {
        std::vector<int> preserve_fds;
        std::unique_ptr<drivers::grok_batch::ProcessGrokWorkerHost> host;
        std::unique_ptr<drivers::grok_batch::GrokBatchRunner> runner;
        ~Slot();
    };

    Slot* ensure(const drivers::SessionSnapshot& snap);

    drivers::DriverSessionManager& drivers_;
    drivers::ProcessHost& proc_;
    std::unordered_map<std::string, std::unique_ptr<Slot>> slots_;
};

}  // namespace nexus::app::engine
