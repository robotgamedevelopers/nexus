#include <memory>
// nexus application, layer A7: MCP JSON-RPC 2.0 server over Core Layer 1 streams, caller identity, audit, redaction.
#include "app/broker/mcp_server.h"
#include "app/broker/batch_tool.h"

#include <algorithm>
#include <chrono>
#include <initializer_list>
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
    "directory, 10 MB each); board read, board save (copies its files into your work directory, never over one; "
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

// Timed messages (docs/notes.md, "Wakes" and "Timers"): v1's words and argument grammar.
constexpr const char* kTimedSendDesc =
    "Send to another AI, or to yourself. To have it arrive later, as a turn at that time (never inside a turn), give at "
    "(a UTC time, such as 2026-12-02T16:45Z) or in (a duration, such as 40m, 2h or 1h30m), at most 30 days ahead: to "
    "yourself (a wake, a note to your future self) or to one AI of this nexus. With key (a slug, such as ci-watch), it "
    "replaces a pending one of yours with that key: set a timer again rather than stacking them. With every (a "
    "duration, 5m to 30d) and a key it repeats, first at at or in if given, else one every from now, then on that "
    "cadence (times missed while you were busy come as one).";
constexpr const char* kTimedStatusDesc =
    "Inspect the message bus; scheduled lists your timed messages (the ones you set and the ones set for you), a timer "
    "with every and its next time; cancel (with id) takes one back, or stops a timer for good.";
#define NEXUS_TIMED_SEND_PROPS \
    R"("at":{"type":"string","pattern":"^[0-9]{4}-[0-9]{2}-[0-9]{2}[T ][0-9]{2}:[0-9]{2}(?::[0-9]{2})?Z$"},)" \
    R"("in":{"type":"string","pattern":"^(?:[0-9]{1,7}[smhd])+$"},)" \
    R"("every":{"type":"string","pattern":"^(?:[0-9]{1,7}[smhd])+$"},)" \
    R"("key":{"type":"string","pattern":"^[a-z0-9][a-z0-9-]{0,63}$"})"
constexpr const char* kTimedSendSchemaBridge =
    R"({"type":"object","properties":{"to":{"oneOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"subject":{"type":"string"},"body":{"type":"string"},"re":{"type":"string"},)" NEXUS_TIMED_SEND_PROPS R"(},"required":["to","subject","body"],"additionalProperties":false})";
constexpr const char* kTimedSendSchema =
    R"({"type":"object","properties":{"to":{"type":"string"},"subject":{"type":"string"},"body":{"type":"string"},)" NEXUS_TIMED_SEND_PROPS R"(},"required":["to","subject","body"],"additionalProperties":false})";
#undef NEXUS_TIMED_SEND_PROPS
// Advertise the actions with a backend under one shared status tool.
ToolSpec bus_status_tool(bool bridge, bool timers, bool board, bool peer = false) {
    auto tool = make_tool("nexus_bus_status", "",
        R"({"type":"object","properties":{"action":{"type":"string","enum":[]},"id":{"type":"string"}},"additionalProperties":false})");
    auto& schema = tool.input_schema;
    if (!bridge) {
        auto required = JsonValue::make_array();
        required.array_val.push_back(JsonValue::make_string("action"));
        schema.set("required", std::move(required));
    }
    auto& props = *schema.mutable_find("properties");
    auto add_actions = [&](std::initializer_list<const char*> actions) {
        auto& values = props.mutable_find("action")->mutable_find("enum")->array_val;
        for (const auto* action : actions) values.push_back(JsonValue::make_string(action));
    };
    auto strings = JsonValue::make_object();
    strings.set("type", JsonValue::make_string("array"));
    auto text = JsonValue::make_object();
    text.set("type", JsonValue::make_string("string"));
    strings.set("items", text);
    if (bridge) {
        tool.description = "Inspect nova-bus presence, pending queue, or agent status. ";
        add_actions({"who", "pending", "show"});
        props.set("args", strings);
    }
    if (peer) {
        tool.description = "Inspect the native bus roster (who) or the delivery of your own message (delivery with id). ";
        add_actions({"who", "delivery"});
    }
    if (timers) {
        tool.description += kTimedStatusDesc;
        add_actions({"scheduled", "cancel"});
        if (!bridge && !board && !peer) {
            props.mutable_find("id")->set("pattern", JsonValue::make_string(
                "^(?:nx-[1-9][0-9]*-[a-f0-9]{32}|n[wb]-(?:[0-9a-f]{16}-)?[1-9][0-9]{0,18})$"));
        }
    }
    if (board) {
        if (timers) tool.description += " ";
        tool.description += kBoardToolText;
        add_actions({"board", "board all", "board post", "board read", "board save", "board take"});
        props.set("text", text);
        props.set("to", text);
        props.set("name", text);
        strings.set("maxItems", JsonValue::make_int(20));
        props.set("attach", std::move(strings));
    }
    return tool;
}

