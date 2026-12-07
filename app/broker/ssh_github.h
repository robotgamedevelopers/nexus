// nexus application, layer A7: OwnedWorkLedger (nexus_own) + PQ nexus_ssh, nexus_github, and nexus_secrets handlers.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

struct OwnedWorkItem {
    std::string id;
    std::string ai_name;
    std::string what;
    std::string until;
    std::string how_to_stop;
};

class OwnedWorkLedger {
public:
    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why);
    bool release(const std::string& ai_name, const std::string& id, std::string& why);
    std::vector<OwnedWorkItem> list(const std::string& ai_name) const;

    void link_ssh_job(const std::string& ai_name, const std::string& host, const std::string& job_id,
                      const std::string& own_id);
    bool take_ssh_job_own_id(const std::string& ai_name, const std::string& host, const std::string& job_id,
                             std::string& out_own_id);

private:
    mutable std::mutex mu_;
    std::uint64_t next_id_ = 0;
    std::vector<OwnedWorkItem> items_;
    std::map<std::string, std::string> ssh_jobs_;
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

BrokerInfraResult handle_own(const CallerContext& caller, const JsonValue& args, OwnedWorkLedger& ledger);

BrokerInfraResult handle_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                             const BrokerDirectory& dir, ProcessRunner& runner, OwnedWorkLedger& ledger,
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

}  // namespace nexus::app::broker
