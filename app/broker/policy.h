// nexus application, layer A7: PQ verification, owner-scoped SSH keys, secrets scope, GitHub SEC-02, auth, redactor.
#pragma once

#include <cstdint>
#include <map>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/broker/traits.h"
#include "core/platform/platform.h"

namespace nexus::app::broker {

inline constexpr const char* kPqSshKex = "mlkem768x25519-sha256,sntrup761x25519-sha512";
inline constexpr const char* kPqSshCiphers = "aes256-gcm@openssh.com,chacha20-poly1305@openssh.com,aes256-ctr";
inline constexpr const char* kPqSshHostKeys =
    "ssh-mldsa44-ed25519,ssh-mldsa44-ed25519-cert,"
    "ssh-mldsa44-ed25519@openssh.com,ssh-mldsa44-ed25519-cert-v01@openssh.com,"
    "ssh-mldsa65-ed25519,ssh-mldsa65-ed25519@openssh.com,"
    "ssh-ed25519-cert-v01@openssh.com,ssh-ed25519";
// A broker nexus_ssh run's key file, before the walled runner fills it in (row 1.12 part 5, ssh_github.h). It holds
// spaces so that shell_quote quotes it wherever a plan puts it in a script.
inline constexpr const char* kBrokerKeyFileToken = "@NEXUS KEY FILE@";
inline constexpr const char* kFallbackSshHostKeys = "ssh-ed25519-cert-v01@openssh.com,ssh-ed25519";

struct SshHostEntry {
    std::string host;
    std::string address;
    std::string host_key_alias;
    std::string user_override;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
};

// The entry `host` names (v1 fleet_endpoint, row 1.12): the key itself, else an entry's name, `<name>.<tailnet>.ts.net`
// or its address, compared without case and a trailing dot dropped. Null: none. Defined in ssh_fleet.cpp.
const SshHostEntry* find_ssh_host(const std::map<std::string, SshHostEntry>& hosts, std::string_view host);
// One deploy login (nexus_ssh action login; v1.0.80 docs/policy.md "Deploy logins"): an entry of the server profile's
// config.json ssh_logins, read by parse_ssh_logins (app/broker/ssh_login.h). The key and known_hosts are never an
// entry's: both derive from the calling AI's name and the server login's home alone (ssh_login_files).
struct SshLoginEntry {
    std::string name;      // what the AI calls the login's host
    std::string host;      // the machine's ssh name, connected to as it is
    std::string host_key;  // the name its host key is pinned under in known_hosts
    std::string user;      // the forced-command deploy login there
    int port = 22;
    bool enabled = false;
    std::vector<std::string> ais;  // the AIs that may use it
};

struct BskyAccountEntry {
    std::string handle;
    std::string pds_url = "https://bsky.social";
    std::string secret_name;
};

struct MailAccountEntry {
    std::string address;
    std::string host;
    std::uint16_t imap_port = 993;
    std::uint16_t smtp_port = 587;
    std::string secret_name;
};

struct DiscordAccountEntry {
    std::string bot_name;
    std::string api_base = "https://discord.com/api/v10";
    std::string secret_name;
};

struct BrokerDirectory {
    // The install's owner, from config (the engine's roster). No built-in name: empty until the engine sets it.
    std::string owner;
    // The owner who holds the mas-bandwidth domain (config key "mas_owner"). Empty: no owner does, so no
    // ID_<AI>_MAS key is selected and every mas-bandwidth host and repository is refused.
    std::string mas_owner;
    std::string known_hosts_path;
    // The fleet's known_hosts as the ssh-names play keeps it for the server login (v1 policy/ai_login.py
    // fleet_known_hosts: <home>/.ssh/nova-fleet.known_hosts). Copied to known_hosts_path, off the loop, before each
    // nexus_ssh call plans (ssh_fleet.h read_fleet_for). Empty: no copy.
    std::string fleet_known_hosts_source;
    std::string broker_agent_socket;
    // Where v1's per-AI login keys are (v1 policy/ai_login.py pq_key_path: <home>/.ssh/nexus-ai-login, kept by the
    // ai-logins play). Set: each broker nexus_ssh run is given the caller's <ai>-pq key as a key file only it
    // reads (row 1.12 part 5). Empty: no key.
    std::string ai_login_key_dir;
    // Where the admin AI's own <ai>-pq is when it is not in ai_login_key_dir: <home>/.ssh, where v1's admin kept it (v1 gave
    // that directory's nexus-ai-login to the other AIs alone). Empty: nowhere else.
    std::string admin_login_key_dir;
    // The caller's own temporary directory (its shell's TMPDIR), a place its files may come from and go to, as its work
    // directory is (v1 broker_tools.py places). Unset: none.
    std::function<std::string(const CallerContext&)> resolve_ai_temp_dir;
    // The temporary directories the harness of the calling session gives its own shell (TMPDIR, and Claude's short one):
    // where Claude and Codex make a file when they are asked for a temporary one. Places as the one above. Unset: none.
    std::function<std::vector<std::string>(const CallerContext&)> resolve_harness_temp_dirs;
    // What the wall of the caller's session keeps from it, inside its own directory or not (its keep_out and deny_write): no
    // file is taken from there for it, nor put there.
    std::function<std::vector<std::string>(const CallerContext&)> resolve_ai_kept_out;
    // A nexus_ssh run's job id (v1 new_job: 16 hex digits); unset: 8 random bytes. Tests give a fixed one.
    std::function<std::string()> ssh_job_id;
    std::string github_config_dir;
    std::string github_secret_name = "GH_TOKEN";
    // Set (the engine: read_github_secret_name on the server's own file, so an edit holds from the next call): the vault
    // secret whose value is `ai`'s GitHub token. False: `why`.
    std::function<bool(const std::string& ai, std::string& name, std::string& why)> github_secret_now;
    // The gh nexus_github runs; empty: resolve_github_program's fixed list (ssh_github.h).
    std::string github_program;
    std::vector<std::string> known_secret_names;
    // The names of the caller's own secrets, never a value, and never an account's login or a key nexus made (nexus_secrets
    // names). False when its vault could not be read. Unset: known_secret_names.
    std::function<bool(const CallerContext&, std::vector<std::string>&)> own_secret_names;
    // v1: every AI does the work of pull requests, issues, reviews and runs, on the closed lists (github_security_floor,
    // github_api_rule.h). The engine sets it; unset, a write needs the admin or one of the grants below.
    bool github_every_ai_writes = false;
    std::set<std::string> github_write_ais;
    std::map<std::string, std::set<std::string>> github_write_repos;
    std::vector<std::string> allowed_workspace_roots;
    // Parent of every AI's own work dir (the engine's <state_dir>/work): nexus_ssh copy gives a caller
    // <ai_work_root_base>/<caller.ai_name> as its own root, the only one it may write. Empty: no per-AI root.
    // allowed_workspace_roots are shared: nexus_ssh copy may read them (copy_to) and never writes them.
    // Trees no nexus_ssh copy root may overlap, compared by canonical path: the engine's live Starlark tree
    // (<repo_root>/scripts, <repo_root>/policy) and its state_dir. A root that contains or lies inside one is refused,
    // read or write; the one exception is the caller's own work dir inside state_dir.
    std::vector<std::string> protected_trees;
    std::string ai_work_root_base;
    // Optional engine hook returning the caller session's configured project directory (when a driver session has a
    // project_dir other than <ai_work_root_base>/<ai>), keeping helper paths aligned with WalledProcessRunner.
    std::function<std::string(const CallerContext&)> resolve_ai_project_dir;
    // Where the caller keeps its own cairns; "" when it has no place of its own.
    std::function<std::string(const CallerContext&)> resolve_ai_cairns_dir;
    // A secret a call names, for the program it starts (nexus_fleet secrets); false when there is none of that name.
    std::function<bool(const CallerContext&, std::string_view name, std::string& value)> handed_secret;
    std::string nova_bin_dir;
    // Set (the engine): the directory one nova-* program is taken from now, "" when no place has it (the walled runner's rule).
    std::function<std::string(const std::string& program)> nova_program_dir;
    // Explicit toolkit asset directory for tests. Empty: the assets compiled into this binary.
    // The server does not set this from the environment or from a build-tree path.
    std::string toolkit_assets;
    // The server directory (v1: ~/.nexus/server): its tool-grants file holds "<ai> <capability>" lines
    // (nexus_registry, nexus_config writes). Empty: <HOME>/.nexus/server, v1's on the cutover host.
    std::string server_dir;
    // Optional absolute path to the local nexus-config helper. Requires server_dir.
    std::string config_sidecar;
    bool enable_host_nova_bridge = true;
    std::map<std::string, SshHostEntry> ssh_hosts;
    // Each ssh_hosts entry's registry os, by its name (row 1.12: a non-admin AI has no login on a Darwin machine).
    std::map<std::string, std::string> ssh_host_os;
    // Why a non-admin AI has no shell login on a fleet machine (its name and registry os), or "": the server policy's
    // ai_shell_login_refusal (scripts/policy/ssh_github.star; v1 policy/ai_login.py), its lists and its words. Unset:
    // no machine is refused for its login.
    std::function<std::string(const std::string& name, const std::string& os)> ssh_login_refusal;
    // Deploy logins (nexus_ssh action login): the closed list from configuration, never from a call. A caller uses
    // only the enabled entries that list it (own_ssh_logins).
    std::vector<SshLoginEntry> ssh_logins;
    // Set: read at each login call in place of ssh_logins (the engine: read_ssh_logins on the server's own file), so an
    // edit holds from the next call.
    std::function<std::vector<SshLoginEntry>()> ssh_logins_now;
    // The server login's home, which holds each AI's deploy key (.ssh/nexus-git-mas/<ai>) and the pinned known_hosts.
    // Empty: the home the kernel names for this process's uid, never HOME.
    std::string ssh_login_home;
    // Whether a host is this machine (a deploy login is always another machine's). Empty: ssh_login_reaches_here.
    std::function<bool(const std::string&)> ssh_login_host_is_here;
    // Optional override of `/usr/bin/ssh -Q key` supported key types (empty = auto-detect & cache).
    std::set<std::string> supported_ssh_key_algorithms;
    std::map<std::string, BskyAccountEntry> bsky_accounts;
    std::map<std::string, MailAccountEntry> mail_accounts;
    std::map<std::string, DiscordAccountEntry> discord_accounts;
    std::map<std::string, std::string> raw_secrets_for_tests;
};

// What nexus_secrets exec may start, and where. v1 asks only that the directory is absolute and there (tools/secrets/
// store_exec.go:149-158) and takes any program; v2 is stricter: no program that changes who runs or
// that holds nexus's own keys, by its name, its real name or its setuid bit, and no system or credential directory. A
// directory is taken by its real path. The caller's work and project directories (own_dirs) are taken wherever they lie,
// and so are the volumes other checkouts lie on. Only the program itself is judged: this stops a slip, not the admin,
// whose shell or env may start anything.
bool validate_secrets_exec_target(const std::string& program, const std::string& cwd,
                                  const std::vector<std::string>& own_dirs, std::string& out_cwd, std::string& why);
bool verify_pq_tls(const PqTlsSessionInfo& info, std::string& why);
std::string select_ssh_key_algorithms(std::string_view preferred, const std::set<std::string>& supported);
bool verify_pq_ssh_argv(const std::vector<std::string>& argv, std::string& why);
// True only for a caller whose owner is the configured mas_owner and whose workspace is the mas-bandwidth domain.
// An empty mas_owner is never held.
bool holds_mas_domain(const CallerContext& caller, std::string_view mas_owner);
bool resolve_ssh_keys(const CallerContext& caller, std::string_view mas_owner, std::vector<std::string>& out_keys,
                      std::string& why);

// SEC-02 hard GitHub safety floor: never bypassed by Starlark policy.
// In `also`: the call names its object by an id (a GraphQL mutation), which says no repository.
inline constexpr const char* kGithubById = "<by id>";

// What a nexus_github call may be, for every caller: "" and what it reaches (out_repo: <owner>/<repo>, <owner>/* for an
// owner's whole, "" for no repository or, for `gh search`, no one owner) and whether it writes; else the refusal. `also`:
// what else it names (<owner>/<repo> or <owner>/*), each of which the caller must be allowed as well.
std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes,
                                  std::vector<std::string>* also = nullptr);

