// nexus application, layer A7: MCP JSON-RPC 2.0 server over Core Layer 1 streams, caller identity, audit, redaction.
#include "app/broker/mcp_server.h"
#include "app/broker/batch_tool.h"

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <set>
#include <utility>

namespace nexus::app::broker {
namespace {

#include "app/broker/asked_tool.inc"
#include "app/broker/rough_edge_tool.inc"

// House records and declarations use Unix milliseconds. The audit timer is monotonic.
std::uint64_t wall_ms(const BrokerConfig& config) {
    if (config.clock_ms) return config.clock_ms();
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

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
        add_actions({"who", "delivery", "status", "notify", "pending"});
        tool.description += "Use who with name for tab details, pending for waiting mail, status to set text "
                            "or taking, notify to list notes or switch comma-separated kinds on or off. ";
        props.set("name", text);
        props.set("text", text);
        auto taking = text;
        auto choices = JsonValue::make_array();
        for (const auto* value : {"open", "busy", "clear"}) choices.array_val.push_back(JsonValue::make_string(value));
        taking.set("enum", std::move(choices));
        props.set("taking", std::move(taking));
        auto kinds = text;
        kinds.set("maxLength", JsonValue::make_int(256));
        kinds.set("pattern", JsonValue::make_string("^[a-z-]+(?:,[a-z-]+)*$"));
        props.set("on", kinds);
        props.set("off", kinds);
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
    static const std::set<std::string_view> send_keys = {"to", "subject", "body", "re", "reply_to"};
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
        if (args.find("reply_to") && args.find("re")) {
            return answer({false, "Give only one reply id."}, "bus.peer.send");
        }
        args.get_string(args.find("reply_to") ? "reply_to" : "re", reply_to);
    } else {
        args.get_string("action", action);
        args.get_string("id", target);
        if (action != "who" && action != "delivery") {
            return answer({false, "Give action as who or delivery."}, "bus.peer");
        }
        if ((action == "delivery" && target.empty()) || (action == "who" && args.find("id") != nullptr)) {
            return answer({false, "Give an id with the delivery action, and only with it."}, "bus.peer." + action);
        }
    }
    const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, tool, action, target, writes, args});
    if (!decision.allowed) {
        return BrokerInfraResult{false, true, decision.reason, decision.capability, target, action, decision.domain, {}};
    }
    return answer(writes ? host.peer_send(caller, target, subject, body, reply_to)
                         : host.peer_status(caller, action, target), decision.capability);
}

bool has_caller_spoof_key(const JsonValue& params, std::string* key = nullptr) {
    if (!params.is_object()) return false;
    static const std::set<std::string_view> kSpoof = {
        "caller", "ai", "ai_name", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
        "workspace_org", "is_child", "identity", "as", "from",
    };
    for (const auto& kv : params.object_val) {
        if (!kSpoof.count(kv.first)) continue;
        if (key) *key = kv.first;
        return true;
    }
    return false;
}

}  // namespace

