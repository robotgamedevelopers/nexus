// nexus application, layer A7: OwnedWorkLedger (nexus_own), PQ nexus_ssh, nexus_github, nexus_secrets, HostNovaBridge.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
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

// The private staging folder of one nexus_ssh copy and the checked local file it comes from or goes to; removed when
// the last holder lets go (row 1.12).
struct ScpStage;

// v1.0.80's own timeoutSeconds (drivers/rpc/nexus_rpc/served.py): any length, no ceiling. A deadline past FOREVER
// (about 68 years) is the same as none and is never an error. nexus_ssh run and wait give ssh JOB_SLACK more seconds
// than the call waits (broker_tools.py JOB_SLACK), so timeoutSeconds 0 ("only look") still has a bounded process.
inline constexpr std::int64_t kBrokerForeverSeconds = 2147483647;
inline constexpr std::int64_t kSshJobSlackSeconds = 60;
inline constexpr std::int64_t kSshJobDefaultSeconds = 150;
inline constexpr std::int64_t kSshCopyDefaultSeconds = 600;
inline constexpr std::int64_t kGithubDefaultSeconds = 600;

// One nexus_ssh or nexus_github call, checked and planned before anything runs (row 1.12). Not ready: `refusal` is
// the whole answer. Ready: `spec` is the program the broker runs for the caller (its environment holds no secret),
// `secret_env` the secrets put in its environment after the plan (environment name, vault name), never in argv,
// and the rest is what finish_ssh / finish_github need once it has run. The identity is the caller's, which the
// transport bound; nothing in the arguments chooses it.
struct BrokerRunPlan {
    bool ready = false;
    BrokerInfraResult refusal;
    std::string tool;
    CommandSpec spec;
    std::vector<std::pair<std::string, std::string>> secret_env;
    // The process's own bound in ms: never 0 for these tools (a value past FOREVER is clamped to it).
    std::uint64_t timeout_ms = 0;
    // The seconds the call asked for, or its default: the number its timed-out words name.
    std::int64_t timeout_seconds = 0;
    std::string action, target, capability, what, ssh_command, ssh_job;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
    std::vector<std::string> key_names;
    std::shared_ptr<ScpStage> stage;
    // The broker's own run (the engine's BrokerOwned mode): what its wall grants besides its scratch directory,
    // the read-only broker directories and the TCP ports the program needs. Never anything of the caller's seat.
    std::vector<std::string> grant_read_dirs;
    std::vector<std::string> grant_net_tcp;
    // A copy planned to stage in the run's scratch directory (its working directory): scp names the relative
    // kScratchCopyFile, filled by stage_copy_into before the run and read by commit_copy_from after it.
    bool copy_in_scratch = false;
    // Part 5: the caller's login key, <login_key_root>/<login_key_name>, read off the loop by the runner's worker and
    // given to the run's ssh-agent on its standard input. Empty: no agent.
    // Part 6: a copy_to's remote path when its run makes a missing folder (copy_to_making_folder); else empty.
    std::string ssh_remote;
    std::string login_key_root;
    std::string login_key_name;
};

inline constexpr const char* kScratchCopyFile = "payload";

// Part 5 (row 1.12): v1's own login key for the caller (<ai_login_key_dir>/<ai>-pq, v1 policy/ai_login.py
// pq_key_path), served by an ssh-agent of the run's own. ssh names the agent through SSH_AUTH_SOCK. The socket is
// named relative to the run's working directory (its scratch directory), so no path length limit of a unix socket
// is ever met however deep the state directory lies.
inline constexpr const char* kRunAgentEnv = "SSH_AUTH_SOCK";
inline constexpr const char* kRunAgentOuterScript =
    "inner=$1; shift; exec /usr/bin/ssh-agent -a agent.sock /bin/sh -c \"$inner\" nexus-ssh \"$@\"";
inline constexpr const char* kRunAgentInnerScript =
    "/usr/bin/ssh-add -q - >/dev/null || { /usr/bin/ssh-agent -k >/dev/null 2>&1; "
    "echo 'nexus_ssh: the login key could not be loaded into the run agent' >&2; exit 255; }; "
    "\"$@\" </dev/null; rc=$?; /usr/bin/ssh-agent -k >/dev/null 2>&1; exit $rc";