// Server-minted HMAC-SHA256 session capability binding CallerContext + Unix socket peer UID verification (F8).
std::string mint_broker_session_token(std::string_view secret_key, const CallerContext& caller);
bool verify_broker_session_token(std::string_view secret_key, const CallerContext& caller, std::string_view token_hex);
bool verify_socket_peer_same_uid(core::platform::native_handle fd, std::string& why);

// H7 hard local-path confinement floor for nexus_ssh copy_to/copy_from.
//
// A copy root and what a copy may do there. copy_to reads a local file (needs read); copy_from writes one (needs
// write). Only the caller's own work dir is writable: nothing shared is ever a copy_from destination.
struct SshCopyRoot {
    SshCopyRoot() = default;
    SshCopyRoot(std::string path_in, bool read_in, bool write_in, std::string own_name_in = {})
        : path(std::move(path_in)), read(read_in), write(write_in), own_name(std::move(own_name_in)) {}

    std::string path;
    bool read = false;
    bool write = false;
    // Set on a caller's own work dir to the caller's AI name: the root's canonical last component must equal it
    // exactly (same bytes, same case), or the root is skipped. A name the filesystem would alias (Windows strips a
    // trailing dot; a case-insensitive volume folds case) then never lands in another AI's dir.
    std::string own_name;
    // Set on a directory the AI could replace, in a folder it could not: a root only while it is itself, never the place a
    // link put there leads to.
    bool no_link = false;
};

