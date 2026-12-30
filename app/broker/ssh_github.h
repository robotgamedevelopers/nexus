// nexus application, layer A7: OwnedWorkLedger (nexus_own), PQ nexus_ssh, nexus_github, nexus_secrets, HostNovaBridge.
#pragma once

#include <atomic>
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
    std::string until;       // a UTC time from a host that keeps the clock; else as it was given
    std::string how_to_stop;
    std::string declared{};  // a UTC time, from such a host
    bool past_until = false;
};

// The vault secret that holds `ai`'s GitHub token, as v1.0.80's nexus-config/credentials.json names it (docs/policy.md): the
// login of the AI's own entry ("ais".<ai>."github"), else of the default's ("default"."github"), and that login's
// "secret". With no such file, or one that names no login, it stays `name` as given. The file holds names, never a value;
// its other parts (ssh identities, repository grants) are not read here, as v1's nexus_github read none of it.
// False: `why` (not the server's own file, not JSON, or a login that is not defined).
bool read_github_secret_name(const std::string& path, const std::string& ai, std::string& name, std::string& why);

// Where the server keeps what its AIs declared, over a restart (the engine: app/engine/jobs_store.h StoredOwnedWork). `why`
// is a sentence for the AI.
class OwnedWorkHost {
public:
    virtual ~OwnedWorkHost() = default;
    // `session`: the conversation that declares it, 0 when the call names none.
    virtual bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                         const std::string& how_to_stop, std::string& out_id, std::string& why,
                         std::uint64_t session) = 0;
    // The same for a nexus_ssh job: `what` and `how_to_stop` are its words, `host` and `job` what the sweep asks by.
    virtual bool declare_ssh_job(const std::string& ai_name, const std::string& what, const std::string& how_to_stop,
                                 const std::string& host, const std::string& job, std::string& out_id,
                                 std::string& why, std::uint64_t session) = 0;
    virtual bool release(const std::string& ai_name, const std::string& id, std::string& why) = 0;
    virtual std::vector<OwnedWorkItem> list(const std::string& ai_name) = 0;
};

// nexus_own's ledger: the host's, or with none this object's own, in memory only (a broker with no server around it).
class OwnedWorkLedger {
public:
    void set_host(OwnedWorkHost* host) { host_ = host; }
    // `job`: the machine and the id of the nexus_ssh job this is, null for what the AI declares itself.
    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why,
                 std::uint64_t session = 0, const std::pair<std::string, std::string>* job = nullptr);
    bool release(const std::string& ai_name, const std::string& id, std::string& why);
    std::vector<OwnedWorkItem> list(const std::string& ai_name) const;

    void link_ssh_job(const std::string& ai_name, const std::string& host, const std::string& job_id,
                      const std::string& own_id);
    bool take_ssh_job_own_id(const std::string& ai_name, const std::string& host, const std::string& job_id,
                             std::string& out_own_id);

private:
    OwnedWorkHost* host_ = nullptr;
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
    // What the audit record says of a call that did not succeed, in place of `text` (nexus_secrets exec: never its output).
    std::string audit_reason = {};
    bool audit_refused = false;     // answered as text, no tool error, yet a refusal to whoever reads the audit
};

// Each item as nexus_own list and the return summary say it (ledger_view.h owned_line).
std::vector<std::string> owned_lines(const std::vector<OwnedWorkItem>& items);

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
    // nexus_secrets exec, the admin's own command: run as its driver is, in no wall of the broker's (v1 tools/secrets
    // store_exec.go; the exec_wall.go wall is for an AI that is not the admin, and v2 gives none of those exec).
    bool as_admin = false;
    // Files the program reads a secret from, in the run's scratch directory for the run alone (the engine's
    // WalledRunRequest::BrokerSecretFile): the value of the vault's `vault_name` between `before` and `after`, `name` in what
    // is redacted. No vault name: a file of `before` alone.
    struct SecretFile {
        std::string file, name, vault_name, before, after;
    };
    std::vector<SecretFile> secret_files;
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
    // Part 6: a copy_to's remote path when its run makes a missing folder (copy_to_making_folder); else empty.
    std::string ssh_remote;
    // Part 5: the caller's login key, <login_key_root>/<login_key_name>, read off the loop by the runner's worker and
    // given to ssh as the inherited key file kBrokerKeyFileToken stands for. Empty: no key (IdentityFile=none).
    std::string login_key_root;
    std::string login_key_else_root;  // the admin's: where the key is when it is not in the first (BrokerDirectory::admin_login_key_dir)
    std::string login_key_name;
    // Row 1.19, action login (ssh_login.h): what is checked and put in the run's scratch directory first, off the loop
    // on the runner's worker (a name lookup, known_hosts, the file for standard input). False: nothing is run, and
    // `refused_before` holds the words for the AI.
    std::function<bool(const std::string& scratch_dir, const std::atomic<bool>& cancel)> before_run;
    // nexus_ssh run, the server's: puts its job on the caller's ledger, once (ssh_job_keeper). Called on the loop by whoever
    // finds that nobody will read the answer that names it.
    std::function<void()> keep_job;
    std::shared_ptr<std::string> refused_before;
};