// Part 6: a copy_to whose remote folder is missing (v1 _call: scp said "No such file or directory") makes it with
// `mkdir -p` over the same ssh options and copies once more, in the same run. A folder that cannot be made is said on
// the first line kCopyFolderFailed, then what mkdir said.
inline constexpr const char* kCopyFolderFailed = "nexus-copy-folder-not-made";
// v1 remote_folder: the folder `remote` puts the file in ("" for none to make).
std::string copy_remote_folder(const std::string& remote);
// `scp` as a shell that runs it, and on a missing folder `mkdir_argv` and `scp` once more.
CommandSpec copy_to_making_folder(CommandSpec scp, const std::vector<std::string>& mkdir_argv);

// v1 AI_LOGIN_NAME ([a-z][a-z0-9-]{0,62}).
bool valid_ai_login_name(std::string_view ai);

// `inner` (ssh or scp) wrapped to run under the run's own ssh-agent (kRunAgentOuterScript, kRunAgentInnerScript).
CommandSpec ssh_agent_run(CommandSpec inner);

// copy_to: the checked local file, copied into <scratch_dir>/payload through descriptors (confined_io.h). copy_from:
// <scratch_dir>/payload written into the checked local place the same way. Run off the loop (the runner's worker),
// once the scratch directory exists and, for copy_from, once scp has exited 0. False: why says why.
bool stage_copy_into(const BrokerRunPlan& plan, const std::string& scratch_dir, std::string& why);
bool commit_copy_from(const BrokerRunPlan& plan, const std::string& scratch_dir, std::string& why);

// The registry read nexus_ssh makes before it plans (row 1.12 part 4; v1 fleet_rows): `nova-config machine list
// --json`, run as nexus_registry runs nova-config (the caller its NOVA_ACTOR, the registry's address and password
// from the engine's environment), with nova-config's default time. Nothing runs here. False: why says why.
bool fleet_registry_read_spec(const CallerContext& caller, const BrokerDirectory& dir,
                              const std::vector<std::string>& inherited_env, CommandSpec& spec, int& timeout_seconds,
                              std::string& why);

// What the broker does with a plan's finished run: called once, on the broker's owner thread.
using BrokerRunDone = std::function<void(const CommandOutput&)>;

// `supported_key_types` are the ssh key types the host's ssh knows (`ssh -Q key`); empty takes the fallback set
// select_ssh_key_algorithms gives. Nothing here runs a program.
// copy_in_scratch: stage a copy in the run's scratch directory (the walled broker run) rather than in a private
// /tmp folder made now (the synchronous path).
BrokerRunPlan plan_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                       const BrokerDirectory& dir, const std::vector<std::string>& inherited_env,
                       const std::set<std::string>& supported_key_types, bool copy_in_scratch = false);
BrokerInfraResult finish_ssh(const CallerContext& caller, const BrokerRunPlan& plan, const CommandOutput& out,
                             OwnedWorkLedger& ledger);
BrokerRunPlan plan_github(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                          const BrokerDirectory& dir, const std::vector<std::string>& inherited_env);
BrokerInfraResult finish_github(const BrokerRunPlan& plan, const CommandOutput& out);

// The gh the broker runs: dir.github_program when set, else the first of /opt/homebrew/bin/gh, /usr/local/bin/gh and
// /usr/bin/gh that is a regular file (v1: the server login's gh, else /opt/homebrew/bin/gh), else /usr/bin/gh.
std::string resolve_github_program(const BrokerDirectory& dir);

// The words a call that ran out of its own time gets (v1.0.80 broker_tools.py timed_out_words).
std::string broker_timed_out_words(const std::string& what, std::int64_t seconds);

// The synchronous path (a ProcessRunner, as the standalone broker and the tests use): plan, run, finish. Secrets in
// a plan's secret_env are not looked up here: only the engine's walled path injects them.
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

// Day-1 Cutover Host Bridge (`HostNovaBridge`): maps nexus_sprint, nexus_bus_*, nexus_cairn, nexus_config,
// nexus_registry, nexus_fleet, nexus_reserve, nexus_sandbox, nexus_roadmap, nexus_go_cache_clean, and nexus_tools
// to host nova-* binaries with server-pinned `--as <caller.ai_name>`.
BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env);

}  // namespace nexus::app::broker