// The roots a caller may copy under, read and write: the directory its session works in (resolve_ai_project_dir, what its
// shell starts in; first, so a relative path lands there), the server's own work dir for it (<ai_work_root_base>/<ai>) and
// its temporary directories (its harness's among them); then each allowed_workspace_roots entry read-only (a copy_to source only). Another AI's work
// dir is never among them.
std::vector<SshCopyRoot> ssh_copy_roots_for(const BrokerDirectory& dir, const CallerContext& caller);

// The fence a caller's roots must keep out of: dir.protected_trees, with the caller's own work dir as the one exempt
// place inside them.
struct SshCopyFence {
    std::vector<std::string> protected_trees;
    std::string exempt;
    std::string exempt_temp;  // the caller's own temporary directory, the same
    std::vector<std::string> exempt_harness_temps;  // resolve_harness_temp_dirs, the same
    std::vector<std::string> kept_out;  // BrokerDirectory::resolve_ai_kept_out: refused wherever a root holds it
};
SshCopyFence ssh_copy_fence_for(const BrokerDirectory& dir, const CallerContext& caller);

// The form a fenced path is compared in: canonical through its deepest existing ancestor (realpath on POSIX, the
// final path on Windows), with the part not yet made appended ('.' dropped, '..' taken up the canonical path), '/'
// separators, no trailing separator, lower case. On Windows \\?\C:\x becomes C:/x and \\?\UNC\srv\x becomes
// //srv/x, the same forms a copy root's final path takes, so a tree not made yet is fenced where it will be.
std::string ssh_copy_fence_canon(const std::string& path);

