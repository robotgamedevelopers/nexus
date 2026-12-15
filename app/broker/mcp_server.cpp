// nexus application, layer A7: MCP JSON-RPC 2.0 server over Core Layer 1 streams, caller identity, audit, redaction.
#include "app/broker/mcp_server.h"

#include <chrono>
#include <set>

namespace nexus::app::broker {
namespace {

std::uint64_t steady_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

// v1's words for the board (drivers/rpc/nexus_rpc/tools.json, nexus_bus_status).
constexpr const char* kBoardToolText =
    "The board, put on and taken off, never delivered: board lists the newest 20 open notes (Shared, For you, "
    "Private), board all every note, taken ones too; board post puts a note on it (text; no to: the shared board every "
    "nexus AI sees; to an AI: that AI's part, seen by it and you; to yourself: private; attach: files from your work "
    "directory or tmp, 10 MB each); board read, board save (copies its files into your work directory, never over one; "
    "name, if given, is the file's name) and board take (takes it off; on the shared board anyone may, and exactly one "
    "taker wins, so a note can be a task to claim) each take its id.";

ToolSpec make_tool(std::string name, std::string desc, const char* schema_json) {
    ToolSpec spec{std::move(name), std::move(desc), {}};
    std::string why;
    if (!parse_json(schema_json, spec.input_schema, why)) spec.input_schema = JsonValue::make_object();
    return spec;
}

class NullProcessRunner final : public ProcessRunner {
public:
    CommandOutput run(const CommandSpec&, int, std::string_view) override {
        CommandOutput out;
        out.spawn_error = "no process runner installed in broker";
        return out;
    }
};

class NullTlsTransport final : public PqTlsTransport {
public:
    bool check_pq_tls(const std::string&, std::uint16_t, PqTlsSessionInfo&, std::string& err) override {
        err = "no PQ-TLS transport installed in broker";
        return false;
    }
    HttpResponse http_request(const HttpRequest&) override {
        HttpResponse r;
        r.error = "no PQ-TLS transport installed in broker";
        return r;
    }
    bool mail_session(const std::string&, const std::string&, std::uint16_t, const std::vector<std::string>&,
                      PqTlsSessionInfo&, std::vector<std::string>&, std::string& err) override {
        err = "no PQ-TLS transport installed in broker";
        return false;
    }
};

bool has_caller_spoof_key(const JsonValue& params) {
    if (!params.is_object()) return false;
    static const std::set<std::string_view> kSpoof = {
        "caller", "ai", "ai_name", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
        "workspace_org", "is_child", "identity", "as", "from",
    };
    for (const auto& kv : params.object_val) if (kSpoof.count(kv.first)) return true;
    return false;
}

}  // namespace

std::vector<ToolSpec> build_broker_tool_registry(bool include_nova_bridge, bool include_board) {
    std::vector<ToolSpec> tools;
    tools.push_back(make_tool("nexus_health", "Check before long work, in one short answer: tools status, bus delivery, sub-agent slots, and session meter.", R"({"type":"object","properties":{},"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_version", "Show the running nexus core, interface, and application build versions.", R"({"type":"object","properties":{},"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_own", "Your ledger of work in flight: declare, release, or list declared work.", R"({"type":"object","properties":{"action":{"type":"string","enum":["declare","release","list"]},"id":{"type":"string"},"what":{"type":"string"},"until":{"type":"string"},"how_to_stop":{"type":"string"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_secrets", "Use account secrets; exec requires a non-child admin AI seat.", R"({"type":"object","properties":{"action":{"type":"string","enum":["names","init","seat add","seat list","seat remove","set","grant","exec"]},"name":{"type":"string"},"seat":{"type":"string"},"publicKey":{"type":"string"},"names":{"type":"array","items":{"type":"string"}},"only":{"type":"array","items":{"type":"string"}},"command":{"type":"array","items":{"type":"string"}},"cwd":{"type":"string"},"timeoutSeconds":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_ssh", "Run command or copy files over post-quantum SSH as this AI's owner-scoped vault key.", R"({"type":"object","properties":{"action":{"type":"string","enum":["run","wait","copy_to","copy_from"]},"host":{"type":"string"},"command":{"type":"string"},"job":{"type":"string"},"timeoutSeconds":{"type":"integer"},"path":{"type":"string"},"remote":{"type":"string"}},"required":["action","host"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_github", "Run GitHub CLI with SEC-02 policy enforcement and central isolated credentials.", R"({"type":"object","properties":{"args":{"type":"array","items":{"type":"string"},"minItems":1},"timeoutSeconds":{"type":"integer"}},"required":["args"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_bsky", "Use this AI's own server-held Bluesky account over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["timeline","notifications","post","reply","follow"]},"text":{"type":"string"},"uri":{"type":"string"},"cid":{"type":"string"},"actor":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_mail", "List, read, send, or reply using this AI's own server-held Mox mailbox over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["list","read","send","reply"]},"folder":{"type":"string"},"uid":{"type":"string"},"to":{"type":"array","items":{"type":"string"}},"subject":{"type":"string"},"body":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_discord", "Use this AI's own server-held Discord bot over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["guilds","channels","read","send","reply","react"]},"guild_id":{"type":"string"},"channel_id":{"type":"string"},"message_id":{"type":"string"},"text":{"type":"string"},"emoji":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_session_open", "Open a visible named secondary session for this AI without stealing user focus, and start its turn on brief.", R"({"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":64},"brief":{"type":"string","minLength":1}},"required":["name","brief"],"additionalProperties":false})"));
    if (include_nova_bridge) {
        static constexpr const char* kBridgeSchema = R"({"type":"object","properties":{"action":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"timeoutSeconds":{"type":"integer"}},"additionalProperties":false})";
        tools.push_back(make_tool("nexus_tools", "Inspect Day-1 bridged nova-tools and nova-sprint verbs.", R"({"type":"object","properties":{"action":{"type":"string"},"tool":{"type":"string"},"name":{"type":"string"},"full":{"type":"boolean"}},"additionalProperties":false})"));
        tools.push_back(make_tool("nexus_bus_send", "Send a nova-bus message with server-pinned --as identity.", R"({"type":"object","properties":{"to":{"oneOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"subject":{"type":"string"},"body":{"type":"string"},"re":{"type":"string"}},"required":["to","subject","body"],"additionalProperties":false})"));
        if (include_board) {
            tools.push_back(make_tool("nexus_bus_status", std::string("Inspect nova-bus presence, pending queue, or agent status. ") + kBoardToolText, R"({"type":"object","properties":{"action":{"type":"string","enum":["who","pending","show","board","board all","board post","board read","board save","board take"]},"id":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"text":{"type":"string"},"to":{"type":"string"},"attach":{"type":"array","items":{"type":"string"},"maxItems":20},"name":{"type":"string"}},"additionalProperties":false})"));
        } else {
            tools.push_back(make_tool("nexus_bus_status", "Inspect nova-bus presence, pending queue, or agent status.", R"({"type":"object","properties":{"action":{"type":"string","enum":["who","pending","show"]},"id":{"type":"string"},"args":{"type":"array","items":{"type":"string"}}},"additionalProperties":false})"));
        }
        tools.push_back(make_tool("nexus_cairn", "Run nova-cairn session cairn and memory index operations.", kBridgeSchema));
        tools.push_back(make_tool("nexus_config", "Watch nexus friend configuration changes via nova-config.", R"({"type":"object","properties":{"action":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"waitSeconds":{"type":"integer"}},"additionalProperties":false})"));
        tools.push_back(make_tool("nexus_registry", "Query or update fleet registry via nova-config.", kBridgeSchema));
        tools.push_back(make_tool("nexus_sprint", "Run nova-sprint v2 coordinator and worker verbs with server-pinned --as identity.", kBridgeSchema));
        tools.push_back(make_tool("nexus_fleet", "Run nova-fleet inventory, health, and play operations.", kBridgeSchema));
        tools.push_back(make_tool("nexus_reserve", "Manage fleet machine reservations via nova-reserve.", kBridgeSchema));
        tools.push_back(make_tool("nexus_sandbox", "Check, probe, or run nova-sandbox confinement.", kBridgeSchema));
        tools.push_back(make_tool("nexus_roadmap", "Check or render ROADMAP.md tables via nova-roadmap.", kBridgeSchema));
        tools.push_back(make_tool("nexus_go_cache_clean", "Clean or dry-run Go build caches via nova-go-cache-clean.", kBridgeSchema));
    } else if (include_board) {
        tools.push_back(make_tool("nexus_bus_status", kBoardToolText, R"({"type":"object","properties":{"action":{"type":"string","enum":["board","board all","board post","board read","board save","board take"]},"id":{"type":"string"},"text":{"type":"string"},"to":{"type":"string"},"attach":{"type":"array","items":{"type":"string"},"maxItems":20},"name":{"type":"string"}},"required":["action"],"additionalProperties":false})"));
    }
    return tools;
}

McpServer::McpServer(BrokerConfig config)
    : config_(std::move(config)),
      default_policy_(config_.directory),
      tools_(build_broker_tool_registry(config_.directory.enable_host_nova_bridge, config_.board_host != nullptr)) {
    if (config_.scrub_callback) default_redactor_.set_scrubber(config_.scrub_callback);
    if (config_.starlark_hook != nullptr) default_policy_.set_hook(config_.starlark_hook);
    auto reg = [&](const std::string& s) {
        if (s.empty()) return;
        default_redactor_.register_secret(s);
        if (config_.redactor_override != nullptr) config_.redactor_override->register_secret(s);
    };
    for (const auto& kv : config_.directory.raw_secrets_for_tests) reg(kv.second);
    reg(config_.broker_hmac_key);
    reg(config_.presented_auth_token);
}

const SecretRedactor& McpServer::redactor() const {
    return config_.redactor_override != nullptr ? *config_.redactor_override : static_cast<const SecretRedactor&>(default_redactor_);
}

bool McpServer::claim_request_id(const std::string& session_id, const std::string& id_key) {
    constexpr std::size_t kMaxSeenPerSession = 4096u;
    std::lock_guard<std::mutex> lock(id_mu_);
    SessionIdWindow& win = seen_ids_by_session_[session_id];
    if (!win.seen.insert(id_key).second) return false;
    win.order.push_back(id_key);
    if (win.order.size() > kMaxSeenPerSession) {
        win.seen.erase(win.order.front());
        win.order.pop_front();
    }
    return true;
}

std::string McpServer::make_error_response(const JsonValue* id, int code, const std::string& message) const {
    JsonValue resp = JsonValue::make_object();
    resp.set("jsonrpc", JsonValue::make_string("2.0"));
    resp.set("id", id != nullptr ? *id : JsonValue::make_null());
    JsonValue err = JsonValue::make_object();
    err.set("code", JsonValue::make_int(code));
    err.set("message", JsonValue::make_string(redactor().redact(message)));
    resp.set("error", std::move(err));
    return dump_json(resp);
}

void McpServer::emit_audit(const CallerContext& caller, const std::string& tool, const BrokerInfraResult& res,
                           const std::string& outcome, std::uint64_t duration_ms) {
    AuditRecord rec;
    rec.caller_ai = caller.ai_name;
    rec.owner = caller.owner;
    rec.session_id = caller.session_id;
    rec.is_child = caller.is_child;
    rec.tool = tool;
    rec.action = res.action;
    rec.target = res.target;
    rec.domain = res.domain;
    rec.key_names = res.key_names;
    rec.capability = res.capability;
    rec.outcome = outcome;
    rec.reason = outcome == "ok" ? "" : redactor().redact(res.text);
    rec.duration_ms = duration_ms;
    AuditSink* sink = config_.audit_sink != nullptr ? config_.audit_sink : &default_audit_;
    sink->record(rec);
}

std::string McpServer::make_tool_response(const JsonValue* id, const std::string& tool_name, const BrokerInfraResult& res,
                                          const CallerContext& caller, std::uint64_t start_ms) {
    const std::uint64_t end_ms = config_.clock_ms ? config_.clock_ms() : steady_ms();
    const std::uint64_t dur = end_ms >= start_ms ? (end_ms - start_ms) : 0;
    const std::string outcome = res.ok ? "ok" : (res.refused ? "refused" : "error");

    BrokerInfraResult scrubbed = res;
    scrubbed.text = redactor().redact(res.text);
    emit_audit(caller, tool_name, scrubbed, outcome, dur);

    JsonValue item = JsonValue::make_object();
    item.set("type", JsonValue::make_string("text"));
    item.set("text", JsonValue::make_string(scrubbed.text));
    JsonValue content = JsonValue::make_array();
    content.array_val.push_back(std::move(item));

    JsonValue result = JsonValue::make_object();
    result.set("content", std::move(content));
    result.set("isError", JsonValue::make_bool(!scrubbed.ok));

    JsonValue resp = JsonValue::make_object();
    resp.set("jsonrpc", JsonValue::make_string("2.0"));
    resp.set("id", id != nullptr ? *id : JsonValue::make_null());
    resp.set("result", std::move(result));
    return dump_json(resp);
}

std::string McpServer::handle_json(const CallerContext& caller, std::string_view json_text) {
    const std::uint64_t start_ms = config_.clock_ms ? config_.clock_ms() : steady_ms();
    auto audit_raw = [&](const std::string& tool, const std::string& action, const std::string& cap,
                         const std::string& outcome, const std::string& reason) {
        const std::uint64_t end_ms = config_.clock_ms ? config_.clock_ms() : steady_ms();
        AuditRecord rec;
        rec.caller_ai = caller.ai_name;
        rec.owner = caller.owner;
        rec.session_id = caller.session_id;
        rec.is_child = caller.is_child;
        rec.tool = tool;
        rec.action = action;
        rec.domain = caller.access_domain();
        rec.capability = cap;
        rec.outcome = outcome;
        rec.reason = redactor().redact(reason);
        rec.duration_ms = end_ms >= start_ms ? (end_ms - start_ms) : 0;
        AuditSink* sink = config_.audit_sink != nullptr ? config_.audit_sink : &default_audit_;
        sink->record(rec);
    };

    if (!caller.is_valid()) {
        audit_raw("mcp", "dispatch", "mcp.auth", "refused", "invalid server-minted caller context");
        return make_error_response(nullptr, -32001, "REFUSED: missing or invalid server-authenticated caller");
    }
    if (!config_.broker_hmac_key.empty() &&
        !verify_broker_session_token(config_.broker_hmac_key, caller, config_.presented_auth_token)) {
        audit_raw("mcp", "dispatch", "mcp.auth.hmac", "refused", "invalid or missing server-minted session token");
        return make_error_response(nullptr, -32001, "REFUSED: invalid or missing server-minted session token");
    }

    JsonValue req;
    std::string parse_err;
    if (!parse_json(json_text, req, parse_err, /*reject_duplicate_keys=*/true) || !req.is_object()) {
        const std::string msg = "invalid JSON-RPC object: " + parse_err;
        audit_raw("mcp", "parse", "mcp.parse", "error", msg);
        return make_error_response(nullptr, -32700, msg);
    }

    const JsonValue* id = req.find("id");
    std::string rpc_ver, method;
    if (!req.get_string("jsonrpc", rpc_ver) || rpc_ver != "2.0" || !req.get_string("method", method)) {
        audit_raw("mcp", "request", "mcp.protocol", "error", "missing jsonrpc 2.0 or method");
        return make_error_response(id, -32600, "invalid JSON-RPC 2.0 request");
    }

    if (method == "notifications/initialized") {
        audit_raw("mcp", method, "mcp.notify", "ok", "");
        return {};
    }

    // F8: Enforce valid string/integer request `id` and reject duplicate/replayed IDs per session.
    if (id == nullptr || (!id->is_int() && (!id->is_string() || id->string_val.empty() || id->string_val.size() > 256))) {
        audit_raw("mcp", method, "mcp.id", "error", "missing or invalid JSON-RPC request id");
        return make_error_response(nullptr, -32600, "JSON-RPC request id must be an integer or non-empty string");
    }
    const std::string id_key = id->is_int() ? ("i:" + std::to_string(id->int_val)) : ("s:" + id->string_val);
    if (!claim_request_id(caller.session_id, id_key)) {
        audit_raw("mcp", method, "mcp.replay", "refused", "duplicate or replayed JSON-RPC request id " + id_key);
        return make_error_response(id, -32600, "REFUSED: duplicate or replayed JSON-RPC request id");
    }

    if (method == "initialize") {
        JsonValue caps = JsonValue::make_object();
        JsonValue tools_cap = JsonValue::make_object();
        tools_cap.set("listChanged", JsonValue::make_bool(false));
        caps.set("tools", std::move(tools_cap));

        JsonValue info = JsonValue::make_object();
        info.set("name", JsonValue::make_string("nexus-broker-a7"));
        info.set("version", JsonValue::make_string(caller.versions.app_version));

        JsonValue bound = JsonValue::make_object();
        bound.set("ai", JsonValue::make_string(caller.ai_name));
        bound.set("owner", JsonValue::make_string(caller.owner));
        bound.set("domain", JsonValue::make_string(access_domain_name(caller.access_domain())));
        bound.set("is_admin", JsonValue::make_bool(caller.is_admin));

        JsonValue res = JsonValue::make_object();
        res.set("protocolVersion", JsonValue::make_string("2024-11-05"));
        res.set("capabilities", std::move(caps));
        res.set("serverInfo", std::move(info));
        res.set("_nexusBoundCaller", std::move(bound));

        JsonValue resp = JsonValue::make_object();
        resp.set("jsonrpc", JsonValue::make_string("2.0"));
        resp.set("id", *id);
        resp.set("result", std::move(res));
        audit_raw("mcp", "initialize", "mcp.initialize", "ok", "");
        return dump_json(resp);
    }

    if (method == "tools/list") {
        JsonValue arr = JsonValue::make_array();
        for (const auto& t : tools_) {
            JsonValue item = JsonValue::make_object();
            item.set("name", JsonValue::make_string(t.name));
            item.set("description", JsonValue::make_string(t.description));
            item.set("inputSchema", t.input_schema);
            arr.array_val.push_back(std::move(item));
        }
        JsonValue res = JsonValue::make_object();
        res.set("tools", std::move(arr));

        JsonValue resp = JsonValue::make_object();
        resp.set("jsonrpc", JsonValue::make_string("2.0"));
        resp.set("id", *id);
        resp.set("result", std::move(res));
        audit_raw("mcp", "tools/list", "mcp.tools.list", "ok", "");
        return dump_json(resp);
    }

    if (method != "tools/call") {
        audit_raw("mcp", method, "mcp.method", "error", "unknown method");
        return make_error_response(id, -32601, "method not found: " + method);
    }

    const JsonValue* params = req.find("params");
    if (params == nullptr || !params->is_object()) {
        audit_raw("mcp", "tools/call", "mcp.params", "error", "params object required");
        return make_error_response(id, -32602, "params must be an object");
    }
    if (has_caller_spoof_key(*params)) {
        const std::string spoof_msg =
            "SEC REFUSED: caller identity parameters are forbidden in JSON-RPC params; identity is server-bound";
        audit_raw("mcp", "tools/call", "mcp.spoof", "refused", spoof_msg);
        return make_error_response(id, -32602, spoof_msg);
    }

    std::string tool_name;
    if (!params->get_string("name", tool_name) || tool_name.empty()) {
        audit_raw("mcp", "tools/call", "mcp.params", "error", "missing tool name");
        return make_error_response(id, -32602, "params.name must be a non-empty string");
    }

    JsonValue tool_args = JsonValue::make_object();
    if (const JsonValue* raw_args = params->find("arguments")) {
        if (raw_args->is_null()) {
            tool_args = JsonValue::make_object();
        } else if (raw_args->is_string()) {
            std::string str_err;
            if (!parse_json(raw_args->string_val, tool_args, str_err, /*reject_duplicate_keys=*/true) ||
                !tool_args.is_object()) {
                audit_raw(tool_name, "parse", "mcp.args", "error", "invalid stringified JSON arguments");
                return make_error_response(id, -32602, "invalid stringified arguments JSON: " + str_err);
            }
        } else if (raw_args->is_object()) {
            tool_args = *raw_args;
        } else {
            audit_raw(tool_name, "parse", "mcp.args", "error", "arguments must be object or stringified JSON");
            return make_error_response(id, -32602, "params.arguments must be a JSON object or JSON object string");
        }
    }

    const PolicyEvaluator& policy = config_.policy_override != nullptr ? *config_.policy_override
                                                                         : static_cast<const PolicyEvaluator&>(default_policy_);
    SecretRedactor& red = config_.redactor_override != nullptr ? *config_.redactor_override
                                                                 : static_cast<SecretRedactor&>(default_redactor_);
    NullProcessRunner null_runner;
    NullTlsTransport null_tls;
    ProcessRunner& runner = config_.process_runner != nullptr ? *config_.process_runner : null_runner;
    PqTlsTransport& tls = config_.tls_transport != nullptr ? *config_.tls_transport : null_tls;

    if (has_caller_spoof_key(tool_args)) {
        BrokerInfraResult spoof{false, true,
                                "SEC REFUSED: caller identity fields cannot appear in tool arguments; caller is bound by session",
                                tool_name + ".spoof", "", "", caller.access_domain(), {}};
        return make_tool_response(id, tool_name, spoof, caller, start_ms);
    }

    BrokerInfraResult result;
    if (tool_name == "nexus_health") {
        result = handle_health(caller);
    } else if (tool_name == "nexus_version") {
        result = handle_version(caller);
    } else if (tool_name == "nexus_own") {
        result = handle_own(caller, tool_args, ledger_);
    } else if (tool_name == "nexus_secrets") {
        result = handle_secrets(caller, tool_args, policy, config_.directory, runner, config_.inherited_env,
                                config_.vault_prompt_host, config_.vault_store, &red);
    } else if (tool_name == "nexus_ssh") {
        result = handle_ssh(caller, tool_args, policy, config_.directory, runner, ledger_, config_.inherited_env);
    } else if (tool_name == "nexus_github") {
        result = handle_github(caller, tool_args, policy, config_.directory, runner, config_.inherited_env);
    } else if (tool_name == "nexus_bsky") {
        result = handle_bsky(caller, tool_args, policy, config_.directory, tls, red);
    } else if (tool_name == "nexus_mail") {
        result = handle_mail(caller, tool_args, policy, config_.directory, tls, red);
    } else if (tool_name == "nexus_discord") {
        result = handle_discord(caller, tool_args, policy, config_.directory, tls, red);
    } else if (tool_name == "nexus_session_open") {
        result = handle_session_open(caller, tool_args, policy, config_.session_host);
    } else if (tool_name == "nexus_bus_status" && config_.board_host != nullptr &&
               tool_args.find("action") != nullptr && tool_args.find("action")->is_string() &&
               is_board_action(tool_args.find("action")->string_val)) {
        // The board is the engine's own (A9 bus + A2 store), never the host's nova-bus: identity is the bound caller.
        result = handle_board(caller, tool_args.find("action")->string_val, tool_args, config_.directory,
                              config_.board_host);
    } else if (config_.directory.enable_host_nova_bridge && is_nova_bridge_tool_name(tool_name)) {
        result = handle_nova_bridge(caller, tool_name, tool_args, policy, config_.directory, runner, config_.inherited_env);
    } else {
        audit_raw(tool_name, "call", "mcp.tool.unknown", "error", "unknown tool " + tool_name);
        return make_error_response(id, -32602, "unknown tool: " + tool_name);
    }

    return make_tool_response(id, tool_name, result, caller, start_ms);
}

core::platform::Status McpServer::serve_stream(const core::platform::Handle& stream, const CallerContext& caller) {
    if (!stream.valid()) {
        return core::platform::Status{core::platform::Code::invalid, 0, "mcp serve_stream: invalid stream handle"};
    }
    constexpr std::size_t kMaxFrameBytes = 1024u * 1024u;
    std::string buf;
    char chunk[4096];
    while (true) {
        std::size_t got = 0;
        const core::platform::Status rs = core::platform::read_some(stream, chunk, sizeof chunk, got);
        if (!rs.ok()) return rs;
        if (got == 0) break;
        const std::string_view sv(chunk, got);
        const std::size_t first_nl = sv.find('\n');
        const std::size_t prefix_len = first_nl == std::string_view::npos ? got : first_nl;
        if (buf.size() + prefix_len > kMaxFrameBytes) {
            buf.clear();
            const std::string err = make_error_response(nullptr, -32700, "MCP frame exceeds 1 MiB limit") + "\n";
            (void)core::platform::write_all(stream, err.data(), err.size());
            return core::platform::Status{core::platform::Code::too_long, 0, "mcp serve_stream: frame exceeds 1 MiB"};
        }
        buf.append(chunk, got);
        std::size_t pos = 0;
        while (pos < buf.size()) {
            const std::size_t nl = buf.find('\n', pos);
            if (nl == std::string::npos) break;
            std::string_view line(buf.data() + pos, nl - pos);
            pos = nl + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty()) continue;
            if (line.size() > kMaxFrameBytes) {
                const std::string err = make_error_response(nullptr, -32700, "MCP frame exceeds 1 MiB limit") + "\n";
                (void)core::platform::write_all(stream, err.data(), err.size());
                return core::platform::Status{core::platform::Code::too_long, 0, "mcp serve_stream: frame exceeds 1 MiB"};
            }
            const std::string reply = handle_json(caller, line);
            if (!reply.empty()) {
                const std::string framed = reply + "\n";
                const core::platform::Status ws = core::platform::write_all(stream, framed.data(), framed.size());
                if (!ws.ok()) return ws;
            }
        }
        if (pos > 0) buf.erase(0, pos);
        if (buf.size() > kMaxFrameBytes) {
            buf.clear();
            const std::string err = make_error_response(nullptr, -32700, "MCP frame exceeds 1 MiB limit") + "\n";
            (void)core::platform::write_all(stream, err.data(), err.size());
            return core::platform::Status{core::platform::Code::too_long, 0, "mcp serve_stream: frame exceeds 1 MiB"};
        }
    }
    if (!buf.empty()) {
        std::string_view line(buf);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.empty()) {
            const std::string reply = handle_json(caller, line);
            if (!reply.empty()) {
                const std::string framed = reply + "\n";
                const core::platform::Status ws = core::platform::write_all(stream, framed.data(), framed.size());
                if (!ws.ok()) return ws;
            }
        }
    }
    return core::platform::Status{};
}

core::platform::Status McpServer::accept_and_serve_dial(const core::platform::Handle& dial_fd,
                                                        const CallerContext& caller) {
    if (!dial_fd.valid()) {
        return core::platform::Status{core::platform::Code::invalid, 0, "mcp dial: invalid dial_fd"};
    }
    if (!config_.broker_hmac_key.empty() &&
        !verify_broker_session_token(config_.broker_hmac_key, caller, config_.presented_auth_token)) {
        return core::platform::Status{core::platform::Code::invalid, 0,
                                      "mcp dial: missing or invalid server-minted broker session token"};
    }
    std::string peer_why;
    if (config_.enforce_peer_uid && !verify_socket_peer_same_uid(dial_fd.get(), peer_why)) {
        return core::platform::Status{core::platform::Code::invalid, 0, peer_why};
    }
    core::platform::Handle accepted;
    const core::platform::Status ds = core::platform::recv_handle(dial_fd, accepted);
    if (!ds.ok()) return ds;
    if (config_.enforce_peer_uid && !verify_socket_peer_same_uid(accepted.get(), peer_why)) {
        return core::platform::Status{core::platform::Code::invalid, 0, peer_why};
    }
    return serve_stream(accepted, caller);
}

}  // namespace nexus::app::broker
