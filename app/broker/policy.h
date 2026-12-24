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
inline constexpr const char* kFallbackSshHostKeys = "ssh-ed25519-cert-v01@openssh.com,ssh-ed25519";

struct SshHostEntry {
    std::string host;
    std::string address;
    std::string host_key_alias;
    std::string user_override;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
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
    std::string broker_agent_socket;
    std::string github_config_dir;
    std::string github_secret_name = "GH_TOKEN";
    std::vector<std::string> known_secret_names;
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
    std::string nova_bin_dir;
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
    // Optional override of `/usr/bin/ssh -Q key` supported key types (empty = auto-detect & cache).
    std::set<std::string> supported_ssh_key_algorithms;
    std::map<std::string, BskyAccountEntry> bsky_accounts;
    std::map<std::string, MailAccountEntry> mail_accounts;
    std::map<std::string, DiscordAccountEntry> discord_accounts;
    std::map<std::string, std::string> raw_secrets_for_tests;
};

bool verify_pq_tls(const PqTlsSessionInfo& info, std::string& why);
std::string select_ssh_key_algorithms(std::string_view preferred, const std::set<std::string>& supported);
bool verify_pq_ssh_argv(const std::vector<std::string>& argv, std::string& why);
// True only for a caller whose owner is the configured mas_owner and whose workspace is the mas-bandwidth domain.
// An empty mas_owner is never held.
bool holds_mas_domain(const CallerContext& caller, std::string_view mas_owner);
bool resolve_ssh_keys(const CallerContext& caller, std::string_view mas_owner, std::vector<std::string>& out_keys,
                      std::string& why);

// SEC-02 hard GitHub safety floor: never bypassed by Starlark policy.
std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes);

// Server-minted HMAC-SHA256 session capability binding CallerContext + Unix socket peer UID verification (F8).
std::string mint_broker_session_token(std::string_view secret_key, const CallerContext& caller);
bool verify_broker_session_token(std::string_view secret_key, const CallerContext& caller, std::string_view token_hex);
bool verify_socket_peer_same_uid(core::platform::native_handle fd, std::string& why);

// Workspace floor (`O_NOFOLLOW`/canonicalized `cwd`) and privilege-escalation binary rejection for secrets.exec (F9).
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
};

// The roots a caller may copy under: its own work dir (<ai_work_root_base>/<ai>, read and write, first, so a relative
// path lands there), then each allowed_workspace_roots entry read-only (a copy_to source only). Another AI's work
// dir is never among them.
std::vector<SshCopyRoot> ssh_copy_roots_for(const BrokerDirectory& dir, const CallerContext& caller);

// The fence a caller's roots must keep out of: dir.protected_trees, with the caller's own work dir as the one exempt
// place inside them.
struct SshCopyFence {
    std::vector<std::string> protected_trees;
    std::string exempt;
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
bool validate_ssh_copy_local_path(const std::string& raw_path, bool is_copy_to, const std::vector<SshCopyRoot>& roots,
                                  SshCopyLocalTarget& out, std::string& why,
                                  const SshCopyFence& fence = SshCopyFence{});

bool validate_secrets_exec_target(const std::string& program, const std::string& cwd,
                                  const std::vector<std::string>& allowed_roots, std::string& out_resolved_cwd,
                                  std::string& why);

bool is_nova_bridge_tool_name(std::string_view tool_name);

class DefaultPolicyEvaluator final : public PolicyEvaluator {
public:
    explicit DefaultPolicyEvaluator(BrokerDirectory dir = BrokerDirectory{});

    const BrokerDirectory& directory() const { return dir_; }
    void set_hook(const PolicyEvaluator* starlark_hook) { hook_ = starlark_hook; }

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