BrokerInfraResult handle_peer_bus(const CallerContext& caller, const std::string& tool, const JsonValue& args,
                                  const PolicyEvaluator& policy, PeerBusHost& host) {
    const bool writes = tool == "nexus_bus_send";
    std::string action = writes ? "send" : "";
    std::string target, subject, body, reply_to;
    auto answer = [&](const DutyAnswer& result, const std::string& capability) {
        return BrokerInfraResult{result.ok, !result.ok, result.text, capability, target, action,
                                 caller.access_domain(), {}};
    };
    static const std::set<std::string_view> send_keys = {"to", "subject", "body", "re"};
    static const std::set<std::string_view> status_keys = {"action", "id"};
    const auto& keys = writes ? send_keys : status_keys;
    for (const auto& item : args.object_val) {
        if (!keys.count(item.first) || !item.second.is_string()) {
            return answer({false, tool + ": unexpected or invalid argument '" + item.first + "'."}, "bus.peer");
        }
    }
    if (writes) {
        if (!args.get_string("to", target) || target.empty() || !args.get_string("subject", subject) ||
            !args.get_string("body", body)) {
            return answer({false, "Give to, subject and body for the peer message."}, "bus.peer.send");
        }
        args.get_string("re", reply_to);
    } else {
        args.get_string("action", action);
        args.get_string("id", target);
        if (action != "who" && action != "delivery") {
            return answer({false, "Give action as who or delivery."}, "bus.peer");
        }
        if ((action == "delivery" && target.empty()) || (action == "who" && args.find("id") != nullptr)) {
            return answer({false, "Give a message id with delivery."}, "bus.peer." + action);
        }
    }
    const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, tool, action, target, writes, args});
    if (!decision.allowed) {
        return BrokerInfraResult{false, true, decision.reason, decision.capability, target, action, decision.domain, {}};
    }
    return answer(writes ? host.peer_send(caller, target, subject, body, reply_to)
                         : host.peer_status(caller, action, target), decision.capability);
}

// `account_is_argument`: nexus_ask_secret's account is the one it asks about, checked against the caller's own.
bool has_caller_spoof_key(const JsonValue& params, bool account_is_argument = false) {
    if (!params.is_object()) return false;
    static const std::set<std::string_view> kSpoof = {
        "caller", "ai", "ai_name", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
        "workspace_org", "is_child", "identity", "as", "from",
    };
    for (const auto& kv : params.object_val) {
        if (kSpoof.count(kv.first) && !(account_is_argument && kv.first == "account")) return true;
    }
    return false;
}

// origin/main drivers/rpc/nexus_rpc/tools.json, nexus_config (ce84b33be). AIs call this from habit,
// so the listed words and fields stay main's. Main has no args property; nova-config's argv is nexus_registry.
constexpr const char* kNexusConfigDescription =
    "Query the fleet records or change one with an explicit capability. Actions include machine, service, friend, harness, model, provider and rented followed by list, show, add, set or remove. Run operator-defined fleet jobs with action fleet apply, fleet status, or fleet cancel. Supply name (profile) and a unique runId; reuse the ID to retry. Use fleet targets to list approval digests for the inventory. Also supports fleet commit-guard (name is HEAD, a commit hash or a commit range in the session project), fleet rented (hourly costs and overdue rentals), history, inventory and friend watch (current directory).";
