// nexus application, layer A7: core security traits, caller identity, PQ-crypto descriptors, redactor, and audit.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/broker/json.h"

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

// What nexus_health reads (v1: drivers/claude/src/health.ts healthText; words in tests/driver/health_cases.json).
struct HealthSnapshot {
    // Each time the AI's tools dropped and came back on this host: (cause, outcome), oldest first.
    std::vector<std::pair<std::string, std::string>> drops;
    // The bus: query = the server's answer to a pending query (bus_text, bus_error); native, sender or none when there
    // is no query to ask (v1 HealthBus).
    enum class BusKind { query, native, sender, none };
    BusKind bus_kind = BusKind::none;
    bool bus_error = false;
    std::string bus_text;
    // The sub-agent readout as the harness's driver gave it (tests/driver/slots_cases.json). Empty: running_readout
    // over the fields below (every harness but Muse).
    std::string capacity;
    std::string harness = "claude";
    std::vector<std::string> subagent_labels;
    std::size_t background_programs = 0;
    std::int64_t subagent_limit = 1024;  // max_subagents; < 0 for a harness with no setting for it (Antigravity)
    std::string batch;  // a Grok session's child batch, in a line of its own (v1 driver.py capacity)
    SessionMeterSnapshot meter;
};

// A window client as nexus_version names it: its link id and the version its Hello reported (empty: before 1.0.27).
struct VersionClient {
    std::string id, version;
};

// What nexus_version reads (v1: src/server/server.cpp formatVersionReply); core and schema are not in its answer.
struct VersionSnapshot {
    std::uint32_t core_major = 1, core_minor = 0;
    std::uint64_t schema_build = 0;
    std::string app_version;       // the server's version; empty reads as unknown
    std::string build, commit;     // the placed build's hash and its source commit; either may be empty
    std::vector<VersionClient> clients, swapped_clients;
    std::string installed_client_version;  // the installed Nexus.app's CFBundleShortVersionString, if any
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
    // The connection the request came over, when the transport has one: a client numbers its requests per connection,
    // so an id is a replay only on its own.
    std::string connection{};
    // The harness of the session the call came from ("claude", ...); empty when it came from none.
    std::string harness{};
    // The tool call being answered: its id on its connection (McpServer's key of it), and the harness's own id of it where the
    // request says one (Claude's _meta "claudecode/toolUseId"). They only tell which call it is; nothing is allowed by them.
    std::string request{};
    std::string harness_call{};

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
    virtual void register_secret(std::string value) = 0;
    virtual std::string redact(std::string_view input) const = 0;
    // The secrets it knows, and nothing for its look alone: for what an AI's own shell command printed.
    virtual std::string redact_known(std::string_view input) const { return redact(input); }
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
    // max_records 0 keeps every record; max_field 0 keeps every field whole. A server that lives for weeks gives both:
    // the newest max_records are kept, and no field a caller chose is longer than max_field.
    explicit MemoryAuditSink(std::size_t max_records = 0, std::size_t max_field = 0)
        : max_records_(max_records), max_field_(max_field) {}

    void record(const AuditRecord& entry) override {
        std::lock_guard<std::mutex> lock(mu_);
        AuditRecord copy = entry;
        copy.sequence = ++next_seq_;
        if (max_field_ != 0) {
            for (std::string* f : {&copy.tool, &copy.action, &copy.target, &copy.capability, &copy.outcome, &copy.reason}) {
                if (f->size() > max_field_) *f = f->substr(0, max_field_);
            }
        }
        records_.push_back(std::move(copy));
        if (max_records_ != 0 && records_.size() > max_records_) records_.pop_front();
    }
    std::vector<AuditRecord> snapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        return {records_.begin(), records_.end()};
    }

private:
    mutable std::mutex mu_;
    std::uint64_t next_seq_ = 0;
    std::size_t max_records_;
    std::size_t max_field_;
    std::deque<AuditRecord> records_;
};

// Post-quantum TLS session descriptor negotiated by PqTlsTransport before any protocol bytes are sent.
struct PqTlsSessionInfo {
    std::string tls_version, kex, cipher;
    bool peer_verified = false;
    // The name the peer's certificate was verified for (empty when unverified); the outbound client requires it to be
    // the host it dialled.
    std::string verified_name;
};

using PqVerifyFn = std::function<bool(const PqTlsSessionInfo&, std::string&)>;

struct HttpRequest {
    std::string method = "GET", url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    bool allow_redirects = false;
    PqVerifyFn on_handshake_verify;
};

struct HttpResponse {
    int status_code = 0;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body, error;
    PqTlsSessionInfo tls;
};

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
                              const std::vector<std::string>& commands, PqTlsSessionInfo& out_tls,
                              std::vector<std::string>& out_responses, std::string& out_error) = 0;
    virtual bool mail_session_verified(const std::string& protocol, const std::string& host, std::uint16_t port,
                                       const std::vector<std::string>& commands, const PqVerifyFn& on_handshake_verify,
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
    bool truncated = false;  // the runner kept less than the program wrote
    // The program had started and the server ended the run (the AI was stopped, the call cancelled): its words are in spawn_error.
    bool interrupted = false;
    // The call was ended, not its AI: by the person's message (by_message) or by the harness.
    bool call_ended = false;
    bool by_message = false;
    // The harness gave the call up, before or after whatever ended it: nobody reads the answer.
    bool unread = false;
    // nexus_ssh run, the server's: BrokerRunPlan::keep_job as it holds for this call by now (LiveCalls::Listed::keeps).
    std::function<void()> keep_job = {};
    std::string stdout_text, stderr_text, spawn_error;
};

class ProcessRunner {
public:
    virtual ~ProcessRunner() = default;
    virtual CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) = 0;
};

// by_child: a sub-agent of the AI asks. The card must say so: the person answers for the AI's own vault.
struct VaultPromptRequest { std::string ai, account, session_id, key_name, vault_path; bool by_child = false; };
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

using ClockMsFn = std::function<std::uint64_t()>;

}  // namespace nexus::app::broker
