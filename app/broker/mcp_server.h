// nexus application, layer A7: native C++17 MCP JSON-RPC 2.0 server, registry, caller binding, redaction, and audit.
#pragma once

#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/rough_edge.h"
#include "app/broker/social_services.h"
#include "app/broker/ssh_github.h"
#include "app/broker/status_tools.h"
#include "app/broker/traits.h"
#include "core/platform/platform.h"

namespace nexus::app::broker {

struct ToolSpec {
    std::string name;
    std::string description;
    JsonValue input_schema;
};

struct BrokerConfig {
    BrokerDirectory directory;
    const PolicyEvaluator* policy_override = nullptr;
    const PolicyEvaluator* starlark_hook = nullptr;
    SecretRedactor* redactor_override = nullptr;
    DefaultSecretRedactor::ScrubFn scrub_callback;
    AuditSink* audit_sink = nullptr;
    PqTlsTransport* tls_transport = nullptr;
    ProcessRunner* process_runner = nullptr;
    VaultPromptHost* vault_prompt_host = nullptr;
    VaultSecretStore* vault_store = nullptr;
    SessionManagerHost* session_host = nullptr;
    ClockMsFn clock_ms;
    // nexus_rough_edge: the server's house store (null: the tool answers that this server keeps none), the caller's
    // harness as the server knows it, and the wall clock (Unix ms) a report is stamped with (null: the system clock).
    rough_edge::Store* rough_edges = nullptr;
    std::function<std::string(const CallerContext&)> harness_of;
    ClockMsFn wall_clock_ms;
    std::vector<std::string> inherited_env;
    std::string broker_hmac_key;
    std::string presented_auth_token;
    bool enforce_peer_uid = true;
};

class McpServer {
public:
    explicit McpServer(BrokerConfig config);

    const std::vector<ToolSpec>& tools() const { return tools_; }
    OwnedWorkLedger& ledger() { return ledger_; }
    const MemoryAuditSink& default_audit() const { return default_audit_; }
    const SecretRedactor& redactor() const;
    // The directory this server was built with (read-only): what its tools check callers against.
    const BrokerDirectory& directory() const { return config_.directory; }

    // Handles one raw JSON-RPC 2.0 request bound strictly to server-verified `caller`.
    // Returns serialized JSON-RPC 2.0 response string (empty only for notifications without an id).
    std::string handle_json(const CallerContext& caller, std::string_view json_text);

    // Serves newline-delimited JSON-RPC frames over a Core Layer 1 local stream handle.
    core::platform::Status serve_stream(const core::platform::Handle& stream, const CallerContext& caller);

    // Receives one dialled stream descriptor over `--dial-fd` socket and serves it bound to `caller`.
    core::platform::Status accept_and_serve_dial(const core::platform::Handle& dial_fd, const CallerContext& caller);

private:
    struct SessionIdWindow {
        std::deque<std::string> order;
        std::set<std::string> seen;
    };

    bool claim_request_id(const std::string& session_id, const std::string& id_key);
    std::string make_error_response(const JsonValue* id, int code, const std::string& message) const;
    std::string make_tool_response(const JsonValue* id, const std::string& tool_name, const BrokerInfraResult& res,
                                   const CallerContext& caller, std::uint64_t start_ms);
    void emit_audit(const CallerContext& caller, const std::string& tool, const BrokerInfraResult& res,
                    const std::string& outcome, std::uint64_t duration_ms);

    BrokerConfig config_;
    DefaultPolicyEvaluator default_policy_;
    DefaultSecretRedactor default_redactor_;
    MemoryAuditSink default_audit_;
    OwnedWorkLedger ledger_;
    std::vector<ToolSpec> tools_;
    std::mutex id_mu_;
    std::map<std::string, SessionIdWindow> seen_ids_by_session_;
};

std::vector<ToolSpec> build_broker_tool_registry(bool include_nova_bridge = true);

}  // namespace nexus::app::broker
