// What the engine keeps of Claude's renewals, and of the looks at any account's usage: shared by the engine's own files
// alone (claude_renewals_engine.cpp, vendor_usage_engine.cpp).
#pragma once

#include "app/engine/claude_renewals.h"
#include "app/engine/claude_renewer.h"
#include "app/engine/claude_usage.h"
#include "app/engine/vendor_usage.h"
#include "nexus/vault/types.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

// A renewal that is out: written by its worker, read by the loop.
struct RenewalOut {
    std::atomic<std::uint64_t> sending_ms{0};  // since when its journal is being written or its request is out (steady_ms)
    std::atomic<bool> over{false};     // nothing of it is left to do on the disk
};

struct ClaudeRenewalDesk {
    std::shared_ptr<std::atomic<int>> saving = std::make_shared<std::atomic<int>>(0);  // finished sign-ins
    std::atomic<bool> stopping{false};  // told to every run and lookup: it ends their connecting, never an exchange
    std::vector<std::shared_ptr<RenewalOut>> out;
    ClaudeRenewals book;
    std::shared_ptr<TokenEndpoint> endpoint;  // the runs' own: each holds it to its end
    ClaudeUsageAsks asks;  // every provider's
    std::shared_ptr<UsageEndpoint> usage;
    std::shared_ptr<CloudCodeEndpoint> cloud;
    std::uint64_t looked_ms = 0;
    std::map<std::string, std::deque<std::pair<vault::SecretBytes, vault::SecretBytes>>> hidden;  // by vault name
};

}  // namespace nexus::app::engine
