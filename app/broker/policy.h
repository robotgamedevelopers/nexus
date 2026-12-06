// nexus application, layer A7: PQ verification, owner-scoped SSH keys, secrets scope, GitHub SEC-02, redactor.
#pragma once

#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/traits.h"

namespace nexus::app::broker {

inline constexpr const char* kPqSshKex = "mlkem768x25519-sha256,sntrup761x25519-sha512";
inline constexpr const char* kPqSshCiphers = "aes256-gcm@openssh.com,chacha20-poly1305@openssh.com,aes256-ctr";
inline constexpr const char* kPqSshHostKeys =
    "ssh-mldsa44-ed25519,ssh-mldsa65-ed25519,ssh-ed25519-cert-v01@openssh.com,ssh-ed25519";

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
    std::map<std::string, SshHostEntry> ssh_hosts;
    std::map<std::string, BskyAccountEntry> bsky_accounts;
    std::map<std::string, MailAccountEntry> mail_accounts;
    std::map<std::string, DiscordAccountEntry> discord_accounts;
    std::map<std::string, std::string> raw_secrets_for_tests;
};

bool verify_pq_tls(const PqTlsSessionInfo& info, std::string& why);
bool verify_pq_ssh_argv(const std::vector<std::string>& argv, std::string& why);

bool resolve_ssh_keys(const CallerContext& caller, std::vector<std::string>& out_keys, std::string& why);

// SEC-02 hard GitHub safety floor: never bypassed by Starlark policy.
std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes);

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

class DefaultSecretRedactor final : public SecretRedactor {
public:
    void register_secret(std::string value) override;
    std::string redact(std::string_view input) const override;

private:
    mutable std::mutex mu_;
    std::vector<std::string> secrets_;
};

}  // namespace nexus::app::broker
