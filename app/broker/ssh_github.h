// nexus application, layer A7: OwnedWorkLedger (nexus_own), PQ nexus_ssh, nexus_github, nexus_secrets, HostNovaBridge.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/house.h"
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
    std::uint64_t at_ms = 0;
    std::uint64_t until_ms = 0;
    bool recorded = false;
};

class OwnedWorkLedger {
public:
    OwnedWorkLedger() = default;
    OwnedWorkLedger(const std::string& dir, const house::Disk& disk);
    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why,
                 std::uint64_t now_ms = 0, std::uint64_t until_ms = 0, bool explicit_declaration = false);
    bool release(const std::string& ai_name, const std::string& id, std::string& why, std::string* what = nullptr);
    bool set_ended(const std::string& ai, const std::string& session, std::uint64_t notice,
                   const std::vector<std::string>& lines, const std::vector<std::string>& later,
                   std::uint64_t next_turn);
    std::string ended_list(const std::string& ai) const;
    std::string release_ended(const std::string& ai, const std::string& id);
    std::vector<OwnedWorkItem> list(const std::string& ai_name) const;

    void link_ssh_job(const std::string& ai_name, const std::string& host, const std::string& job_id,
                      const std::string& own_id);
    bool take_ssh_job_own_id(const std::string& ai_name, const std::string& host, const std::string& job_id,
                             std::string& out_own_id);

private:
    mutable std::mutex mu_;
    struct Ended {
        std::uint64_t notice;
        std::vector<std::string> lines, later;
        std::uint64_t next_turn;
    };
    using Notices = std::map<std::string, std::map<std::string, Ended>>;
    Notices ended_;
    static void apply_notice(Notices& notices, const std::string& ai, const std::string& session, Ended item);
    static std::string apply_release(Notices& notices, const std::string& ai, const std::string& id);
    std::map<std::string, std::uint64_t> next_id_;
    house::Disk disk_;
    std::string journal_;
    bool ready_ = true;
    bool record(const house::Fields& fields, std::string& why);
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

BrokerInfraResult handle_own(const CallerContext& caller, const JsonValue& args, OwnedWorkLedger& ledger,
                             std::uint64_t now_ms = 0);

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

// Day-1 Cutover Host Bridge (`HostNovaBridge`): maps nexus_sprint, nexus_bus_*, nexus_cairn, nexus_config,
// nexus_registry, nexus_fleet, nexus_reserve, nexus_sandbox, nexus_roadmap, nexus_go_cache_clean, and nexus_tools
// to host nova-* binaries with server-pinned `--as <caller.ai_name>`.
BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env);

}  // namespace nexus::app::broker
