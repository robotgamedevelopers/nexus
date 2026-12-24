// nexus application, layer A7: OwnedWorkLedger (nexus_own), PQ nexus_ssh, nexus_github, nexus_secrets, HostNovaBridge.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/registry_tool.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// The most HostProcessRunner keeps of each of a program's stdout and stderr; the rest is read and dropped.
inline constexpr std::size_t kHostRunnerMaxCapture = 4u * 1024u * 1024u;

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

enum class NovaBridgeFinishKind : std::uint8_t {
    GenericHelper = 0,
    RegistryConfig = 1,
    LocalConfigSidecar = 2,
    NovaExitPrefix = 3,
    McpSidecarStderrOnFail = 4,
};

struct NovaBridgePreparedCall {
    bool has_immediate = false;
    BrokerInfraResult immediate;

    NovaBridgeFinishKind finish_kind = NovaBridgeFinishKind::GenericHelper;
    std::string helper_name;
    std::string explicit_program_path;
    std::string working_directory;
    std::vector<std::string> argv_after_bin;
    // The same helper run once before it, in the same place, its answer dropped: a cairn store is opened before a note
    // is kept in it, as v1 opened it. Holds no secret.
    std::vector<std::string> first_argv;
    std::vector<std::string> clean_env;
    std::vector<std::pair<std::string, std::string>> secret_env;
    std::vector<std::string> net_tcp_ports;
    std::string stdin_data;
    // Asked on the worker just before the helper starts, never on the engine loop: "" to go on, else the refusal.
    std::function<std::string()> check_before_start;
    std::uint64_t timeout_seconds = 10800;

    std::string capability;
    std::string target;
    std::string action;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
    std::vector<std::string> key_names;
    NovaConfigPlan registry_plan;
};

// Whether a nova-fleet verb reads the fleet's record, and so is given the registry's password.
[[nodiscard]] bool fleet_reads_record(std::string_view verb) noexcept;
[[nodiscard]] bool is_spoof_cli_flag(std::string_view arg) noexcept;

[[nodiscard]] NovaBridgePreparedCall prepare_nova_bridge_call(
    const CallerContext& caller,
    std::string_view tool_name,
    const JsonValue& args,
    const PolicyEvaluator& policy,
    const BrokerDirectory& dir,
    const std::vector<std::string>& inherited_env,
    SecretRedactor* redactor = nullptr);

[[nodiscard]] BrokerInfraResult finish_nova_bridge_call(
    const NovaBridgePreparedCall& prepared,
    const CommandOutput& out);

// Host helper bridge: validates per-tool fields, word-by-word spoof flags, and v1 grants (`admin` or `fleet.run`),
// omits `--as` on helpers that reject it (`nova-roadmap`, `nova-cairn`, `nova-reserve`, `nova-config`), and uses a
// 10800 s default timeout with no upper cap. nexus_fleet's `secrets` (v1 076cbed36) are put in nova-fleet's environment,
// read as nexus_secrets exec reads them and registered with `redactor`; its output comes back with each as <NAME>.
BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env,
                                     SecretRedactor* redactor = nullptr);

// `text` with each value of `values` (name, value) replaced by <name>; overlapping occurrences are merged into one
// mark, <SECRETS> when they are of several values (replace_values_one_pass). v1's maskRun, with no fragment left.
std::string mask_handed_secrets(std::string text, const std::vector<std::pair<std::string, std::string>>& values);

// For a stream cut at kHostRunnerMaxCapture, once masked: drops (and wipes) the longest tail of `text` that is the
// start of one of the values (name, value), so the cut never leaves half a value to be shown unmasked.
void drop_cut_value_tail(std::string& text, const std::vector<std::pair<std::string, std::string>>& values);

}  // namespace nexus::app::broker
