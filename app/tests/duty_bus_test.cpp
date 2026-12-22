// nexus application, layers A7+A9: nexus_duty end to end through the broker into the bus (v1 Hub::setDuty answers;
// BusEngine::set_duty presence, holding and return summary). Manual clock, memory store, no sockets.
#include "app/broker/bus_duty_host.h"
#include "app/broker/mcp_server.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

bool starts(const std::string& s, const std::string& prefix) { return s.rfind(prefix, 0) == 0; }
bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

class AcceptingSink final : public bus::WakeSink {
public:
    std::vector<bus::WakeDeliveryRequest> delivered;
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        return bus::WakeDeliveryOutcome{bus::WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                        "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

std::string call(broker::McpServer& srv, const broker::CallerContext& caller, int id, const std::string& args,
                 bool& is_err) {
    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_duty\",\"arguments\":" + args + "}}";
    broker::JsonValue doc;
    std::string why;
    is_err = true;
    if (!broker::parse_json(srv.handle_json(caller, rpc), doc, why)) return {};
    const broker::JsonValue* res = doc.find("result");
    if (res == nullptr) return {};
    (void)res->get_bool("isError", is_err);
    const broker::JsonValue* content = res->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return {};
    std::string text;
    (void)content->array_val[0].get_string("text", text);
    return text;
}

void test_duty_through_broker_into_bus() {
    bus::MemoryStoreBackend store;
    bus::ManualClock clock(1'796'000'000'000ull);
    bus::BuiltinSecretScanner scanner;
    AcceptingSink sink;
    bus::BusEngine engine(store, clock, scanner, sink);
    CHECK(engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
    CHECK(engine.add_ai("emma").ok);
    CHECK(engine.add_ai("rowan").ok);
    std::uint64_t e1 = 0, r1 = 0;
    CHECK(engine.open_session("emma", e1, {}, "local", true).ok);
    CHECK(engine.open_session("rowan", r1, {}, "local", true).ok);

    broker::BusDutyHost host(engine, clock);
    broker::BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.duty_host = &host;
    cfg.clock_ms = [&] { return clock.now_ms(); };
    broker::McpServer srv(std::move(cfg));
    broker::CallerContext rowan{"rowan", "glenn", "robotgamedevelopers", false, std::to_string(r1), false, {}, {}, ""};
    int id = 1;
    bool is_err = true;

    // Unset: on duty.
    std::string text = call(srv, rowan, id++, "{}", is_err);
    CHECK(!is_err && text == "Your presence: on duty.");

    // Off, with until and note: v1's answer, and the bus keeps it.
    text = call(srv, rowan, id++, R"({"state":"off","until":"+2h","note":"reading the design"})", is_err);
    CHECK(!is_err);
    CHECK(starts(text, "You are off duty until " + bus::utc_time(clock.now_ms() + 2 * 3'600'000ull) +
                           " (\"reading the design\")."));
    CHECK(has(text, "Other AIs' messages wait for you: nexus holds theirs and tells each sender so"));
    CHECK(has(text, "Come back with nexus_duty on (or available)."));
    CHECK(engine.presence("rowan").duty == bus::Duty::Off);
    CHECK(engine.presence("rowan").note == "reading the design");

    // Other AIs' mail is held, its sender told why, and nothing reaches rowan while off.
    const bus::SendReceipt held = engine.send(bus::SendRequest{e1, {}, "rowan", "review", "please check PR", {}, {}});
    CHECK(held.status.ok && held.stage == bus::MessageStage::Held);
    CHECK(has(held.status_line, "rowan is off duty") && has(held.status_line, "back on duty"));
    CHECK(engine.dispatch_session(r1).attempted_messages == 0);
    CHECK(sink.delivered.empty());

    // Asking reads the presence back; until or note without a state is refused (v1's drivers).
    text = call(srv, rowan, id++, "{}", is_err);
    CHECK(!is_err && starts(text, "Your presence: off duty until ") && has(text, "(\"reading the design\")"));
    text = call(srv, rowan, id++, R"({"note":"other"})", is_err);
    CHECK(is_err && text == "Give until and note with a state.");

    // A refused until keeps the presence as it was; until is checked before the note (v1's order).
    text = call(srv, rowan, id++, R"({"state":"on","until":"+200h"})", is_err);
    CHECK(is_err && text == "Give until as +<n>m or +<n>h from now, or a UTC time after now such as "
                            "2026-12-01T18:00:00Z.");
    text = call(srv, rowan, id++, R"({"state":"on","until":"+200h","note":"   "})", is_err);
    CHECK(is_err && starts(text, "Give until as "));
    text = call(srv, rowan, id++, R"({"state":"on","until":"+2h","note":"   "})", is_err);
    CHECK(is_err && text == "Give the note as one line of at most 200 bytes.");
    text = call(srv, rowan, id++, R"({"state":"on","note":"a\tb"})", is_err);
    CHECK(is_err && text == "Give the note as one line of at most 200 bytes.");
    text = call(srv, rowan, id++, std::string(R"({"state":"on","note":")") + std::string(201, 'n') + "\"}", is_err);
    CHECK(is_err && text == "Give the note as one line of at most 200 bytes.");
    CHECK(engine.presence("rowan").duty == bus::Duty::Off);

    text = call(srv, rowan, id++, R"({"state":"on","until":"+200h","note":""})", is_err);
    CHECK(is_err && starts(text, "Give until as "));
    text = call(srv, rowan, id++, R"({"state":"on","note":""})", is_err);
    CHECK(is_err && text == "Give the note as one line of at most 200 bytes.");
    CHECK(engine.presence("rowan").duty == bus::Duty::Off);
    CHECK(engine.dispatch_session(r1).attempted_messages == 0);

    // Back on: v1's return summary, the held message waiting in it; then it goes to rowan.
    clock.advance(60'000);
    const std::string since = bus::utc_time(engine.presence("rowan").since_ms);
    text = call(srv, rowan, id++, R"({"state":"on"})", is_err);
    CHECK(!is_err && text == "[nexus: since you were last here]\nWhat changed while you were away:\n- You are on duty. "
                             "You were off duty since " + since + ".\nWaiting for you, oldest first:\n- from emma, sent " +
                             bus::utc_time(1'796'000'000'000ull) + ", \"review\" [held by nexus]\nYour presence: on duty.");
    CHECK(engine.presence("rowan").duty == bus::Duty::On);
    CHECK(engine.dispatch_session(r1).status.ok);
    CHECK(starts(engine.delivery_status("emma", held.message_id), "DELIVERED"));

    // Coming back with nothing waiting: "Nothing is in flight.", whatever the session's history.
    text = call(srv, rowan, id++, R"({"state":"off"})", is_err);
    CHECK(!is_err && starts(text, "You are off duty. Other AIs' messages wait for you"));
    const bus::SendReceipt m2 = engine.send(bus::SendRequest{e1, {}, "rowan", "second", "msg 2", {}, {}});
    CHECK(m2.status.ok && m2.stage == bus::MessageStage::Held);
    clock.advance(5'000);
    text = call(srv, rowan, id++, R"({"state":"available"})", is_err);
    CHECK(!is_err && starts(text, "[nexus: since you were last here]\nWhat changed while you were away:\n- You are "
                                  "available. You were off duty since "));
    CHECK(has(text, "\n- from emma, sent ") && has(text, "\"second\" [held by nexus]\nYour presence: available."));
    CHECK(engine.dispatch_session(r1).status.ok);
    text = call(srv, rowan, id++, R"({"state":"off"})", is_err);
    clock.advance(5'000);
    text = call(srv, rowan, id++, R"({"state":"on"})", is_err);
    CHECK(!is_err && has(text, "\nNothing is in flight.\nYour presence: on duty.") && !has(text, "Waiting for you"));

    // Available, from on duty: v1's answer.
    text = call(srv, rowan, id++, R"({"state":"on"})", is_err);
    CHECK(!is_err && text == "You are on duty.");
    text = call(srv, rowan, id++, R"({"state":"available","note":"heads down"})", is_err);
    CHECK(!is_err && text == "You are available (\"heads down\"). Messages still come and wake you when idle, but "
                             "never into a turn you are in.");

    // An AI the bus does not know is refused, never a silent success.
    broker::CallerContext ghost = rowan;
    ghost.ai_name = "ghost";
    text = call(srv, ghost, id++, R"({"state":"off"})", is_err);
    CHECK(is_err && text == "Ask from a configured nexus AI's conversation.");
}

}  // namespace


struct RecordingProcessRunner final : public broker::ProcessRunner {
    std::vector<broker::CommandSpec> calls;
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        calls.push_back(spec);
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = "HELPER_RAN:" + spec.program;
        return out;
    }
};

std::string call_named(broker::McpServer& srv, const broker::CallerContext& caller, int id, const std::string& tool,
                       const std::string& args_json, bool& is_error) {
    const std::string req = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool + "\",\"arguments\":" +
                            args_json + "}}";
    const std::string raw = srv.handle_json(caller, req);
    broker::JsonValue doc;
    std::string why;
    CHECK(broker::parse_json(raw, doc, why));
    const broker::JsonValue* res = doc.find("result");
    CHECK(res != nullptr && res->is_object());
    is_error = false;
    (void)res->get_bool("isError", is_error);
    const broker::JsonValue* content = res->find("content");
    CHECK(content != nullptr && content->is_array() && !content->array_val.empty());
    std::string text;
    (void)content->array_val[0].get_string("text", text);
    return text;
}

void test_peer_bus_native_with_helper_bridge_enabled() {
    bus::MemoryStoreBackend store;
    bus::ManualClock clock(1'796'000'500'000ull);
    bus::BuiltinSecretScanner scanner;
    AcceptingSink sink;
    bus::BusEngine engine(store, clock, scanner, sink);
    CHECK(engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a5").ok);
    CHECK(engine.add_ai("emma").ok);
    CHECK(engine.add_ai("rowan").ok);
    std::uint64_t e1 = 0, r1 = 0;
    CHECK(engine.open_session("emma", e1, "main", "local", true).ok);
    CHECK(engine.open_session("rowan", r1, "main", "local", true).ok);

    RecordingProcessRunner runner;
    broker::BusDutyHost host(engine, clock);
    broker::BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.directory.nova_bin_dir = "/opt/nova-helpers/bin";
    cfg.directory.enable_host_nova_bridge = true;
    cfg.directory.enable_host_nova_bus_bridge = false;
    cfg.process_runner = &runner;
    cfg.duty_host = &host;
    cfg.peer_bus_host = &host;
    cfg.clock_ms = [&] { return clock.now_ms(); };
    broker::McpServer srv(std::move(cfg));

    // Seat-bound RPC caller (session_id="0") resolves emma's continuing session natively and never touches runner.
    broker::CallerContext emma_seat{"emma", "glenn", "robotgamedevelopers", true, "0", false, {}, {}, ""};
    bool is_err = true;
    int id = 100;
    std::string text = call_named(srv, emma_seat, id++, "nexus_bus_send",
                                  R"({"to":"rowan","subject":"native-check","body":"via BusDutyHost"})", is_err);
    CHECK(!is_err && starts(text, "nx-" + std::to_string(e1) + "-"));
    CHECK(runner.calls.empty());
    CHECK(engine.dispatch_session(r1).status.ok);
    CHECK(sink.delivered.size() == 1 && sink.delivered[0].session_id == r1 && sink.delivered[0].recipient_ai == "rowan");

    // Malformed non-"0" session_id is still refused.
    broker::CallerContext bad_sess = emma_seat;
    bad_sess.session_id = "s-emma-bad";
    text = call_named(srv, bad_sess, id++, "nexus_bus_send",
                      R"({"to":"rowan","subject":"bad","body":"refused"})", is_err);
    CHECK(is_err && text == "Ask from a configured nexus AI's conversation.");
    CHECK(runner.calls.empty());

    // Bridged non-bus helper tool on the same McpServer uses runner + nova_bin_dir.
    text = call_named(srv, emma_seat, id++, "nexus_cairn", R"({"action":"index"})", is_err);
    CHECK(!is_err && has(text, "HELPER_RAN:/opt/nova-helpers/bin/nova-cairn"));
    CHECK(runner.calls.size() == 1 && runner.calls[0].program == "/opt/nova-helpers/bin/nova-cairn");
}

int main() {
    test_duty_through_broker_into_bus();
    test_peer_bus_native_with_helper_bridge_enabled();
    std::printf("duty_bus_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
