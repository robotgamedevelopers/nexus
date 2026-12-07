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

namespace nexus::app::broker {

enum class AccessDomain {
    robotgamedevelopers = 1,
    mas_bandwidth = 2,
};

const char* access_domain_name(AccessDomain domain);
AccessDomain classify_access_domain(std::string_view workspace_org);

struct SessionMeterSnapshot {
    std::int64_t context_used = -1;
    std::int64_t context_window = -1;
    bool has_tokens = false;
    std::uint64_t tokens_in = 0;
    std::uint64_t tokens_out = 0;
    std::uint64_t cached_read = 0;
    std::uint64_t cached_write = 0;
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
    std::string bus_status = "none";  // "delivering", "native", "sender", "none", "error"
    std::size_t bus_waiting = 0;
    std::string bus_detail;
    std::size_t subagents_active = 0;
    std::size_t subagents_limit = 3;
    SessionMeterSnapshot meter;
};

struct VersionSnapshot {
    std::uint32_t core_major = 1;
    std::uint32_t core_minor = 0;
    std::uint64_t schema_build = 0;
    std::string app_version = "1.0.17";
    std::string client_version = "nexus-app-2";
};

// Server-minted connection endpoint identity. Never constructed or mutable from JSON tool arguments.
struct CallerContext {
    std::string ai_name;
    std::string owner;
    std::string workspace_org;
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
    std::string tool;
    std::string action;
    std::string target;
    bool writes = false;
    JsonValue arguments;
};

struct PolicyDecision {
    bool allowed = false;
    std::string reason;
    std::string capability;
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
    virtual void register_secret(std::string value) = 0;
    virtual std::string redact(std::string_view input) const = 0;
};

struct AuditRecord {
    std::uint64_t sequence = 0;
    std::string caller_ai;
    std::string owner;
    std::string session_id;
    bool is_child = false;
    std::string tool;
    std::string action;
    std::string target;
    AccessDomain domain = AccessDomain::robotgamedevelopers;
    std::vector<std::string> key_names;
    std::string capability;
    std::string outcome;  // "ok", "refused", "error"
    std::string reason;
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
    std::string tls_version;
    std::string kex;
    std::string cipher;
    bool peer_verified = false;
};

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    bool allow_redirects = false;
};

struct HttpResponse {
    int status_code = 0;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::string error;
    PqTlsSessionInfo tls;
};

struct TcpLineExchange {
    std::string host;
    std::uint16_t port = 0;
    bool use_tls = true;
    std::vector<std::string> script;  // Request lines/commands sent after greeting + STARTTLS/TLS negotiation
};

class PqTlsTransport {
public:
    virtual ~PqTlsTransport() = default;

    // Verifies that PQ-hybrid TLS (X25519MLKEM768 + 256-bit AEAD) is negotiated BEFORE transmitting credentials.
    virtual bool check_pq_tls(const std::string& host, std::uint16_t port, PqTlsSessionInfo& out_tls,
                              std::string& out_error) = 0;

    // Connects HTTP/HTTPS endpoint over PQ-TLS and performs a single request without following redirects.
    virtual HttpResponse http_request(const HttpRequest& req) = 0;

    // Opens a TLS session on host:port (IMAP 993 / SMTP 465/587) and exchanges protocol commands cleanly.
    virtual bool mail_session(const std::string& protocol, const std::string& host, std::uint16_t port,
                              const std::vector<std::string>& commands, PqTlsSessionInfo& out_tls,
                              std::vector<std::string>& out_responses, std::string& out_error) = 0;
};

struct CommandSpec {
    std::string program;
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::string cwd;
};

struct CommandOutput {
    int exit_code = -1;
    bool timed_out = false;
    std::string stdout_text;
    std::string stderr_text;
    std::string spawn_error;
};

class ProcessRunner {
public:
    virtual ~ProcessRunner() = default;
    virtual CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) = 0;
};

struct VaultPromptRequest {
    std::string ai;
    std::string account;
    std::string session_id;
    std::string key_name;
    std::string vault_path;
};

enum class VaultPromptOutcome { Stored, Cancelled, Refused };

struct [[nodiscard]] VaultPromptAnswer {
    VaultPromptOutcome outcome = VaultPromptOutcome::Refused;
    std::string secret_value;
    std::string reason;
};

class VaultPromptHost {
public:
    virtual ~VaultPromptHost() = default;
    virtual VaultPromptAnswer prompt_secret(const VaultPromptRequest& req) = 0;
};

class VaultSecretStore {
public:
    virtual ~VaultSecretStore() = default;
    virtual bool write_secret(std::string_view vault_path, std::string_view key_name,
                              std::string_view plaintext_value, std::string& out_error) = 0;
};

struct SessionOpenRequest {
    std::string ai;
    std::string account;
    std::string parent_session_id;
    std::string name;
    std::string brief;
    bool focus_steal = false;
    bool auto_close_on_turn_end = false;
};

struct [[nodiscard]] SessionOpenResult {
    bool ok = false;
    bool refused = false;
    std::string session_id;
    std::string error;
};

class SessionManagerHost {
public:
    virtual ~SessionManagerHost() = default;
    virtual SessionOpenResult open_secondary_session(const SessionOpenRequest& req) = 0;
};

using ClockMsFn = std::function<std::uint64_t()>;

}  // namespace nexus::app::broker
