// The timed-message MCP surface (app/broker/timer_tools.h) over the server's own bus (app/broker/bus_timer_port.h):
// nexus_bus_send at/in/every/key and nexus_bus_status scheduled/cancel, end to end through McpServer::handle_json into
// a real BusEngine whose wakes arrive as turns of a mock driver. ManualClock; no real time, sockets or network.
#include "app/broker/bus_timer_port.h"
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"

#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace nexus::app;
using broker::JsonValue;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(expr)) {                                                           \
            ++g_failed;                                                          \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);         \
        }                                                                        \
    } while (0)

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

class MockDriver final : public bus::WakeSink {
public:
    bool turn_open = false;
    std::vector<bus::WakeDeliveryRequest> turns;
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        if (turn_open) return {bus::WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "driver turn already open"};
        turn_open = true;
        turns.push_back(req);
        return {bus::WakeDeliveryOutcome::Kind::AcceptedInTurn, "turn-" + std::to_string(turns.size()), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

struct Rig {
    bus::MemoryStoreBackend store;
    bus::ManualClock clock{1'796'000'000'000ull};
    bus::BuiltinSecretScanner scanner;
    MockDriver driver;
    bus::BusEngine engine{store, clock, scanner, driver};
    std::uint64_t ada_sid = 0, bo_sid = 0;
    int next_id = 1;

    Rig() {
        CHECK(engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
        CHECK(engine.add_ai("ada").ok);
        CHECK(engine.add_ai("bo").ok);
        CHECK(engine.open_session("ada", ada_sid, "main", "local", true).ok);
        CHECK(engine.open_session("bo", bo_sid, "main", "local", true).ok);
    }
    broker::CallerContext caller(const std::string& ai, std::uint64_t sid) const {
        broker::CallerContext c;
        c.ai_name = ai;
        c.owner = "owner";
        c.workspace_org = "robotgamedevelopers";
        c.session_id = std::to_string(sid);
        return c;
    }
    void pump() {
        engine.on_driver_state(ada_sid, bus::DriverSessionState{true, driver.turn_open, 0, clock.now_ms(), false, false});
        engine.on_driver_state(bo_sid, bus::DriverSessionState{true, true, 0, clock.now_ms(), false, false});
        (void)engine.tick();
        (void)engine.dispatch_all();
    }
    void minutes(int n) {
        for (int i = 0; i < n; ++i) {
            clock.advance(60'000);
            pump();
        }
    }
    // One tools/call; answers {isError, text}.
    std::pair<bool, std::string> call(broker::McpServer& srv, const broker::CallerContext& who, const std::string& tool,
                                      const std::string& args_json) {
        const std::string req = R"({"jsonrpc":"2.0","id":)" + std::to_string(next_id++) +
                                R"(,"method":"tools/call","params":{"name":")" + tool + R"(","arguments":)" + args_json + "}}";
        const std::string resp = srv.handle_json(who, req);
        JsonValue v;
        std::string why;
        if (!broker::parse_json(resp, v, why)) return {true, "unparsable: " + resp};
        const JsonValue* result = v.find("result");
        if (result == nullptr) return {true, "error: " + resp};
        bool is_error = true;
        result->get_bool("isError", is_error);
        const JsonValue* content = result->find("content");
        std::string text;
        if (content != nullptr && content->is_array() && !content->array_val.empty()) {
            content->array_val[0].get_string("text", text);
        }
        return {is_error, text};
    }
};

const JsonValue* tool_schema(const std::vector<broker::ToolSpec>& tools, const std::string& name) {
    for (const auto& t : tools) {
        if (t.name == name) return &t.input_schema;
    }
    return nullptr;
}

void advertises_the_timed_arguments() {
    Rig rig;
    broker::BusTimerPort port(rig.engine);
    broker::BrokerConfig cfg;
    cfg.directory.enable_host_nova_bridge = false;
    cfg.timer_port = &port;
    broker::McpServer srv(cfg);
    const JsonValue* send = tool_schema(srv.tools(), "nexus_bus_send");
    const JsonValue* status = tool_schema(srv.tools(), "nexus_bus_status");
    CHECK(send != nullptr && status != nullptr);
    if (send != nullptr) {
        const JsonValue* props = send->find("properties");
        CHECK(props != nullptr && props->find("at") && props->find("in") && props->find("every") && props->find("key"));
    }
    if (status != nullptr) {
        const std::string dumped = broker::dump_json(*status);
        CHECK(has(dumped, "\"scheduled\"") && has(dumped, "\"cancel\""));
    }
    // Without a bus there are no timed tools to advertise.
    broker::BrokerConfig bare;
    bare.directory.enable_host_nova_bridge = false;
    broker::McpServer none(bare);
    CHECK(tool_schema(none.tools(), "nexus_bus_send") == nullptr);
    // With the host bridge too, the bridged tools carry the timed arguments.
    broker::BrokerConfig both;
    both.timer_port = &port;
    broker::McpServer bridged(both);
    const JsonValue* bsend = tool_schema(bridged.tools(), "nexus_bus_send");
    CHECK(bsend != nullptr && bsend->find("properties") != nullptr && bsend->find("properties")->find("every"));
}

void advertises_ids_for_the_configured_status_actions() {
    for (const bool bridge : {false, true}) {
        for (const bool board : {false, true}) {
            const auto tools = broker::build_broker_tool_registry(bridge, true, board);
            const JsonValue* status = tool_schema(tools, "nexus_bus_status");
            const JsonValue* props = status != nullptr ? status->find("properties") : nullptr;
            const JsonValue* id = props != nullptr ? props->find("id") : nullptr;
            std::string value;
            CHECK(id != nullptr && id->get_string("type", value) && value == "string");
            if (id == nullptr) continue;
            if (bridge || board) {
                CHECK(id->find("pattern") == nullptr);
            } else {
                CHECK(id->get_string("pattern", value) &&
                      value == R"(^(?:nx-[1-9][0-9]*-[a-f0-9]{32}|n[wb]-(?:[0-9a-f]{16}-)?[1-9][0-9]{0,18})$)");
            }
        }
    }
}

void timers_through_mcp_arrive_as_turns() {
    Rig rig;
    broker::BusTimerPort port(rig.engine);
    broker::BrokerConfig cfg;
    cfg.directory.enable_host_nova_bridge = false;
    cfg.timer_port = &port;
    broker::McpServer srv(cfg);
    const auto ada = rig.caller("ada", rig.ada_sid);
    const auto bo = rig.caller("bo", rig.bo_sid);

    auto [err, text] = rig.call(srv, ada, "nexus_bus_send",
                                R"({"to":"ada","subject":"Standup","body":"Read the CI.","every":"10m","key":"standup"})");
    CHECK(!err);
    CHECK(has(text, "Scheduled timer nw-") && has(text, ", then every 10m, to yourself (key standup)."));
    const std::string timer_id = text.substr(16, text.find(' ', 16) - 16);

    std::tie(err, text) = rig.call(srv, bo, "nexus_bus_send", R"({"to":"ada","subject":"Lunch","body":"Eat.","in":"30m"})");
    CHECK(!err && has(text, ", to ada. It arrives as a turn then (never inside one)."));
    const std::string wake_id = text.substr(10, text.find(' ', 10) - 10);

    std::tie(err, text) = rig.call(srv, ada, "nexus_bus_status", R"({"action":"scheduled"})");
    CHECK(!err && has(text, "Pending 2\n" + timer_id) && has(text, "to yourself  every 10m  key standup  Standup") &&
          has(text, wake_id + "  ") && has(text, "from bo  Lunch"));

    rig.minutes(10);
    CHECK(rig.driver.turns.size() == 1 && has(rig.driver.turns[0].prompt, "Timer from ada"));
    rig.minutes(25);  // the turn stays open over two more times and bo's wake
    rig.driver.turn_open = false;
    rig.pump();
    CHECK(rig.driver.turns.size() == 2);
    rig.driver.turn_open = false;
    rig.pump();
    CHECK(rig.driver.turns.size() == 3);
    if (rig.driver.turns.size() == 3) {
        // One timer delivery for the missed times; bo's note in the turn after it.
        std::size_t timers = 0;
        for (auto at = rig.driver.turns[1].prompt.find("Timer from ada"); at != std::string::npos;
             at = rig.driver.turns[1].prompt.find("Timer from ada", at + 1)) ++timers;
        CHECK(timers == 1);
        CHECK(!has(rig.driver.turns[1].prompt, "Note from bo"));
        CHECK(has(rig.driver.turns[2].prompt, "Note from bo"));
    }

    // Cancel by id stops the timer for good; a second cancel says it is not pending.
    std::tie(err, text) = rig.call(srv, ada, "nexus_bus_status", R"({"action":"cancel","id":")" + timer_id + R"("})");
    CHECK(!err && text == "Cancelled " + timer_id + ".");
    std::tie(err, text) = rig.call(srv, ada, "nexus_bus_status", R"({"action":"cancel","id":")" + timer_id + R"("})");
    CHECK(err && has(text, "No pending timed message " + timer_id + " of yours"));
    rig.driver.turn_open = false;
    rig.minutes(30);
    CHECK(rig.driver.turns.size() == 3);
    std::tie(err, text) = rig.call(srv, ada, "nexus_bus_status", R"({"action":"scheduled"})");
    CHECK(!err && text == "No timed messages pending.");
}

void refusals_in_words() {
    Rig rig;
    broker::BusTimerPort port(rig.engine);
    broker::BrokerConfig cfg;
    cfg.directory.enable_host_nova_bridge = false;
    cfg.timer_port = &port;
    broker::McpServer srv(cfg);
    const auto ada = rig.caller("ada", rig.ada_sid);
    auto r = rig.call(srv, ada, "nexus_bus_send", R"({"to":"ada","subject":"s","body":"b","every":"10m"})");
    CHECK(r.first && has(r.second, "key"));
    r = rig.call(srv, ada, "nexus_bus_send", R"({"to":"ada","subject":"s","body":"b","in":"10m","re":"x"})");
    CHECK(r.first && r.second == "A timed message is not a reply; send it without reply_to.");
    r = rig.call(srv, ada, "nexus_bus_send", R"({"to":["ada","bo"],"subject":"s","body":"b","in":"10m"})");
    CHECK(r.first && has(r.second, "to one AI of this nexus"));
    r = rig.call(srv, ada, "nexus_bus_send", R"({"to":"ada","subject":"s","body":"b","in":"10m","author":"bo"})");
    CHECK(r.first && has(r.second, "cannot be given"));
    r = rig.call(srv, ada, "nexus_bus_send", R"({"to":"ada","subject":"s","body":"b"})");
    CHECK(r.first && has(r.second, "only timed messages"));
    r = rig.call(srv, ada, "nexus_bus_status", R"({"action":"cancel"})");
    CHECK(r.first && has(r.second, "cancel takes the id"));
    // bo cannot cancel ada's own wake.
    r = rig.call(srv, ada, "nexus_bus_send", R"({"to":"ada","subject":"s","body":"b","in":"10m"})");
    CHECK(!r.first);
    const std::string id = r.second.substr(10, r.second.find(' ', 10) - 10);
    r = rig.call(srv, rig.caller("bo", rig.bo_sid), "nexus_bus_status", R"({"action":"cancel","id":")" + id + R"("})");
    CHECK(r.first && has(r.second, "No pending timed message"));
    // With no bus attached (bridge on, no port) a timed call is refused in words, never handed to a CLI.
    broker::BrokerConfig no_port;
    broker::McpServer bridged(no_port);
    r = rig.call(bridged, ada, "nexus_bus_send", R"({"to":"ada","subject":"s","body":"b","in":"10m"})");
    CHECK(r.first && has(r.second, "keeps no timed messages"));
}

}  // namespace

int main() {
    advertises_the_timed_arguments();
    advertises_ids_for_the_configured_status_actions();
    timers_through_mcp_arrive_as_turns();
    refusals_in_words();
    std::printf("app_broker_timer_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