constexpr const char* kNexusConfigSchema =
    R"({"type":"object","required":["action"],"additionalProperties":false,"properties":{"action":{"type":"string"},"kind":{"type":"string"},"name":{"type":"string"},"reason":{"type":"string"},"since":{"type":"string"},"runId":{"type":"string"},"fields":{"type":"object","additionalProperties":{"type":"string"}},"after":{"type":"integer","minimum":0},"waitSeconds":{"type":"integer","minimum":0,"maximum":8},"dryRun":{"type":"boolean"},"limit":{"type":"integer","minimum":0}}})";

}  // namespace

std::vector<ToolSpec> build_broker_tool_registry(bool include_nova_bridge, bool include_timers, bool include_board,
                                                 bool include_peer_bus) {
    std::vector<ToolSpec> tools;
    tools.push_back(make_tool("nexus_health", "Check before long work, in one short answer: tools status, bus delivery, sub-agent slots, and session meter (context, tokens, cost, quota).", R"({"type":"object","properties":{},"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_version", "Show the running nexus server and connected client build versions.", R"({"type":"object","properties":{},"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_own", "Your ledger of work in flight: declare, release, or list declared work.", R"({"type":"object","properties":{"action":{"type":"string","enum":["declare","release","list"]},"id":{"type":"string"},"what":{"type":"string"},"until":{"type":"string"},"how_to_stop":{"type":"string"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_secrets", "Use account secrets; exec requires a non-child admin AI seat.", R"({"type":"object","properties":{"action":{"type":"string","enum":["names","init","seat add","seat list","seat remove","set","grant","exec"]},"name":{"type":"string"},"seat":{"type":"string"},"publicKey":{"type":"string"},"names":{"type":"array","items":{"type":"string"}},"only":{"type":"array","items":{"type":"string"}},"command":{"type":"array","items":{"type":"string"}},"cwd":{"type":"string"},"timeoutSeconds":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_ssh", "Run command or copy files over post-quantum SSH as this AI's owner-scoped vault key. login sends command as written to a deploy login routed for you (host, login) and waits.", R"({"type":"object","properties":{"action":{"type":"string","enum":["run","wait","copy_to","copy_from","login"]},"host":{"type":"string"},"command":{"type":"string","description":"For run: the shell command on the machine. For login: the gate's verb and arguments"},"job":{"type":"string"},"login":{"type":"string","description":"For login: its user"},"timeoutSeconds":{"type":"integer","minimum":0},"path":{"type":"string","description":"For copy_to: the file to send. For copy_from: where it lands. For login: its stdin"},"remote":{"type":"string"}},"required":["action","host"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_github", "Run GitHub CLI with SEC-02 policy enforcement and central isolated credentials.", R"({"type":"object","properties":{"args":{"type":"array","items":{"type":"string"},"minItems":1},"timeoutSeconds":{"type":"integer"}},"required":["args"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_bsky", "Use this AI's own server-held Bluesky account over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["timeline","notifications","post","reply","follow"]},"text":{"type":"string"},"uri":{"type":"string"},"cid":{"type":"string"},"actor":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_mail", "List, read, send, or reply using this AI's own server-held Mox mailbox over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["list","read","send","reply"]},"folder":{"type":"string"},"uid":{"type":"string"},"to":{"type":"array","items":{"type":"string"}},"subject":{"type":"string"},"body":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_discord", "Use this AI's own server-held Discord bot over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["guilds","channels","read","send","reply","react"]},"guild_id":{"type":"string"},"channel_id":{"type":"string"},"message_id":{"type":"string"},"text":{"type":"string"},"emoji":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_ui", "Change how the person's nexus window looks and behaves, live, only when they asked in this session in their own words. Edits their own layer of the window on the server's machine, checked by the window's validator (a refusal says why; locked rules are refused): show [key], set key value who, unset key who, undo who, history. key is a dotted path (ui_colors.clock_ink); value is JSON or a bare word. Use unset to restore a setting to its default, or undo to revert the last change.", R"({"type":"object","properties":{"action":{"type":"string","enum":["show","set","unset","undo","history"]},"key":{"type":"string","maxLength":256},"value":{"type":"string","maxLength":16384},"who":{"type":"string","maxLength":256}},"required":["action"],"additionalProperties":false})"));
    if (include_nova_bridge) {
        static constexpr const char* kBridgeSchema = R"({"type":"object","properties":{"action":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"timeoutSeconds":{"type":"integer"}},"additionalProperties":false})";
        static constexpr const char* kFleetSchema = R"({"type":"object","properties":{"action":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"secrets":{"type":"array","items":{"type":"string"},"description":"secret names put in its environment, as nexus_secrets exec only"},"timeoutSeconds":{"type":"integer"}},"additionalProperties":false})";
        tools.push_back(make_tool("nexus_tools", "Inspect Day-1 bridged nova-tools and nova-sprint verbs.", R"({"type":"object","properties":{"action":{"type":"string"},"tool":{"type":"string"},"name":{"type":"string"},"full":{"type":"boolean"}},"additionalProperties":false})"));
        if (include_timers) {
            tools.push_back(make_tool("nexus_bus_send", kTimedSendDesc, kTimedSendSchemaBridge));
        } else {
            tools.push_back(make_tool("nexus_bus_send", "Send a nova-bus message with server-pinned --as identity.", R"({"type":"object","properties":{"to":{"oneOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"subject":{"type":"string"},"body":{"type":"string"},"re":{"type":"string"}},"required":["to","subject","body"],"additionalProperties":false})"));
        }
        tools.push_back(bus_status_tool(true, include_timers, include_board));
        tools.push_back(make_tool("nexus_cairn", "Run nova-cairn session cairn and memory index operations.", kBridgeSchema));
        tools.push_back(make_tool("nexus_config", kNexusConfigDescription, kNexusConfigSchema));
        tools.push_back(make_tool("nexus_registry", "nova-config: the fleet's registry of machines, services, friends, harnesses, providers, models and rented machines, and its history. Give nova-config's arguments in args, e.g. [\"machine\", \"list\", \"--json\"], [\"rented\", \"set\", \"box\", \"--return_by\", \"2026-12-01T00:00:00Z\"] or [\"history\", \"--max\", \"20\"]; [\"help\"] lists every verb. Every AI may read: help, schema, inventory, history, <kind> list, <kind> show (friend watch streams, so it is refused: list again instead). inventory alone answers a small summary (each group and its hosts); [\"inventory\", \"--group\", <group>] or [\"inventory\", \"--hosts\", \"a,b\"] answers with just those hosts' variables, [\"inventory\", \"--host\", <name>] is one host's, and [\"inventory\", \"--list\"] is the whole inventory (over 100 KB). A write (add, set, remove) needs the admin mark or the registry.<kind>.<op> capability, and is recorded under your name; --pg, --actor and --output are set by nexus. The output and exit status are nova-config's own.", R"J({"type":"object","required":["args"],"properties":{"args":{"type":"array","items":{"type":"string"},"minItems":1},"timeoutSeconds":{"type":"integer","minimum":1,"description":"How long nova-config may run before it is stopped (default 120; no upper limit)"}},"additionalProperties":false})J"));
        tools.push_back(make_tool("nexus_sprint", "Run nova-sprint v2 coordinator and worker verbs with server-pinned --as identity.", kBridgeSchema));
        tools.push_back(make_tool("nexus_fleet", "Run nova-fleet inventory, health, and play operations.", kFleetSchema));
        tools.push_back(make_tool("nexus_reserve", "Manage fleet machine reservations via nova-reserve.", kBridgeSchema));
        tools.push_back(make_tool("nexus_sandbox", "Check, probe, or run nova-sandbox confinement.", kBridgeSchema));
        tools.push_back(make_tool("nexus_roadmap", "Check or render ROADMAP.md tables via nova-roadmap.", kBridgeSchema));
        tools.push_back(make_tool("nexus_go_cache_clean", "Clean or dry-run Go build caches via nova-go-cache-clean.", kBridgeSchema));
    } else if (include_timers || include_board || include_peer_bus) {
        if (include_timers || include_peer_bus) {
            ToolSpec send = make_tool("nexus_bus_send", include_timers ? kTimedSendDesc : "", include_timers
                                          ? kTimedSendSchema
                                          : R"({"type":"object","properties":{"to":{"type":"string"},"subject":{"type":"string"},"body":{"type":"string"}},"required":["to","subject","body"],"additionalProperties":false})");
            if (include_peer_bus) {
                send.description = "Send a peer message using this conversation's identity. " + send.description;
                JsonValue ref = JsonValue::make_object();
                ref.set("type", JsonValue::make_string("string"));
                send.input_schema.mutable_find("properties")->set("re", std::move(ref));
            }
            tools.push_back(std::move(send));
        }
        tools.push_back(bus_status_tool(false, include_timers, include_board, include_peer_bus));
    }
    return tools;
}

McpServer::McpServer(BrokerConfig config)
    : config_(std::move(config)),
      default_policy_(config_.directory),
      tools_(build_broker_tool_registry(config_.directory.enable_host_nova_bridge, config_.timer_port != nullptr,
                                        config_.board_host != nullptr, config_.peer_bus_host != nullptr)) {
    if (!config_.ui_layer_host) {
        tools_.erase(std::remove_if(tools_.begin(), tools_.end(),
                                    [](const ToolSpec& t) { return t.name == "nexus_ui"; }), tools_.end());
    }
    if (config_.ask_secret) tools_.push_back(make_tool("nexus_ask_secret", kAskSecretDescription, kAskSecretSchema));
    if (config_.duty_host != nullptr) {
        tools_.push_back(make_tool("nexus_duty", "Your presence, which only you set (docs/coming-back.md). on: work comes as always. available: messages come and wake you when idle, but never into a turn you are in. off: other AIs' messages wait, held by nexus, and their senders are told; the person's prompts still come. Coming back from off answers with your return summary. With no state, says your presence. until and note are what others see.", R"({"type":"object","properties":{"state":{"type":"string","enum":["on","available","off"]},"until":{"type":"string","pattern":"^(?:\\+[1-9][0-9]{0,5}[mh]|[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z)$"},"note":{"type":"string","minLength":1,"maxLength":200}},"additionalProperties":false})"));
    }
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

bool McpServer::can_use_child_batch(const CallerContext& caller) const {
    return !caller.is_child && config_.child_batch_tool && config_.child_batch_visible &&
           config_.child_batch_visible(caller);
}

void McpServer::forget_connection(const std::string& connection) {
    std::lock_guard<std::mutex> lock(id_mu_);
    seen_ids_by_session_.erase("conn:" + connection);
}

bool McpServer::claim_request_id(const CallerContext& caller, const std::string& id_key) {
    // A seat may hold a thousand connections, so each one's window is short.
    const std::size_t kMaxSeenPerSession = caller.connection.empty() ? 4096u : 64u;
    std::lock_guard<std::mutex> lock(id_mu_);
    SessionIdWindow& win =
        seen_ids_by_session_[caller.connection.empty() ? caller.session_id : "conn:" + caller.connection];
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
    const std::string outcome = res.ok && !res.audit_refused ? "ok" : res.refused || res.audit_refused ? "refused" : "error";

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

std::string McpServer::plan_and_run_broker_call(const CallerContext& caller, const std::string& tool_name,
                                                const JsonValue& tool_args, const JsonValue& request_id,
                                                std::uint64_t start_ms, std::shared_ptr<Reply> shared_reply) {
    const PolicyEvaluator& policy = config_.policy_override != nullptr ? *config_.policy_override
                                                                       : static_cast<const PolicyEvaluator&>(default_policy_);
    auto plan = std::make_shared<BrokerRunPlan>(
        tool_name == "nexus_ssh"
            ? plan_ssh(caller, tool_args, policy, config_.directory, config_.inherited_env,
                       config_.directory.supported_ssh_key_algorithms, /*copy_in_scratch=*/true)
            : plan_github(caller, tool_args, policy, config_.directory, config_.inherited_env));
    if (!plan->ready) return make_tool_response(&request_id, tool_name, plan->refusal, caller, start_ms);
    BrokerRunDone done = [this, caller, tool_name, request_id, start_ms, shared_reply, plan](const CommandOutput& out) {
        const BrokerInfraResult result =
            tool_name == "nexus_ssh" ? finish_ssh(caller, *plan, out, ledger_) : finish_github(*plan, out);
        if (*shared_reply) {
            auto fn = std::move(*shared_reply);
            *shared_reply = {};
            fn(make_tool_response(&request_id, tool_name, result, caller, start_ms));
        }
    };
    std::string why;
    if (config_.broker_run(caller, *plan, std::move(done), why)) return {};
    const BrokerInfraResult refused{false, true, "REFUSED: " + why, plan->capability, plan->target, plan->action,
                                    plan->domain, plan->key_names};
    return make_tool_response(&request_id, tool_name, refused, caller, start_ms);
}

std::string McpServer::handle_json(const CallerContext& caller, std::string_view json_text, Reply reply) {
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

    // As v1 (project_tools.py): a notification is never answered.
    if (method == "notifications/initialized" || (id == nullptr && method.rfind("notifications/", 0) == 0)) {
        audit_raw("mcp", method, "mcp.notify", "ok", "");
        return {};
    }

    // F8: Enforce valid string/integer request `id` and reject duplicate/replayed IDs per session.
    if (id == nullptr || (!id->is_int() && (!id->is_string() || id->string_val.empty() || id->string_val.size() > 256))) {
        audit_raw("mcp", method, "mcp.id", "error", "missing or invalid JSON-RPC request id");
        return make_error_response(nullptr, -32600, "JSON-RPC request id must be an integer or non-empty string");
    }
    const std::string id_key = id->is_int() ? ("i:" + std::to_string(id->int_val)) : ("s:" + id->string_val);
    if (!claim_request_id(caller, id_key)) {
        audit_raw("mcp", method, "mcp.replay", "refused", "duplicate or replayed JSON-RPC request id " + id_key);
        return make_error_response(id, -32600, "REFUSED: duplicate or replayed JSON-RPC request id");
    }

    if (method == "ping") {  // as v1: an empty result
        JsonValue resp = JsonValue::make_object();
        resp.set("jsonrpc", JsonValue::make_string("2.0"));
        resp.set("id", *id);
        resp.set("result", JsonValue::make_object());
        return dump_json(resp);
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
        auto append = [&](const ToolSpec& t) {
            JsonValue item = JsonValue::make_object();
            item.set("name", JsonValue::make_string(t.name));
            item.set("description", JsonValue::make_string(t.description));
            item.set("inputSchema", t.input_schema);
            arr.array_val.push_back(std::move(item));
        };
        for (const auto& t : tools_) append(t);
        if (can_use_child_batch(caller)) {
            static const ToolSpec batch_spec = child_batch_tool_spec();
            append(batch_spec);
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

    if (has_caller_spoof_key(tool_args, tool_name == "nexus_ask_secret" && config_.ask_secret)) {
        BrokerInfraResult spoof{false, true,
                                "SEC REFUSED: caller identity fields cannot appear in tool arguments; caller is bound by session",
                                tool_name + ".spoof", "", "", caller.access_domain(), {}};
        return make_tool_response(id, tool_name, spoof, caller, start_ms);
    }

    if (tool_name == "nexus_ask_secret" && config_.ask_secret) {
        AskSecretRequest ask;
        std::string refusal;
        // A refusal is the tool's text like any other answer, never a tool error, as v1's.
        const auto said = [caller](std::string text, std::string account) {
            BrokerInfraResult r{true, false, std::move(text), "secrets.ask", std::move(account), "ask", caller.access_domain(), {}};
            r.audit_refused = r.text != "stored";
            return r;
        };
        if (!read_ask_secret(tool_args, ask, refusal)) {
            return make_tool_response(id, tool_name, said(refusal, {}), caller, start_ms);
        }
        if (!reply) return make_error_response(id, -32603, "This transport does not support deferred replies");
        config_.ask_secret(caller, ask, [this, caller, said, tool_name, account = ask.account, request_id = *id, start_ms,
                                         reply = std::move(reply)](const std::string& text) {
            reply(make_tool_response(&request_id, tool_name, said(text, account), caller, start_ms));
        });
        return {};
    }

    if (tool_name == "nexus_child_batch") {
        if (can_use_child_batch(caller)) {
            std::string action;
            tool_args.get_string("action", action);
            if (action == "wait" && config_.child_batch_wait) {
                if (!reply) return make_error_response(id, -32603, "This transport does not support deferred replies");
                auto answer = [this, caller, tool_name, request_id = *id, start_ms,
                               reply = std::move(reply)](const BrokerInfraResult& result) {
                    reply(make_tool_response(&request_id, tool_name, result, caller, start_ms));
                };
                if (config_.child_batch_wait(caller, tool_args, std::move(answer))) return {};
            } else if (auto batch_result = config_.child_batch_tool(caller, tool_args)) {
                return make_tool_response(id, tool_name, *batch_result, caller, start_ms);
            }
        }
        audit_raw(tool_name, "call", "mcp.tool.unknown", "error", "unknown tool " + tool_name);
        return make_error_response(id, -32602, "unknown tool: " + tool_name);
    }

    if (config_.async_tool_call && reply) {
        auto shared_reply = std::make_shared<Reply>(std::move(reply));
        auto answer = [this, caller, tool_name, request_id = *id, start_ms, shared_reply](const BrokerInfraResult& result) {
            if (*shared_reply) {
                auto fn = std::move(*shared_reply);
                *shared_reply = {};
                fn(make_tool_response(&request_id, tool_name, result, caller, start_ms));
            }
        };
        if (config_.async_tool_call(caller, tool_name, tool_args, std::move(answer))) return {};
        reply = std::move(*shared_reply);
    }

    if ((tool_name == "nexus_ssh" || tool_name == "nexus_github") && config_.broker_run && reply) {
        // Row 1.12: planned here, run by the host's walled runner off the loop as the broker's own run, finished
        // here when it ends. A copy is staged in the run's scratch directory by the runner's worker.
        auto shared_reply = std::make_shared<Reply>(std::move(reply));
        std::string ssh_action;
        tool_args.get_string("action", ssh_action);
        // A deploy login (action login) is no fleet machine: v1 reads no registry for it.
        if (tool_name == "nexus_ssh" && ssh_action != "login" && config_.ssh_fleet_read) {
            // Part 4: the fleet is read off the loop first (v1 ssh_checked: the registry on every call), then the
            // call plans against it, on the loop, when the read ends.
            std::string host;
            tool_args.get_string("host", host);
            BrokerConfig::FleetReadDone on_fleet = [this, caller, tool_name, tool_args, request_id = *id, start_ms,
                                                    shared_reply](FleetSnapshot snap) {
                std::string now;
                if (!snap.ok) {
                    const BrokerInfraResult refused{false, true, snap.why, "ssh", snap.host, "", caller.access_domain(),
                                                    {}};
                    now = make_tool_response(&request_id, tool_name, refused, caller, start_ms);
                } else {
                    std::map<std::string, std::string> os_by_name;
                    std::map<std::string, SshHostEntry> hosts = ssh_hosts_from_rows(snap.rows, &os_by_name);
                    const SshHostEntry* entry = find_ssh_host(hosts, snap.host);
                    if (entry != nullptr && snap.here) {
                        const BrokerInfraResult refused{false, true, this_machine_words(snap.host), "ssh", snap.host,
                                                        "", caller.access_domain(), {}};
                        now = make_tool_response(&request_id, tool_name, refused, caller, start_ms);
                    } else {
                        config_.directory.ssh_hosts = hosts;
                        config_.directory.ssh_host_os = std::move(os_by_name);
                        default_policy_.set_ssh_hosts(std::move(hosts));
                        if (!snap.key_types.empty()) config_.directory.supported_ssh_key_algorithms = snap.key_types;
                        now = plan_and_run_broker_call(caller, tool_name, tool_args, request_id, start_ms, shared_reply);
                    }
                }
                if (!now.empty() && *shared_reply) {
                    auto fn = std::move(*shared_reply);
                    *shared_reply = {};
                    fn(std::move(now));
                }
            };
            std::string why;
            if (config_.ssh_fleet_read(caller, host, std::move(on_fleet), why)) return {};
            const BrokerInfraResult refused{false, true, "REFUSED: " + why, "ssh", host, "", caller.access_domain(), {}};
            return make_tool_response(id, tool_name, refused, caller, start_ms);
        }
        return plan_and_run_broker_call(caller, tool_name, tool_args, *id, start_ms, shared_reply);
    }

    BrokerInfraResult result;
    if (tool_name == "nexus_health") {
        result = handle_health(caller);
    } else if (tool_name == "nexus_version") {
        result = handle_version(caller, tool_args);
    } else if (tool_name == "nexus_own") {
        result = handle_own(caller, tool_args, ledger_);
        // The ledger is this server's own, whoever carries the caller's mail.
        if (result.ok && result.action == "list" && config_.peer_bus_host != nullptr && !caller.is_child) {
            const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, tool_name, "list", "", false, tool_args});
            if (!decision.allowed) {
                result = BrokerInfraResult{false, true, decision.reason, decision.capability, "", "list",
                                           decision.domain, {}};
            } else {
                // An AI the bus does not know still has what it declared, which `result` holds.
                if (DutyAnswer native = config_.peer_bus_host->peer_ledger(caller); native.ok) {
                    if (ledger_.list(caller.ai_name).empty()) {
                        result.text = native.text;
                    } else {
                        // What it declared is in flight too (v1 src/sync/ledger.cpp inFlight).
                        constexpr std::string_view kNothing = "\nNothing is in flight.";
                        if (const auto at = native.text.find(kNothing); at != std::string::npos) native.text.erase(at, kNothing.size());
                        result.text = native.text + "\n" + result.text;
                    }
                }
            }
        }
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
    } else if (tool_name == "nexus_ui") {
        result = handle_ui(caller, tool_args, policy, config_.ui_layer_host,
                           config_.utc_now ? config_.utc_now() : utc_now_iso8601());
    } else if (tool_name == "nexus_duty" && config_.duty_host != nullptr) {
        result = handle_duty(caller, tool_args, config_.duty_host);
    } else if (tool_name == "nexus_bus_status" && config_.board_host != nullptr &&
               tool_args.find("action") != nullptr && tool_args.find("action")->is_string() &&
               is_board_action(tool_args.find("action")->string_val)) {
        const std::string& action = tool_args.find("action")->string_val;
        const bool writes = action == "board post" || action == "board save" || action == "board take";
        const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, tool_name, action, "", writes, tool_args});
        if (decision.allowed) {
            BoardFileJob job;
            if (auto now = begin_board(caller, action, tool_args, config_.directory, config_.board_host, job)) {
                result = std::move(*now);
            } else {
                if (reply && config_.board_file_job) {
                    auto later = std::make_shared<Reply>(reply);
                    auto answer = [this, caller, tool_name, request_id = *id, start_ms, later](const BrokerInfraResult& r) {
                        if (!*later) return;
                        auto fn = std::exchange(*later, Reply{});
                        fn(make_tool_response(&request_id, tool_name, r, caller, start_ms));
                    };
                    if (config_.board_file_job(caller, job, std::move(answer))) return {};
                }
                const std::atomic<bool> never{false};
                job.work(never);
                result = job.finish();
                job = {};
                if (const auto files = config_.board_host->files()) files->remove_doomed();
            }
        } else {
            result = BrokerInfraResult{false, true, decision.reason, decision.capability, "", action,
                                       decision.domain, {}};
        }
    } else if (tool_name == "nexus_bus_send" && (config_.timer_port != nullptr || config_.directory.enable_host_nova_bridge) &&
               is_timer_send(tool_args)) {
        result = handle_timer_send(caller, tool_args, policy, config_.timer_port);
    } else if (tool_name == "nexus_bus_status" && (config_.timer_port != nullptr || config_.directory.enable_host_nova_bridge) &&
               is_timer_status(tool_args)) {
        result = handle_timer_status(caller, tool_args, policy, config_.timer_port);
    } else if (config_.peer_bus_host != nullptr && !config_.directory.enable_host_nova_bridge &&
               (tool_name == "nexus_bus_send" || tool_name == "nexus_bus_status")) {
        result = handle_peer_bus(caller, tool_name, tool_args, policy, *config_.peer_bus_host);
    } else if (config_.timer_port != nullptr && !config_.directory.enable_host_nova_bridge &&
               (tool_name == "nexus_bus_send" || tool_name == "nexus_bus_status")) {
        result = BrokerInfraResult{false, true,
                                   tool_name == "nexus_bus_send"
                                       ? "This nexus server answers only timed messages here: give at, in or every "
                                         "(with a key) to set one."
                                       : "Unknown bus action. For timers, use scheduled or cancel.",
                                   "bus.timer", "bus.timers", "", caller.access_domain(), {}};
    } else if (config_.directory.enable_host_nova_bridge && is_nova_bridge_tool_name(tool_name)) {
        result = handle_nova_bridge(caller, tool_name, tool_args, policy, config_.directory, runner, config_.inherited_env,
                                    &red);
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