inline constexpr const char* kScratchCopyFile = "payload";
// A copy_to's staged file keeps its own name (scp gives a remote folder's file the name it is given here) and its mode,
// in a folder of its own in the scratch directory.
inline constexpr const char* kScratchCopyDir = "copy";

// Part 5 (row 1.12): v1's own login key for the caller (<ai_login_key_dir>/<ai>-pq, v1 policy/ai_login.py
// pq_key_path), given to ssh as a key file it inherits: `IdentityFile=<kBrokerKeyFileToken>` in the plan, which the
// key shell (kBrokerKeyScript) turns into the run's key file (on Linux /proc/<the shell>/fd/<n>, a sealed 0600 memfd;
// elsewhere a 0600 file in the run's scratch directory) once the runner holds the key, read on its worker.
// IdentitiesOnly=yes, IdentityAgent=none.
// (kBrokerKeyFileToken is in policy.h, which verify_pq_ssh_argv checks it with.)
// The wrapper that puts the key file in place of the token, at every IdentityFile= that names it (a copy that makes its
// folder is one script argument with three): a shell that holds the run's key descriptor and runs ssh
// or scp (never exec, so the descriptor stays open while they read it; ssh itself closes every inherited descriptor
// above 2 on start, so it opens the key again as /proc/<this shell>/fd/<n>). Elsewhere the key is the quoted scratch
// file the runner names.
inline constexpr const char* kBrokerKeyScript =
    "t=IdentityFile=$1; shift; "
    "if [ -n \"${NEXUS_BROKER_KEY_FD-}\" ]; then k=/proc/$$/fd/$NEXUS_BROKER_KEY_FD; else k=${NEXUS_BROKER_KEY_FILE-}; fi; "
    "[ -n \"$k\" ] || { echo 'nexus_ssh: the run has no key file' >&2; exit 255; }; "
    "k=IdentityFile=$k; "
    "for a do shift; r=; while case $a in *\"$t\"*) ;; *) false;; esac; do r=$r${a%%\"$t\"*}$k; a=${a#*\"$t\"}; done; "
    "set -- \"$@\" \"$r$a\"; done; "
    "\"$@\"";

// `inner` (ssh or scp, or the copy shell) run by kBrokerKeyScript.
CommandSpec with_broker_key(CommandSpec inner);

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


// copy_to: the checked local file, copied into <scratch_dir>/copy/<its name> through descriptors (confined_io.h). copy_from:
// <scratch_dir>/payload written into the checked local place the same way. Run off the loop (the runner's worker),
// once the scratch directory exists and, for copy_from, once scp has exited 0. False: why says why.
// `cancel` ends either.
bool stage_copy_into(const BrokerRunPlan& plan, const std::string& scratch_dir, std::string& why,
                     const std::atomic<bool>* cancel = nullptr);
bool commit_copy_from(const BrokerRunPlan& plan, const std::string& scratch_dir, std::string& why,
                      const std::atomic<bool>* cancel = nullptr);

// The registry read nexus_ssh makes before it plans (row 1.12 part 4; v1 fleet_rows): `nova-config machine list
// --json`, run as nexus_registry runs nova-config (the caller its NOVA_ACTOR, the registry's address and password
// from the engine's environment), with nova-config's default time. `kind` "friend" lists the AIs' rows instead.
// Nothing runs here. False: why says why.
bool fleet_registry_read_spec(const CallerContext& caller, const BrokerDirectory& dir,
                              const std::vector<std::string>& inherited_env, CommandSpec& spec, int& timeout_seconds,
                              std::string& why, const char* kind = "machine");

// What the broker does with a plan's finished run: called once, on the broker's owner thread.
using BrokerRunDone = std::function<void(const CommandOutput&)>;

// `supported_key_types` are the ssh key types the host's ssh knows (`ssh -Q key`); empty takes the fallback set
// select_ssh_key_algorithms gives. Nothing here runs a program.
// copy_in_scratch: stage a copy in the run's scratch directory (the walled broker run) rather than in a private
// /tmp folder made now (the synchronous path).
BrokerRunPlan plan_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                       const BrokerDirectory& dir, const std::vector<std::string>& inherited_env,
                       const std::set<std::string>& supported_key_types, bool copy_in_scratch = false);
std::function<void()> ssh_job_keeper(OwnedWorkLedger& ledger, const CallerContext& caller, const BrokerRunPlan& plan);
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

// nexus_secrets exec (v1 tools/secrets/store_exec.go): the command, checked and planned, each name of `only` in secret_env under
// its own name. The engine looks them up (engine.cpp broker_run): the caller's own seat of the vault, then the server's.
// The command runs off the loop; the look-ups are made on it. Kept of what it prints: the first 1 MiB of each of its two
// streams (v1: of both together).
BrokerRunPlan plan_secrets_exec(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir);
BrokerInfraResult finish_secrets_exec(const BrokerRunPlan& plan, const CommandOutput& out);

// Every action; exec here is the synchronous path of a server with no walled runner, given only what a test puts in `dir`.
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
    // A directory of the server's this run reads and never writes: the notes nexus kept for this session before its AI had
    // a store of its own. Empty: none.
    std::string session_notes_dir;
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
