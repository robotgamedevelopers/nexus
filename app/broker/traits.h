// nexus application, layer A7: core security traits, caller identity, PQ-crypto descriptors, redactor, and audit.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/secret_string.h"

namespace nexus::app::broker {

enum class AccessDomain { robotgamedevelopers = 1, mas_bandwidth = 2 };

const char* access_domain_name(AccessDomain domain);
AccessDomain classify_access_domain(std::string_view workspace_org);

struct SessionMeterSnapshot {
    std::int64_t context_used = -1, context_window = -1;
    bool has_tokens = false;
    std::uint64_t tokens_in = 0, tokens_out = 0, cached_read = 0, cached_write = 0;
    double cost_usd = -1.0;
    struct QuotaRow {
        int minutes = 0;
        std::string model;
        double used_percent = 0.0;
    };
    std::vector<QuotaRow> quota;
};

struct HealthSnapshot {
    std::vector<std::string> drop_causes;
    std::string bus_status = "none", bus_detail;
    std::size_t bus_waiting = 0, subagents_active = 0, subagents_limit = 3;
    SessionMeterSnapshot meter;
};

struct VersionSnapshot {
    std::uint32_t core_major = 1, core_minor = 0;
    std::uint64_t schema_build = 0;
    std::string app_version = "1.0.17", client_version = "nexus-app-2";
};

// Server-minted connection endpoint identity. Never constructed or mutable from JSON tool arguments.
struct CallerContext {
    std::string ai_name, owner, workspace_org;
    bool is_admin = false;
    std::string session_id;
    bool is_child = false;
    HealthSnapshot health;
    VersionSnapshot versions;
    std::string account;

    bool is_valid() const;
    const std::string& bound_account() const { return !account.empty() ? account : owner; }
    AccessDomain access_domain() const { return classify_access_domain(workspace_org); }
};

struct PolicyQuery {
    CallerContext caller;
    std::string tool, action, target;
    bool writes = false;
    JsonValue arguments;
};

struct PolicyDecision {
    bool allowed = false;
    std::string reason, capability;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
    std::vector<std::string> key_names;
};

class PolicyEvaluator {
public:
    virtual ~PolicyEvaluator() = default;
    virtual PolicyDecision evaluate(const PolicyQuery& query) const = 0;
};

class SecretRedactor {
public:
    virtual ~SecretRedactor() = default;
    // Takes a view: the redactor keeps its own wiped copy, so registering never leaves a caller's copy behind.
    virtual void register_secret(std::string_view value) = 0;
    virtual std::string redact(std::string_view input) const = 0;
};

struct AuditRecord {
    std::uint64_t sequence = 0;
    std::string caller_ai, owner, session_id;
    bool is_child = false;
    std::string tool, action, target;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
    std::vector<std::string> key_names;
    std::string capability, outcome, reason;
    std::uint64_t duration_ms = 0;
};

class AuditSink {
public:
    virtual ~AuditSink() = default;
    virtual void record(const AuditRecord& entry) = 0;
};

class MemoryAuditSink final : public AuditSink {
public:
    void record(const AuditRecord& entry) override {
        std::lock_guard<std::mutex> lock(mu_);
        AuditRecord copy = entry;
        copy.sequence = ++next_seq_;
        records_.push_back(std::move(copy));
    }
    std::vector<AuditRecord> snapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        return records_;
    }

private:
    mutable std::mutex mu_;
    std::uint64_t next_seq_ = 0;
    std::vector<AuditRecord> records_;
};

// Post-quantum TLS session descriptor negotiated by PqTlsTransport before any protocol bytes are sent.
struct PqTlsSessionInfo {
    std::string tls_version, kex, cipher;
    bool peer_verified = false;
};

using PqVerifyFn = std::function<bool(const PqTlsSessionInfo&, std::string&)>;

// Header values and bodies carry credentials (Authorization, a login body, a response's session tokens), so they are
// SecretStrings: every copy and every freed buffer is zeroed (secret_string.h).
using HttpHeaders = std::vector<std::pair<std::string, SecretString>>;

struct HttpRequest {
    std::string method = "GET", url;
    HttpHeaders headers;
    SecretString body;
    bool allow_redirects = false;
    PqVerifyFn on_handshake_verify;
};

struct HttpResponse {
    int status_code = 0;
    HttpHeaders headers;
    SecretString body;
    std::string error;
    PqTlsSessionInfo tls;
};

// IMAP and SMTP command lines: LOGIN and AUTH PLAIN carry the mailbox password, so every line is a SecretString.
using MailCommands = std::vector<SecretString>;

struct TcpLineExchange {
    std::string host;
    std::uint16_t port = 0;
    bool use_tls = true;
    std::vector<std::string> script;
};

class PqTlsTransport {
public:
    virtual ~PqTlsTransport() = default;
    virtual bool check_pq_tls(const std::string& host, std::uint16_t port, PqTlsSessionInfo& out_tls, std::string& out_error) = 0;
    virtual HttpResponse http_request(const HttpRequest& req) = 0;
    virtual bool mail_session(const std::string& protocol, const std::string& host, std::uint16_t port,
                              const MailCommands& commands, PqTlsSessionInfo& out_tls,
                              std::vector<std::string>& out_responses, std::string& out_error) = 0;
    virtual bool mail_session_verified(const std::string& protocol, const std::string& host, std::uint16_t port,
                                       const MailCommands& commands, const PqVerifyFn& on_handshake_verify,
                                       PqTlsSessionInfo& out_tls, std::vector<std::string>& out_responses, std::string& out_error) {
        PqTlsSessionInfo pre;
        if (!check_pq_tls(host, port, pre, out_error)) return false;
        if (on_handshake_verify && !on_handshake_verify(pre, out_error)) return false;
        if (!mail_session(protocol, host, port, commands, out_tls, out_responses, out_error)) return false;
        return !on_handshake_verify || on_handshake_verify(out_tls, out_error);
    }
};

struct CommandSpec {
    std::string program;
    std::vector<std::string> argv, env;
    std::string cwd;
};

struct CommandOutput {
    int exit_code = -1;
    bool timed_out = false;
    std::string stdout_text, stderr_text, spawn_error;
};

class ProcessRunner {
public:
    virtual ~ProcessRunner() = default;
    virtual CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) = 0;
};

struct VaultPromptRequest { std::string ai, account, session_id, key_name, vault_path; };
enum class VaultPromptOutcome { Stored, Cancelled, Refused };
struct [[nodiscard]] VaultPromptAnswer { VaultPromptOutcome outcome = VaultPromptOutcome::Refused; std::string secret_value, reason; };

class VaultPromptHost {
public:
    virtual ~VaultPromptHost() = default;
    virtual VaultPromptAnswer prompt_secret(const VaultPromptRequest& req) = 0;
};

class VaultSecretStore {
public:
    virtual ~VaultSecretStore() = default;
    virtual bool write_secret(std::string_view vault_path, std::string_view key_name, std::string_view plaintext_value, std::string& out_error) = 0;
};

struct SessionOpenRequest {
    std::string ai, account, parent_session_id, name, brief;
    bool focus_steal = false, auto_close_on_turn_end = false;
};

struct [[nodiscard]] SessionOpenResult {
    bool ok = false, refused = false;
    std::string session_id, error;
};

class SessionManagerHost {
public:
    virtual ~SessionManagerHost() = default;
    virtual SessionOpenResult open_secondary_session(const SessionOpenRequest& req) = 0;
};

using ClockMsFn = std::function<std::uint64_t()>;

}  // namespace nexus::app::broker
