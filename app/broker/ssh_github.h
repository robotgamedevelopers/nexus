// nexus application, layer A7: OwnedWorkLedger (nexus_own), PQ nexus_ssh, nexus_github, nexus_secrets, HostNovaBridge.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

class HostProcessRunner final : public ProcessRunner {
public:
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) override;
};

struct OwnedWorkItem {
    std::string id;
    std::string ai_name;
    std::string what;
    std::string until;
    std::string how_to_stop;
};

// A7 runs standalone with a memory ledger. The unified engine supplies its
// persistent A6 ledger through this interface, without a broker -> jobs link.
class WorkLedger {
public:
    virtual ~WorkLedger() = default;
    virtual bool declare(const std::string& owner, const std::string& what, const std::string& until,
                         const std::string& stop, std::string& id, std::string& why) = 0;
    virtual bool release(const std::string& owner, const std::string& id, std::string& why) = 0;
    virtual std::vector<OwnedWorkItem> list(const std::string& owner) const = 0;
    // No observed job ID. Separate calls may be different jobs, even on the same host.
    virtual bool unconfirmed(const std::string& owner, const std::string& host,
                             std::string& id, std::string& why) {
        return declare(owner, "unconfirmed job on " + host, "+2h",
                       "check status on " + host + " before releasing", id, why);
    }
    // A repeated start returns the same declaration. A repeated finish succeeds with an empty ID.
    virtual bool started(const std::string& owner, const std::string& host, const std::string& job,
                         std::string& id, std::string& why) = 0;
    virtual bool finished(const std::string& owner, const std::string& host, const std::string& job,
                          std::string& id, std::string& why) = 0;
};

class OwnedWorkLedger final : public WorkLedger {
public:
    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why) override;
    bool release(const std::string& ai_name, const std::string& id, std::string& why) override;
    std::vector<OwnedWorkItem> list(const std::string& ai_name) const override;
    bool started(const std::string& owner, const std::string& host, const std::string& job,
                 std::string& id, std::string& why) override;
    bool finished(const std::string& owner, const std::string& host, const std::string& job,
                  std::string& id, std::string& why) override;

private:
    struct Row {
        OwnedWorkItem item;
        std::string host, job;
    };
    mutable std::mutex mu_;
    std::uint64_t next_id_ = 0;
    std::vector<Row> items_;
};

struct BrokerInfraResult {
    bool ok = false;
    bool refused = false;
    std::string text;
    std::string capability;
    std::string target;
    std::string action;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
    std::vector<std::string> key_names;
};

BrokerInfraResult handle_own(const CallerContext& caller, const JsonValue& args, WorkLedger& ledger);

BrokerInfraResult handle_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                             const BrokerDirectory& dir, ProcessRunner& runner, WorkLedger& ledger,
                             const std::vector<std::string>& inherited_env);

BrokerInfraResult handle_github(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir, ProcessRunner& runner,
                                const std::vector<std::string>& inherited_env);

BrokerInfraResult handle_secrets(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner,
                                 const std::vector<std::string>& inherited_env,
                                 VaultPromptHost* vault_prompt = nullptr, VaultSecretStore* vault_store = nullptr,
                                 SecretRedactor* redactor = nullptr);

BrokerInfraResult handle_session_open(const CallerContext& caller, const JsonValue& args,
                                      const PolicyEvaluator& policy, SessionManagerHost* session_host);

// Day-1 Cutover Host Bridge (`HostNovaBridge`): maps nexus_sprint, nexus_bus_*, nexus_cairn, nexus_config,
// nexus_registry, nexus_fleet, nexus_reserve, nexus_sandbox, nexus_roadmap, nexus_go_cache_clean, and nexus_tools
// to host nova-* binaries with server-pinned `--as <caller.ai_name>`.
BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env);

}  // namespace nexus::app::broker