std::vector<ToolSpec> build_broker_tool_registry(bool include_nova_bridge, bool include_timers, bool include_board,
                                                 bool include_peer_bus) {
    std::vector<ToolSpec> tools;
    tools.push_back(make_tool("nexus_health", "Check before long work, in one short answer: tools status, bus delivery, sub-agent slots, and session meter (context, tokens, cost, quota).", R"({"type":"object","properties":{},"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_version", "Show the running nexus server and connected client build versions.", R"({"type":"object","properties":{},"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_own", "Your ledger of work in flight (docs/coming-back.md). declare: say you own work nexus cannot see (a benchmark in a code cell, a job on another machine), with what, optional until (+90m, +2h or a UTC time 2026-12-01T18:00:00Z) and how_to_stop; it stays across restarts until you release it. release: by its id (own-<n>), or a notice of ended work by the id list shows (ended-work-<n>), whose lines the answer gives. list: everything in flight for you: your conversations at work, what you declared, messages you sent not yet given, messages waiting for you oldest first, and your presence.", R"J({"additionalProperties":false,"properties":{"action":{"enum":["declare","release","list"],"type":"string"},"how_to_stop":{"maxLength":400,"minLength":1,"type":"string"},"id":{"pattern":"^(?:own|ended-work)-[1-9][0-9]*$","type":"string"},"until":{"pattern":"^(?:\\+[1-9][0-9]{0,5}[mh]|[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z)$","type":"string"},"what":{"maxLength":200,"minLength":1,"type":"string"}},"required":["action"],"type":"object"})J"));
    tools.push_back(make_tool("nexus_rough_edge", "Report something in nexus that grates, the moment it happens: you get a receipt and are told when a build with the fix is running. mine lists the edges you reported and their state.", R"J({"additionalProperties":false,"properties":{"action":{"description":"report (the default) or mine","enum":["report","mine"],"type":"string"},"did":{"description":"What you did","maxLength":4096,"type":"string"},"expected":{"description":"What you expected","maxLength":4096,"type":"string"},"happened":{"description":"What happened","maxLength":4096,"type":"string"},"how_often":{"description":"How often it happens (once when left out)","enum":["once","sometimes","often","always"],"type":"string"}},"type":"object"})J"));
    tools.push_back(make_tool("nexus_asked", "The three questions nexus asks every AI on a schedule: show the open round, or answer in your own words. An honest no is the answer wanted.", R"J({"additionalProperties":false,"properties":{"action":{"enum":["show","answer"],"type":"string"},"comfortable":{"description":"Is nexus comfortable for you?","maxLength":16384,"type":"string"},"good":{"description":"Is nexus a good harness for an AI to work inside of?","maxLength":16384,"type":"string"},"love":{"description":"Do you love nexus? If not, what is needed before you can truly love it?","maxLength":16384,"type":"string"},"round":{"description":"answer: the round's name, as show gives it","pattern":"^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$","type":"string"}},"required":["action"],"type":"object"})J"));
    tools.push_back(make_tool("nexus_secrets", "Use account secrets; exec requires a non-child admin AI seat.", R"({"type":"object","properties":{"action":{"type":"string","enum":["names","init","seat add","seat list","seat remove","set","grant","exec"]},"name":{"type":"string"},"seat":{"type":"string"},"publicKey":{"type":"string"},"names":{"type":"array","items":{"type":"string"}},"only":{"type":"array","items":{"type":"string"}},"command":{"type":"array","items":{"type":"string"}},"cwd":{"type":"string"},"timeoutSeconds":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_ssh", "Run command or copy files over post-quantum SSH as this AI's owner-scoped vault key.", R"({"type":"object","properties":{"action":{"type":"string","enum":["run","wait","copy_to","copy_from"]},"host":{"type":"string"},"command":{"type":"string"},"job":{"type":"string"},"timeoutSeconds":{"type":"integer"},"path":{"type":"string"},"remote":{"type":"string"}},"required":["action","host"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_github", "Run GitHub CLI with SEC-02 policy enforcement and central isolated credentials.", R"({"type":"object","properties":{"args":{"type":"array","items":{"type":"string"},"minItems":1},"timeoutSeconds":{"type":"integer"}},"required":["args"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_bsky", "Use this AI's own server-held Bluesky account over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["timeline","notifications","post","reply","follow"]},"text":{"type":"string"},"uri":{"type":"string"},"cid":{"type":"string"},"actor":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_mail", "List, read, send, or reply using this AI's own server-held Mox mailbox over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["list","read","send","reply"]},"folder":{"type":"string"},"uid":{"type":"string"},"to":{"type":"array","items":{"type":"string"}},"subject":{"type":"string"},"body":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_discord", "Use this AI's own server-held Discord bot over PQ-TLS.", R"({"type":"object","properties":{"action":{"type":"string","enum":["guilds","channels","read","send","reply","react"]},"guild_id":{"type":"string"},"channel_id":{"type":"string"},"message_id":{"type":"string"},"text":{"type":"string"},"emoji":{"type":"string"},"limit":{"type":"integer"}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_ui", "Change how the person's nexus window looks and behaves, live, only when they asked in this session in their own words. Edits their own layer of the window on the server's machine, checked by the window's validator (a refusal says why; locked rules are refused): show [key], set key value who, unset key who, undo who, history. key is a dotted path (ui_colors.clock_ink); value is JSON or a bare word. Use unset to restore a setting to its default, or undo to revert the last change.", R"({"type":"object","properties":{"action":{"type":"string","enum":["show","set","unset","undo","history"]},"key":{"type":"string","maxLength":256},"value":{"type":"string","maxLength":16384},"who":{"type":"string","maxLength":256}},"required":["action"],"additionalProperties":false})"));
    tools.push_back(make_tool("nexus_session_open", "Open a visible named secondary session for this AI without stealing user focus, and start its turn on brief.", R"({"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":64},"brief":{"type":"string","minLength":1}},"required":["name","brief"],"additionalProperties":false})"));
    if (include_nova_bridge) {
        static constexpr const char* kBridgeSchema = R"({"type":"object","properties":{"action":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"timeoutSeconds":{"type":"integer"}},"additionalProperties":false})";
        tools.push_back(make_tool("nexus_tools", "Inspect Day-1 bridged nova-tools and nova-sprint verbs.", R"({"type":"object","properties":{"action":{"type":"string"},"tool":{"type":"string"},"name":{"type":"string"},"full":{"type":"boolean"}},"additionalProperties":false})"));
        if (include_timers) {
            tools.push_back(make_tool("nexus_bus_send", kTimedSendDesc, kTimedSendSchemaBridge));
        } else {
            tools.push_back(make_tool("nexus_bus_send", "Send a nova-bus message with server-pinned --as identity.", R"({"type":"object","properties":{"to":{"oneOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"subject":{"type":"string"},"body":{"type":"string"},"re":{"type":"string"}},"required":["to","subject","body"],"additionalProperties":false})"));
        }
        tools.push_back(bus_status_tool(true, include_timers, include_board));
        tools.push_back(make_tool("nexus_cairn", "Run nova-cairn session cairn and memory index operations.", kBridgeSchema));
        tools.push_back(make_tool("nexus_config", "Watch nexus friend configuration changes via nova-config.", R"({"type":"object","properties":{"action":{"type":"string"},"args":{"type":"array","items":{"type":"string"}},"waitSeconds":{"type":"integer"}},"additionalProperties":false})"));
        tools.push_back(make_tool("nexus_registry", "nova-config: the fleet's registry of machines, services, friends, harnesses, providers, models and rented machines, and its history. Give nova-config's arguments in args, e.g. [\"machine\", \"list\", \"--json\"], [\"rented\", \"set\", \"box\", \"--return_by\", \"2026-12-01T00:00:00Z\"] or [\"history\", \"--max\", \"20\"]; [\"help\"] lists every verb. Every AI may read: help, schema, inventory, history, <kind> list, <kind> show (friend watch streams, so it is refused: list again instead). inventory alone answers a small summary (each group and its hosts); [\"inventory\", \"--group\", <group>] or [\"inventory\", \"--hosts\", \"a,b\"] answers with just those hosts' variables, [\"inventory\", \"--host\", <name>] is one host's, and [\"inventory\", \"--list\"] is the whole inventory (over 100 KB). A write (add, set, remove) needs the admin mark or the registry.<kind>.<op> capability, and is recorded under your name; --pg, --actor and --output are set by nexus. The output and exit status are nova-config's own.", R"J({"type":"object","required":["args"],"properties":{"args":{"type":"array","items":{"type":"string"},"minItems":1},"timeoutSeconds":{"type":"integer","minimum":1,"description":"How long nova-config may run before it is stopped (default 120; no upper limit)"}},"additionalProperties":false})J"));
        tools.push_back(make_tool("nexus_sprint", "Run nova-sprint v2 coordinator and worker verbs with server-pinned --as identity.", kBridgeSchema));
        tools.push_back(make_tool("nexus_fleet", "Run nova-fleet inventory, health, and play operations.", kBridgeSchema));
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
                send.input_schema.mutable_find("properties")->set("re", ref);
                send.input_schema.mutable_find("properties")->set("reply_to", std::move(ref));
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
      ledger_(config_.house_dir, config_.house_disk),
      tools_(build_broker_tool_registry(config_.directory.enable_host_nova_bridge, config_.timer_port != nullptr,
                                        config_.board_host != nullptr, config_.peer_bus_host != nullptr)) {
    if (!config_.house_dir.empty()) {
        home_ = std::make_unique<house::House>(config_.house_dir, config_.house_disk, config_.house_source);
        std::string why;
        if (!home_->load(wall_ms(config_), &why)) home_.reset();
    }
    if (config_.session_directory) {
        auto status = std::find_if(tools_.begin(), tools_.end(),
                                   [](const ToolSpec& t) { return t.name == "nexus_bus_status"; });
        if (status == tools_.end()) {
            tools_.push_back(bus_status_tool(false, false, false));
            status = tools_.end() - 1;
        }
        status->description += " Action name, with text, names the session you are in (the name its AI's session "
                               "menu shows; nexus keeps it lowercase): a session /merge made is named \"merged\" "
                               "until you name it. show sessions lists open tabs for all AIs: ID, name, address, "
                               "model and effort (optional name, then after for more).";
        auto& props = *status->input_schema.mutable_find("properties");
        auto& actions = props.mutable_find("action")->mutable_find("enum")->array_val;
        actions.push_back(JsonValue::make_string("name"));
        actions.push_back(JsonValue::make_string("show sessions"));
        auto field = JsonValue::make_object();
        field.set("type", JsonValue::make_string("string"));
        props.set("name", field);
        props.set("text", field);
        field.set("pattern", JsonValue::make_string("^[0-9]{1,20}$"));
        field.set("description", JsonValue::make_string("Last session ID seen with show sessions."));
        props.set("after", std::move(field));
    }
    if (!config_.directory.config_sidecar.empty()) {
        const auto tool = std::find_if(tools_.begin(), tools_.end(),
                                       [](const ToolSpec& t) { return t.name == "nexus_config"; });
        if (tool != tools_.end()) {
            *tool = make_tool("nexus_config", "Query the server's fleet records, history or inventory. Use machine, service, friend, harness, model, provider or rented followed by list, show, add, set or remove. Writes require an explicit config capability. Use friend watch for a bounded update, fleet targets for inventory approval digests, and fleet rented for rental costs and due dates.",
                              R"({"type":"object","required":["action"],"additionalProperties":false,"properties":{"action":{"type":"string"},"kind":{"type":"string"},"name":{"type":"string"},"reason":{"type":"string"},"since":{"type":"string"},"fields":{"type":"object","additionalProperties":{"type":"string"}},"after":{"type":"integer","minimum":0},"waitSeconds":{"type":"integer","minimum":0,"maximum":8},"dryRun":{"type":"boolean"},"limit":{"type":"integer","minimum":0}}})");
        }
    }
    if (!config_.ui_layer_host) {
        tools_.erase(std::remove_if(tools_.begin(), tools_.end(),
                                    [](const ToolSpec& t) { return t.name == "nexus_ui"; }), tools_.end());
    }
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

    std::string spoof_key;
    if (has_caller_spoof_key(tool_args, &spoof_key)) {
        BrokerInfraResult spoof{false, true,
                                "SEC REFUSED: caller identity fields cannot appear in tool arguments; caller is bound by session",
                                tool_name + ".spoof", "", "", caller.access_domain(), {}};
        if (tool_name == "nexus_asked" || tool_name == "nexus_rough_edge")
            spoof.text = "Unknown field \"" + spoof_key + "\".";
        return make_tool_response(id, tool_name, spoof, caller, start_ms);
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

    BrokerInfraResult result;
    if (tool_name == "nexus_health") {
        result = handle_health(caller);
    } else if (tool_name == "nexus_version") {
        result = handle_version(caller, tool_args);
    } else if (tool_name == "nexus_asked" || tool_name == "nexus_rough_edge") {
        std::string action;
        if (!tool_args.get_string("action", action) && tool_name == "nexus_rough_edge") action = "report";
        const auto decision = policy.evaluate(PolicyQuery{caller, tool_name, action, caller.ai_name,
                                                         action == "report" || action == "answer", tool_args});
        if (!decision.allowed) {
            result = BrokerInfraResult{false, true, decision.reason, decision.capability, "", action, decision.domain, {}};
        } else {
            const auto now = wall_ms(config_);
            std::lock_guard<std::mutex> guard(house_mu_);
            result = tool_name == "nexus_asked" ? call_asked(home_.get(), caller, tool_args, now)
                                                 : call_rough_edge(home_.get(), caller, tool_args, now);
        }
    } else if (tool_name == "nexus_own") {
        result = handle_own(caller, tool_args, ledger(), wall_ms(config_));
        if (result.ok && result.action == "list" && config_.peer_bus_host != nullptr &&
            !config_.directory.enable_host_nova_bridge && !caller.is_child) {
            const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, tool_name, "list", "", false, tool_args});
            if (!decision.allowed) {
                result = BrokerInfraResult{false, true, decision.reason, decision.capability, "", "list",
                                           decision.domain, {}};
            } else {
                const DutyAnswer native = config_.peer_bus_host->peer_ledger(caller);
                result.ok = native.ok;
                result.refused = !native.ok;
                // The peer summary supplies the current presence and bus sections.
                // Insert declarations once, before presence, replacing an empty bus's placeholder.
                constexpr std::string_view heading = "[nexus: your ledger]";
                constexpr std::string_view empty = "\nNothing is in flight.";
                const auto end = result.text.rfind("\nYour presence: ");
                auto position = native.text.rfind("\nYour presence: ");
                std::string combined = native.text;
                if (native.ok && end > heading.size() && end != std::string::npos &&
                    result.text.compare(heading.size(), empty.size(), empty) != 0) {
                    if (position == std::string::npos) position = combined.size();
                    if (position >= empty.size() && combined.compare(position - empty.size(), empty.size(), empty) == 0) {
                        position -= empty.size();
                        combined.erase(position, empty.size());
                    }
                    combined.insert(position, result.text, heading.size(), end - heading.size());
                }
                result.text = std::move(combined);
            }
        }
    } else if (tool_name == "nexus_secrets") {
        result = handle_secrets(caller, tool_args, policy, config_.directory, runner, config_.inherited_env,
                                config_.vault_prompt_host, config_.vault_store, &red);
    } else if (tool_name == "nexus_ssh") {
        result = handle_ssh(caller, tool_args, policy, config_.directory, runner, ledger(), config_.inherited_env);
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
    } else if (tool_name == "nexus_session_open") {
        result = handle_session_open(caller, tool_args, policy, config_.session_host);
    } else if (tool_name == "nexus_bus_status" && config_.session_directory && tool_args.find("after") &&
               (!tool_args.find("action") || tool_args.find("action")->string_val != "show sessions")) {
        result = BrokerInfraResult{false, true, "Only show sessions takes after.", "bus.session.list",
                                   caller.session_id, "after", caller.access_domain(), {}};
    } else if (tool_name == "nexus_bus_status" && config_.session_directory &&
               tool_args.find("action") && tool_args.find("action")->is_string() &&
               (tool_args.find("action")->string_val == "name" || tool_args.find("action")->string_val == "show sessions")) {
        const auto& action = tool_args.find("action")->string_val;
        const auto decision = policy.evaluate(PolicyQuery{caller, tool_name, action, caller.session_id,
                                                          action == "name", tool_args});
        const auto answer = decision.allowed ? config_.session_directory(caller, tool_args)
                                             : std::make_pair(false, decision.reason);
        result = BrokerInfraResult{answer.first, !answer.first, answer.second, decision.capability,
                                   caller.session_id, action, decision.domain, {}};
    } else if (tool_name == "nexus_bus_status" && config_.board_host != nullptr &&
               tool_args.find("action") != nullptr && tool_args.find("action")->is_string() &&
               is_board_action(tool_args.find("action")->string_val)) {
        const std::string& action = tool_args.find("action")->string_val;
        const bool writes = action == "board post" || action == "board save" || action == "board take";
        const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, tool_name, action, "", writes, tool_args});
        if (decision.allowed) {
            result = handle_board(caller, action, tool_args, config_.directory, config_.board_host);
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
        std::string action;
        tool_args.get_string("action", action);
        if (tool_name == "nexus_bus_status" &&
            (action == "notify" || action == "pending" || action == "status" || action == "who" ||
             tool_args.find("on") || tool_args.find("off"))) {
            result = handle_presence_status(caller, tool_args, policy, *config_.peer_bus_host, redactor());
        } else {
            result = handle_peer_bus(caller, tool_name, tool_args, policy, *config_.peer_bus_host);
        }
    } else if (config_.timer_port != nullptr && !config_.directory.enable_host_nova_bridge &&
               (tool_name == "nexus_bus_send" || tool_name == "nexus_bus_status")) {
        result = BrokerInfraResult{false, true,
                                   tool_name == "nexus_bus_send"
                                       ? "This nexus server answers only timed messages here: give at, in or every "
                                         "(with a key) to set one."
                                       : "Unknown bus action. For timers, use scheduled or cancel.",
                                   "bus.timer", "bus.timers", "", caller.access_domain(), {}};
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