// Windows path text in the one form copy roots and fenced trees are compared in: '/' separators, \\?\ dropped,
// \\?\UNC\ turned into //, no trailing separator (a drive root keeps its "C:/"). Pure string work, on every platform.
std::string ssh_copy_win_norm(std::string path);

// Where a checked copy path lies: the canonical root it is under and the path below that root.
struct SshCopyLocalTarget {
    std::string root;      // canonical root, as realpath / GetFinalPathNameByHandle gives it
    std::string rel;       // '/'-separated path below root: never empty, no '.', '..' or empty components
    std::string resolved;  // root + "/" + rel, for messages
};

// Fail-closed on no roots; canonicalises the path (the parent, for a copy_from destination not yet made) and requires
// it under a root that grants the access (read for copy_to, write for copy_from). A root that is too broad (a
// filesystem root, a home dir, a system tree, a credential dir) is skipped, and so is one that overlaps a fenced tree
// (contains it or lies inside it, by canonical path, unless inside fence.exempt which lies inside that tree). Below
// the root no component may be .git, .ssh, .gnupg, .aws, .kube, .nexus, vault, or .config/nova-bus or
// .config/nova-secrets (compared without case); the root itself may lie under .nexus (an AI's work dir does). The check is advisory against a racing
// caller: the copy reaches the file again from the root with confined_io.h, which follows no symlink.
// `remote`: the path a copy_from fetches. A destination that is a folder (it ends in '/', or is there as one) then takes
// the file under the remote file's own name, as in v1. A copy_from's folders that are not there yet are no refusal: the
// check makes nothing, and confined_commit_copy_from makes them.
bool validate_ssh_copy_local_path(const std::string& raw_path, bool is_copy_to, const std::vector<SshCopyRoot>& roots,
                                  SshCopyLocalTarget& out, std::string& why,
                                  const SshCopyFence& fence = SshCopyFence{}, std::string_view remote = {});

