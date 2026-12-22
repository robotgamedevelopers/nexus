// v1 nexus_bus_send and nexus_bus_status on the native bus. Manual clock, memory store, no sockets.
#include "app/broker/bus_duty_host.h"
#include "app/broker/bus_mcp.h"
#include "app/broker/mcp_server.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr) do { ++g_checks; if (!(expr)) { ++g_failed; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #expr); } } while (0)

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

class AcceptingSink final : public bus::WakeSink {
public:
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        return bus::WakeDeliveryOutcome{bus::WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                        "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

struct World {
    bus::MemoryStoreBackend store;
    bus::ManualClock clock{1'796'000'000'000ull};
    bus::BuiltinSecretScanner scanner;
    AcceptingSink sink;
    bus::BusEngine engine{store, clock, scanner, sink};
    std::uint64_t emma_sid = 0;
    std::uint64_t rowan_sid = 0;
    World() {
        CHECK(engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
        CHECK(engine.add_ai("emma").ok);
        CHECK(engine.add_ai("rowan").ok);
        CHECK(engine.open_session("emma", emma_sid, {}, "local", true).ok);
        CHECK(engine.open_session("rowan", rowan_sid, {}, "local", true).ok);
    }
    broker::CallerContext caller(const std::string& ai, std::uint64_t sid, bool admin) const {
        return broker::CallerContext{ai, "glenn", "robotgamedevelopers", admin, std::to_string(sid), false, {}, {}, ""};
    }
    std::size_t messages() {
        bus::BusState st;
        CHECK(engine.snapshot_checked(st).ok);
        return st.messages.size();
    }
    std::string last_body() {
        bus::BusState st;
        CHECK(engine.snapshot_checked(st).ok);
        return st.messages.empty() ? std::string{} : st.messages.back().body;
    }
};

std::string J(const std::string& s) {
    std::string out(1, static_cast<char>(34));
    out += s;
    out.push_back(static_cast<char>(34));
    return out;
}

std::string obj1(const char* k1, const std::string& v1) {
    return std::string("{") + J(k1) + ":" + J(v1) + "}";
}

std::string obj2(const char* k1, const std::string& v1, const char* k2, const std::string& v2) {
    std::string out = obj1(k1, v1);
    out.insert(out.size() - 1, std::string(",") + J(k2) + ":" + J(v2));
    return out;
}

std::string obj3(const char* k1, const std::string& v1, const char* k2, const std::string& v2, const char* k3,
                 const std::string& v3) {
    std::string out = obj2(k1, v1, k2, v2);
    out.insert(out.size() - 1, std::string(",") + J(k3) + ":" + J(v3));
    return out;
}

std::string obj4(const char* k1, const std::string& v1, const char* k2, const std::string& v2, const char* k3,
                 const std::string& v3, const char* k4, const std::string& v4) {
    std::string out = obj3(k1, v1, k2, v2, k3, v3);
    out.insert(out.size() - 1, std::string(",") + J(k4) + ":" + J(v4));
    return out;
}

std::pair<bool, std::string> call(broker::McpServer& srv, const broker::CallerContext& caller, const std::string& tool,
                                   const std::string& args) {
    static int rpc_id = 1;
    const char q = 34;
    std::string rpc;
    rpc += '{';
    rpc += q;
    rpc += "jsonrpc";
    rpc += q;
    rpc += ':';
    rpc += q;
    rpc += "2.0";
    rpc += q;
    rpc += ',';
    rpc += q;
    rpc += "id";
    rpc += q;
    rpc += ':';
    rpc += std::to_string(rpc_id++);
    rpc += ',';
    rpc += q;
    rpc += "method";
    rpc += q;
    rpc += ':';
    rpc += q;
    rpc += "tools/call";
    rpc += q;
    rpc += ',';
    rpc += q;
    rpc += "params";
    rpc += q;
    rpc += ":{";
    rpc += q;
    rpc += "name";
    rpc += q;
    rpc += ':';
    rpc += q;
    rpc += tool;
    rpc += q;
    rpc += ',';
    rpc += q;
    rpc += "arguments";
    rpc += q;
    rpc += ':';
    rpc += args;
    rpc += "}}";
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(srv.handle_json(caller, rpc), doc, why)) return {true, why};
    const broker::JsonValue* res = doc.find("result");
    if (res == nullptr) return {true, why.empty() ? std::string("no result") : why};
    bool is_err = false;
    (void)res->get_bool("isError", is_err);
    const broker::JsonValue* content = res->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return {is_err, {}};
    std::string text;
    (void)content->array_val[0].get_string("text", text);
    return {is_err, text};
}

const broker::JsonValue* tool_schema(const std::vector<broker::ToolSpec>& tools, const std::string& name) {
    for (const auto& tool : tools) {
        if (tool.name == name) return &tool.input_schema;
    }
    return nullptr;
}

bool enum_has(const broker::JsonValue* node, const char* name) {
    if (node == nullptr) return false;
    const broker::JsonValue* values = node->find("enum");
    if (values == nullptr || !values->is_array()) return false;
    for (const auto& value : values->array_val) {
        if (value.is_string() && value.string_val == name) return true;
    }
    return false;
}

bool action_has(const broker::JsonValue* schema, const char* name) {
    if (schema == nullptr) return false;
    const broker::JsonValue* props = schema->find("properties");
    if (props == nullptr) return false;
    return enum_has(props->find("action"), name);
}

bool send_schema_is_v1(const broker::JsonValue* schema) {
    if (schema == nullptr || schema->find("oneOf") != nullptr) return false;
    const broker::JsonValue* props = schema->find("properties");
    if (props == nullptr || props->find("re") != nullptr || props->find("reply_to") == nullptr) return false;
    const broker::JsonValue* to = props->find("to");
    if (to == nullptr || to->find("oneOf") != nullptr) return false;
    const broker::JsonValue* typ = to->find("type");
    return typ != nullptr && typ->is_string() && typ->string_val == "string";
}

void check_native_schema(const broker::McpServer& srv) {
    const broker::JsonValue* send = tool_schema(srv.tools(), "nexus_bus_send");
    const broker::JsonValue* status = tool_schema(srv.tools(), "nexus_bus_status");
    CHECK(send_schema_is_v1(send));
    CHECK(action_has(status, "restart"));
    CHECK(action_has(status, "show sessions"));
    CHECK(action_has(status, "show codex-wake"));
    CHECK(action_has(status, "delivery"));
    CHECK(action_has(status, "name"));
    CHECK(action_has(status, "show agents"));
    CHECK(action_has(status, "show codex-agents"));
    CHECK(!action_has(status, "show"));
    const broker::JsonValue* props = status != nullptr ? status->find("properties") : nullptr;
    CHECK(props != nullptr && props->find("on") != nullptr && props->find("off") != nullptr &&
          props->find("after") != nullptr);
    CHECK(enum_has(props != nullptr ? props->find("taking") : nullptr, "open"));
    CHECK(enum_has(props != nullptr ? props->find("taking") : nullptr, "busy"));
    CHECK(enum_has(props != nullptr ? props->find("taking") : nullptr, "clear"));
}

void test_bridge_only_schema_and_missing_bus() {
    broker::BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.directory.enable_host_nova_bridge = true;
    broker::McpServer srv(cfg);
    const broker::JsonValue* status = tool_schema(srv.tools(), "nexus_bus_status");
    CHECK(action_has(status, "show"));
    CHECK(!action_has(status, "restart"));
    CHECK(!action_has(status, "show sessions"));
    broker::CallerContext emma{"emma", "glenn", "robotgamedevelopers", false, "1", false, {}, {}, ""};
    const std::string miss = std::string("nx-9-") + std::string(32, 'f');
    auto delivery = call(srv, emma, "nexus_bus_status", obj2("action", "delivery", "id", miss));
    CHECK(delivery.first && delivery.second == broker::kNativeBusMissing);
    auto presence = call(srv, emma, "nexus_bus_status", obj2("action", "status", "text", "reading"));
    CHECK(presence.first && presence.second == broker::kPresenceMissing);
}

void test_native_bus_tools() {
    World world;
    broker::BusDutyHost host(world.engine, world.clock);
    broker::BrokerConfig bare;
    bare.directory.owner = "glenn";
    bare.directory.enable_host_nova_bridge = true;
    bare.peer_bus_host = &host;
    broker::McpServer missing(bare);
    broker::BusSessionTools sessions(world.engine, {}, {}, {});
    broker::BrokerConfig cfg = bare;
    cfg.session_tools = &sessions;
    broker::McpServer srv(cfg);
    check_native_schema(srv);

    const auto emma = world.caller("emma", world.emma_sid, true);
    const auto rowan = world.caller("rowan", world.rowan_sid, false);
    const auto person = world.caller("emma", world.emma_sid, false);
    const std::string nl(1, static_cast<char>(10));
    const std::string tab(1, static_cast<char>(9));
    const std::string quote(1, static_cast<char>(34));

    auto named = call(missing, emma, "nexus_bus_status", obj2("action", "name", "text", "Design Review"));
    CHECK(named.first && named.second == broker::kSessionNameMissing);
    auto listed = call(missing, emma, "nexus_bus_status", obj1("action", "show sessions"));
    CHECK(listed.first && listed.second == broker::kSessionListMissing);
    auto started = call(missing, emma, "nexus_bus_status", obj2("action", "start", "name", "rowan"));
    CHECK(started.first && started.second == broker::kSessionStartMissing);
    auto restarted = call(missing, emma, "nexus_bus_status", obj2("action", "restart", "name", "rowan"));
    CHECK(restarted.first && restarted.second == broker::kSessionRestartMissing);

    const std::size_t before = world.messages();
    const std::string array_to = std::string("{") + J("to") + ":[" + J("emma") + "," + J("rowan") + "]," + J("subject") +
                                 ":" + J("no") + "," + J("body") + ":" + J("no") + "}";
    auto refused = call(srv, emma, "nexus_bus_send", array_to);
    CHECK(refused.first && refused.second == broker::kArrayToRefusal);
    CHECK(world.messages() == before);
    std::string spoof = obj3("to", "rowan", "subject", "spoof", "body", "no");
    spoof.insert(spoof.size() - 1, std::string(",") + J("ai") + ":" + J("rowan"));
    auto ident = call(srv, emma, "nexus_bus_send", spoof);
    CHECK(ident.first && ident.second == broker::kIdentityRefusal);
    CHECK(world.messages() == before);

    auto sent = call(srv, emma, "nexus_bus_send", obj3("to", "rowan", "subject", "spot", "body", "hello"));
    CHECK(!sent.first);
    const std::string queued = std::string("QUEUED at ") + bus::utc_time(world.clock.now_ms()) +
                               ": given to rowan's driver, for its next turn.";
    const auto cut = sent.second.find(static_cast<char>(10));
    CHECK(cut != std::string::npos);
    const std::string sent_id = cut == std::string::npos ? std::string() : sent.second.substr(0, cut);
    CHECK(sent.second == sent_id + nl + queued);
    CHECK(sent_id.compare(0, 3, "nx-") == 0);

    auto reply = call(srv, rowan, "nexus_bus_send",
                      obj4("to", "emma", "subject", "back", "body", "got it", "reply_to", sent_id));
    CHECK(!reply.first && has(reply.second, "QUEUED at "));
    auto alias = call(srv, rowan, "nexus_bus_send",
                      obj4("to", "emma", "subject", "alias", "body", "via re", "re", sent_id));
    CHECK(!alias.first && has(alias.second, "QUEUED at "));
    const std::string other = std::string("nx-9-") + std::string(32, 'a');
    std::string both_args = obj4("to", "emma", "subject", "both", "body", "x", "reply_to", sent_id);
    both_args.insert(both_args.size() - 1, std::string(",") + J("re") + ":" + J(other));
    auto both = call(srv, rowan, "nexus_bus_send", both_args);
    CHECK(both.first && both.second == "Give reply_to once.");

    auto nova = call(srv, emma, "nexus_bus_send",
                     obj4("to", "rowan", "subject", "nova", "body", "hello", "reply_to", "1796-0"));
    CHECK(!nova.first);
    CHECK(world.last_body() == "In reply to message bus id 1796-0" + nl + nl + "hello");

    auto stage = call(srv, emma, "nexus_bus_status", obj2("action", "delivery", "id", sent_id));
    CHECK(!stage.first && stage.second == queued);
    const std::string absent = std::string("nx-9-") + std::string(32, 'f');
    auto miss = call(srv, emma, "nexus_bus_status", obj2("action", "delivery", "id", absent));
    CHECK(!miss.first && miss.second == "No message with that id was sent from this conversation's AI.");

    auto pending = call(srv, rowan, "nexus_bus_status", obj1("action", "pending"));
    CHECK(!pending.first && has(pending.second, "Nexus message from emma  spot"));

    auto said = call(srv, emma, "nexus_bus_status", obj2("action", "status", "text", "reading the card"));
    CHECK(!said.first && has(said.second, "reading the card"));
    auto who = call(srv, emma, "nexus_bus_status", obj2("action", "who", "name", "emma"));
    CHECK(!who.first && has(who.second, std::string("emma") + tab + "says" + tab + "reading the card" + tab));

    auto notes = call(srv, emma, "nexus_bus_status", obj2("action", "notify", "off", "working"));
    CHECK(!notes.first && has(notes.second, "Off: working"));
    auto bad = call(srv, emma, "nexus_bus_status", obj2("action", "notify", "off", "nope"));
    CHECK(bad.first && has(bad.second, std::string("No kind named ") + quote + "nope" + quote) &&
          has(bad.second, "working"));

    auto agents = call(srv, emma, "nexus_bus_status", obj1("action", "show agents"));
    CHECK(!agents.first && has(agents.second, "Set reply_to"));
    auto wake = call(srv, rowan, "nexus_bus_status", obj1("action", "show codex-wake"));
    CHECK(wake.first && has(wake.second, "has not reported"));
    bus::DriverSessionState turned;
    turned.turn_open = true;
    world.engine.on_driver_state(world.rowan_sid, turned);
    wake = call(srv, rowan, "nexus_bus_status", obj1("action", "show codex-wake"));
    CHECK(!wake.first && has(wake.second, "Active turn"));

    auto cleared = call(srv, emma, "nexus_bus_status", obj2("action", "name", "text", "clear"));
    CHECK(cleared.first && cleared.second == "Give the name as some words.");
    auto menu = call(srv, emma, "nexus_bus_status", obj2("action", "name", "text", "Design Review"));
    const std::string menu_line = std::string("This session is named ") + quote + "design review" + quote +
                                  ": its AI's session menu shows it.";
    CHECK(!menu.first && menu.second == menu_line);
    auto shown = call(srv, emma, "nexus_bus_status", obj1("action", "show sessions"));
    const std::string header = std::string("ID") + tab + "AI" + tab + "Tab name" + tab + "Address" + tab + "Model" +
                               tab + "Effort";
    CHECK(!shown.first && has(shown.second, header));
    CHECK(has(shown.second, tab + "design review" + tab));
    CHECK(has(shown.second, tab + "not recorded" + tab + "not recorded"));

    auto start_row = call(srv, emma, "nexus_bus_status", obj2("action", "start", "name", "rowan"));
    CHECK(start_row.first && start_row.second == broker::kSessionStartMissing);
    auto restart_row = call(srv, emma, "nexus_bus_status", obj2("action", "restart", "name", "rowan"));
    CHECK(restart_row.first && restart_row.second == broker::kSessionRestartMissing);
    auto self = call(srv, emma, "nexus_bus_status", obj2("action", "restart", "name", "emma"));
    CHECK(self.first && has(self.second, "You cannot restart yourself"));
    auto user = call(srv, person, "nexus_bus_status", obj2("action", "start", "name", "rowan"));
    CHECK(user.first && has(user.second, "Only an AI with fleet admin"));
}

}  // namespace

int main() {
    test_bridge_only_schema_and_missing_bus();
    test_native_bus_tools();
    std::printf("broker_bus_tools_test: %d checks, %d failed%c", g_checks, g_failed, static_cast<char>(10));
    return g_failed == 0 ? 0 : 1;
}
