// nexus application, layer A7: PQ verification, owner-scoped SSH keys, secrets scope, GitHub SEC-02, auth, redactor.
#pragma once

#include <cstdint>
#include <map>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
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
    std::string owner = "glenn";
    std::string known_hosts_path;
    std::string broker_agent_socket;
    std::string github_config_dir;
    std::string github_secret_name = "GH_TOKEN";
    std::vector<std::string> known_secret_names;
    std::set<std::string> github_write_ais;
    std::map<std::string, std::set<std::string>> github_write_repos;
    std::vector<std::string> allowed_workspace_roots;
    std::string nova_bin_dir;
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
bool resolve_ssh_keys(const CallerContext& caller, std::vector<std::string>& out_keys, std::string& why);

// SEC-02 hard GitHub safety floor: never bypassed by Starlark policy.
std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes);

// Server-minted HMAC-SHA256 session capability binding CallerContext + Unix socket peer UID verification (F8).
std::string mint_broker_session_token(std::string_view secret_key, const CallerContext& caller);
bool verify_broker_session_token(std::string_view secret_key, const CallerContext& caller, std::string_view token_hex);
bool verify_socket_peer_same_uid(core::platform::native_handle fd, std::string& why);

// Workspace floor (`O_NOFOLLOW`/canonicalized `cwd`) and privilege-escalation binary rejection for secrets.exec (F9).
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
