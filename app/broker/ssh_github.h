// nexus application, layer A7: OwnedWorkLedger (nexus_own), PQ nexus_ssh, nexus_github, nexus_secrets, HostNovaBridge.
#pragma once

#include <cstdint>
#include <map>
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
    std::int64_t declared_unix = 0;  // 0: not known (the in-memory ledger keeps no clock)
    std::int64_t until_unix = 0;     // 0: no until, or not known
    bool past_until = false;
    // release: it was released already (v1 answers so, not as an error); in the in-memory ledger, a released one.
    bool was_released = false;
};

// A notice of ended work not yet confirmed received by a driver of the AI's (v1 Hub::ledgerAsk "list"): its id, the
// conversation it is for, and its lines (each one process: "zsh (pid 102): ...").
struct EndedWorkNotice {
    std::uint64_t id = 0;
    std::string conversation;
    std::vector<std::string> lines;
};

// Where nexus_own's ledger is kept. The engine binds its durable A6 ledger and ended-work tracker here
// (app/engine/jobs_store.h A6OwnedWorkHost), so declarations last across restarts and swaps, and what the engine
// declares itself (a sprint card's reserve, an ssh job) shows in nexus_own list. Unbound, the broker keeps an
// in-memory ledger of its own, with no ended work. Every call is for the calling AI only.
class OwnedWorkHost {
public:
    virtual ~OwnedWorkHost() = default;
    // why: the AI's words for a refusal (v1 Hub::ledgerAsk texts). Ids are each AI's own, own-1 up, never reused.
    virtual bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                         const std::string& how_to_stop, OwnedWorkItem& out, std::string& why) = 0;
    virtual bool release(const std::string& ai_name, const std::string& id, OwnedWorkItem& released,
                         std::string& why) = 0;
    virtual std::vector<OwnedWorkItem> list(const std::string& ai_name) = 0;
    virtual std::vector<EndedWorkNotice> ended_work(const std::string& ai_name) = 0;
    // Each notice ended-work-<notice_id> of the AI's that waits, released, with the lines it carried; empty: none.
    virtual std::vector<EndedWorkNotice> release_ended_work(const std::string& ai_name, std::uint64_t notice_id,
                                                            std::string& why) = 0;
    // How the AI's presence reads, for list's last line ("on duty"; nexus_duty's, where the engine has it).
    virtual std::string presence_line(const std::string& ai_name) {
        (void)ai_name;
        return "on duty";
    }
};

class OwnedWorkLedger {
public:
    // Binds the engine's durable ledger (nullptr: back to the in-memory one). Not while calls are in flight.
    void bind(OwnedWorkHost* host) { host_ = host; }
    bool bound() const { return host_ != nullptr; }

    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why);
    bool declare_item(const std::string& ai_name, const std::string& what, const std::string& until,
                      const std::string& how_to_stop, OwnedWorkItem& out, std::string& why);
    bool release(const std::string& ai_name, const std::string& id, std::string& why);
    bool release_item(const std::string& ai_name, const std::string& id, OwnedWorkItem& released, std::string& why);
    std::vector<OwnedWorkItem> list(const std::string& ai_name) const;
    std::vector<EndedWorkNotice> ended_work(const std::string& ai_name) const;
    std::vector<EndedWorkNotice> release_ended_work(const std::string& ai_name, std::uint64_t notice_id,
                                                    std::string& why);
    std::string presence_line(const std::string& ai_name) const;

    void link_ssh_job(const std::string& ai_name, const std::string& host, const std::string& job_id,
                      const std::string& own_id);
    bool take_ssh_job_own_id(const std::string& ai_name, const std::string& host, const std::string& job_id,
                             std::string& out_own_id);

private:
    OwnedWorkHost* host_ = nullptr;
    mutable std::mutex mu_;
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

// Day-1 Cutover Host Bridge (`HostNovaBridge`): maps nexus_sprint, nexus_bus_*, nexus_cairn, nexus_config,
// nexus_registry, nexus_fleet, nexus_reserve, nexus_sandbox, nexus_roadmap, nexus_go_cache_clean, and nexus_tools
// to host nova-* binaries with server-pinned `--as <caller.ai_name>`.
BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env);

}  // namespace nexus::app::broker