bool is_nova_bridge_tool_name(std::string_view tool_name);

class DefaultPolicyEvaluator final : public PolicyEvaluator {
public:
    explicit DefaultPolicyEvaluator(BrokerDirectory dir = BrokerDirectory{});

    const BrokerDirectory& directory() const { return dir_; }
    void set_hook(const PolicyEvaluator* starlark_hook) { hook_ = starlark_hook; }
    // The fleet as the registry last gave it (row 1.12: read off the loop before each nexus_ssh call plans).
    void set_ssh_hosts(std::map<std::string, SshHostEntry> hosts) { dir_.ssh_hosts = std::move(hosts); }

    PolicyDecision evaluate(const PolicyQuery& query) const override;

private:
    BrokerDirectory dir_;
    const PolicyEvaluator* hook_ = nullptr;
};

void strip_control_and_bidi(std::string& text);

// `text` with every occurrence of each value `values[i].first` covered, overlapping occurrences included (of one
// value, as "aa" twice in "aaa", or of several): each run of overlapping occurrences is merged and replaced by one
// mark, so no byte of any occurrence survives. The mark is `values[i].second` of the occurrence the run starts with
// (the longest when several start there) when no other value's occurrence reaches past it, else `spanning_mark`.
// Built in one pass over the text. Empty values match nothing.
std::string replace_values_one_pass(std::string_view text,
                                    const std::vector<std::pair<std::string_view, std::string_view>>& values,
                                    std::string_view spanning_mark);

class DefaultSecretRedactor final : public SecretRedactor {
public:
    using ScrubFn = std::function<std::string(std::string_view)>;

    ~DefaultSecretRedactor() override;
    void set_scrubber(ScrubFn fn);
    void register_secret(std::string value) override;
    std::string redact(std::string_view input) const override;

private:
    mutable std::mutex mu_;
    std::vector<std::string> secrets_;
    ScrubFn scrubber_;
};

}  // namespace nexus::app::broker
