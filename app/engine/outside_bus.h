// Outside nova-bus bridge runtime for UnifiedServerEngine (docs/design/nexus-2-nova-bus-bridge.md):
// - CLI helper mode `bus-deliver <socket>` invoked by `nova-bus hook --exec`
// - Supervised per-AI `nova-bus hook --as <ai>` listeners (installed Nexus.app on ~/.nexus-v2 only, or explicit test mock)
// - Off-loop `nova-config friend list --json` outside friend roster & inbox ownership (`bus_owner` / `no_sandbox`)
// - Crash-safe at-most-once outbound `nexus_bus_send` via `OutsideBridge` + `nova-bus send --as <ai>`
#pragma once

#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"
#include "app/bus/bridge.h"
#include "app/bus/bus.h"
#include "app/engine/async_jobs.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

struct AsyncMcpToolPlan;

// Explicit test-only seam for mock nova-bus / nova-sprint executables inside a test's scratch directory.
// Never populated from environment variables.
struct OutsideBusTestHelpers {
    std::string nova_bus_bin;
    std::string nova_sprint_bin;
    std::string bus_deliver_bin;
    std::string redis_addr;
    std::set<std::string> outside_peers;
    std::map<std::string, std::string> ai_inboxes;
    std::uint64_t send_deadline_s = 0;  // 0 -> bus::kNovaBusSendDeadlineS (15 s)
    std::uint64_t sprint_wake_s = 0;            // 0 -> 6 s
    std::uint64_t recovery_retry_init_ms = 0;   // 0 -> 1000 ms
    bool simulate_crash_after_sprint_wake = false;  // test fault: drop wake result before commit_sprint_claim
};

// Streaming helper invoked by `nova-bus hook --exec`: forwards stdin over `socket_path` and exits 0 iff `'K'` arrives.
int run_bus_deliver_cli(const std::string& socket_path);

// BusClaimGate (v1 src/server/bus_listener.h, models/SprintHook.tla): defers HOOK OK rehook while deliveries are refused.
class BusClaimGate {
public:
    enum class Claim { Run, Hold, HoldSaid };
    Claim claimed(bool refused) {
        if (!refused) {
            held_ = false;
            return Claim::Run;
        }
        if (held_) return Claim::Hold;
        held_ = true;
        return Claim::HoldSaid;
    }
    bool admitted() {
        const bool was = held_;
        held_ = false;
        return was;
    }
    bool held() const { return held_; }

private:
    bool held_ = false;
};

struct OutsideRosterSnapshot {
    std::set<std::string> outside_peers;            // lowercase outside friend names
    std::map<std::string, std::string> ai_inboxes;  // local AI name -> loopback Redis "127.0.0.1:<port>"
    bool loaded = false;
};

// Pure parser for `nova-config friend list --json` output (exposed for deterministic unit tests).
bool parse_outside_bus_roster_json(std::string_view json_text,
                                   const std::vector<std::string>& local_ais,
                                   const std::map<std::string, std::string>& local_harnesses_lower,
                                   std::string_view default_redis,
                                   OutsideRosterSnapshot& out,
                                   std::string& why);

class OutsideBusRuntime {
public:
    struct Config {
        std::string state_dir;
        std::string login_home;
        std::string nova_bin_dir;
        std::optional<OutsideBusTestHelpers> test_helpers;
        std::function<AsyncConnectionTag()> connection;
        std::function<bool()> live_allowed;
        std::function<std::uint64_t()> now_ms;
        std::function<std::uint64_t()> steady_ms;
        std::function<std::vector<std::string>()> local_ais;
        std::function<std::map<std::string, std::string>()> local_harnesses_lower;
        std::function<std::string(std::string_view)> service_secret;
        // Returns an off-loop blocking callable `bool(std::string& stdout_json, std::string& why)`, or empty if no registry.
        std::function<std::function<bool(std::string&, std::string&)>(std::string&)> prepare_registry_read;
        std::function<bool(const std::string& ai)> ensure_ai_session;
        std::function<std::string(const std::string& ai, std::uint64_t session_id)> wake_refusal;
        std::function<void(const std::string& line)> log;
    };

    OutsideBusRuntime(bus::BusEngine& bus,
                      bus::OutsideBridge& bridge,
                      std::shared_ptr<AsyncJobCoordinator> async_jobs,
                      Config cfg);
    ~OutsideBusRuntime();
    OutsideBusRuntime(const OutsideBusRuntime&) = delete;
    OutsideBusRuntime& operator=(const OutsideBusRuntime&) = delete;

    void start();
    void tick();
    void release_all();

    // Non-negative file descriptors (listen sockets, client sockets, hook stdout pipes) to wake the engine poll loop.
    std::vector<int> poll_fds() const;

    // Plans an off-loop `nexus_bus_send` if `tool_name == "nexus_bus_send"` targets an outside address (or needs an
    // outside-specific refusal). Returns std::nullopt for local Nexus AIs/tabs/timers or malformed schemas handled by bus_mcp.
    std::optional<AsyncMcpToolPlan> plan_outside_send(const broker::CallerContext& caller,
                                                      const std::string& tool_name,
                                                      const broker::JsonValue& args,
                                                      std::optional<broker::BrokerInfraResult>* immediate_out = nullptr);

    // Inspection helpers for deterministic engine tests.
    std::size_t active_hook_count() const;
    bool has_active_hook(const std::string& ai) const;
    std::uint64_t sprint_nag_count(const std::string& ai) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app::engine
