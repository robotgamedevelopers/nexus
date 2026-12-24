// Swap 2.15, offline rehearsal. Codex and Muse currently expose turn completion only.
// The scripted peer substitutes for a vendor CLI. No wall or live-provider claim.
#include "app/broker/mcp_server.h"
#include "app/drivers/adapters.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

namespace {
namespace broker = nexus::app::broker;
using namespace nexus::app::drivers;

constexpr std::uint64_t turn = 37;

void check(bool ok, const char* step) {
    if (!ok) {
        std::cerr << "offline provider turn failed at " << step << '\n';
        std::exit(1);
    }
}

JsonValue decode(const std::string& line) {
    JsonValue doc;
    check(parse_json(line, doc).is_ok(), "frame");
    return doc;
}

const JsonValue& field(const JsonValue& doc, const char* key) {
    const auto* value = doc.get(key);
    check(value != nullptr, key);
    return *value;
}

const JsonValue& only(const JsonValue& list) {
    const auto* array = list.as_array();
    check(array && array->size() == 1, "one content block");
    return array->front();
}

// The broker is the common observation point. A tool label in the transcript
// alone does not say whether a call succeeded, or whose session made it.
bool tool_ok(const broker::CallerContext& seat, const std::vector<broker::AuditRecord>& audit,
              const JsonValue& reply) {
    if (audit.size() != 1 || audit.front().caller_ai != seat.ai_name ||
        audit.front().session_id != seat.session_id || audit.front().tool != "nexus_version" ||
        audit.front().outcome != "ok") return false;
    if (reply.get_str("jsonrpc") != "2.0" || reply.get_u64("id") != 9 || reply.get("error")) return false;
    const auto* result = reply.get("result");
    if (!result || result->get_bool("isError") != false) return false;
    const auto& content = only(field(*result, "content"));
    if (content.get_str("type") != "text" ||
        content.get_str("text") != "server: " + seat.versions.app_version + " (build none)\nclient: none connected")
        return false;
    return true;
}

bool turn_ok(const std::vector<proto::DriverMessage>& terminal) {
    const auto* done = terminal.size() == 1 ? std::get_if<proto::Done>(&terminal.front()) : nullptr;
    return done && done->turn == turn && done->outcome == proto::Outcome::Ok;
}

JsonValue version_call(const std::string& name, const std::string& tool_name) {
    broker::CallerContext seat;
    seat.owner = "fixture";
    seat.ai_name = "probe-" + name;
    seat.session_id = seat.ai_name + "-session";
    seat.versions.app_version = "2.0.0-" + name;
    broker::BrokerConfig config;
    config.directory.owner = seat.owner;
    config.directory.enable_host_nova_bridge = false;
    config.clock_ms = [] { return 100u; };
    broker::McpServer server(config);
    const auto reply = decode(server.handle_json(seat,
        R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":)" +
        JsonValue(tool_name).dump() + R"(,"arguments":{}}})"));
    auto audit = server.default_audit().snapshot();
    check(tool_ok(seat, audit, reply), "one successful version call");
    check(!tool_ok(seat, {}, reply), "missing call");
    check(!tool_ok(seat, {audit.front(), audit.front()}, reply), "duplicate call");
    auto failed = reply;
    (*failed.as_object_mut())["result"] = JsonValue::Object{{"isError", true}};
    check(!tool_ok(seat, audit, failed), "tool error");
    audit.front().session_id = "other-session";
    check(!tool_ok(seat, audit, reply), "wrong session");
    return field(reply, "result");
}

void rehearse(Harness h) {
    const bool turn_only = h == Harness::Codex || h == Harness::Muse;
    const auto prompt = turn_only ? "Complete this turn." : "Call nexus_version once with no arguments.";
    HarnessAdapter adapter(h);
    adapter.begin_turn_context(7, prompt, false, false, 100);
    const auto start = decode(adapter.encode_turn_start(7, turn, "room", prompt));
    const bool acp = h == Harness::Grok || h == Harness::Antigravity;
    if (h == Harness::Claude) {
        check(start.get_str("type") == "user" && field(start, "message").get_str("content") == prompt,
              "Claude prompt");
    } else {
        const auto& params = field(start, "params");
        check(start.get_u64("id") == 7 && start.get_str("method") == (acp ? "session/prompt" : "turn/start") &&
              params.get_str(h == Harness::Codex ? "threadId" : "sessionId") == "room" &&
              only(field(params, acp ? "prompt" : "input")).get_str("text") == prompt, "RPC prompt");
    }

    std::vector<proto::DriverMessage> events;
    auto feed = [&](const std::string& frame) {
        check(adapter.feed_vendor_line(frame, turn, events, 101).is_ok(), "adapter");
    };
    if (h == Harness::Claude) {
        feed(R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"c","name":"nexus_version","input":{}}]}})");
    } else if (acp) {
        feed(R"({"method":"session/update","params":{"sessionId":"room","update":{"sessionUpdate":"tool_call","toolCallId":"c","kind":"mcp","title":"nexus_version"}}})");
    } else {
        feed(h == Harness::Codex
            ? R"({"method":"turn/started","params":{"threadId":"room","turn":{"id":"t"}}})"
            : R"({"method":"turn/started","params":{"sessionId":"room","turnId":"t"}})");
        check(events.empty(), "turn start");
    }
    if (turn_only) {
        // Neither adapter emits a Tool for a version call. Do not manufacture a
        // broker request from a turn start or count these as tool coverage.
        feed(h == Harness::Codex
            ? R"({"method":"turn/completed","params":{"threadId":"room","turn":{"id":"t","status":"completed"}}})"
            : R"({"method":"turn/completed","params":{"sessionId":"room","turnId":"t","terminal":"completed"}})");
    } else {
        const auto* tool = events.size() == 1 ? std::get_if<proto::Tool>(&events.front()) : nullptr;
        check(tool && tool->turn == turn && tool->name == "nexus_version", "one tool announcement");
        if (acp) check(adapter.has_active_mcp_call(), "pending ACP call");
        const auto result = version_call(std::string(harness_name(h)), tool->name);
        if (h == Harness::Claude) {
            feed(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"c","content":)" +
                 field(result, "content").dump() + "}]}}");
            check(events.empty(), "Claude tool reply");
            feed(R"({"type":"result","subtype":"success","is_error":false})");
        } else {
            feed(R"({"method":"session/update","params":{"sessionId":"room","update":{"sessionUpdate":"tool_call_update","toolCallId":"c","status":"completed","rawOutput":)" + result.dump() + "}}}");
            check(events.empty() && !adapter.has_active_mcp_call(), "completed ACP call");
            feed(R"({"jsonrpc":"2.0","id":7,"result":{"stopReason":"end_turn"}})");
        }
    }
    check(turn_ok(events), "successful terminal");
    check(!turn_ok({}), "missing terminal");
    auto& done = std::get<proto::Done>(events.front());
    done.outcome = proto::Outcome::Stopped;
    check(!turn_ok(events), "stopped turn");
    std::cout << "offline " << harness_name(h)
              << (turn_only ? ": turn only\n" : ": nexus_version and turn completed\n");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::string(argv[1]) == "broker") {
        version_call("broker", "nexus_version");
        return 0;
    }
    const auto h = parse_harness(argv[1]);
    if (!h || *h == Harness::Mock) return 2;
    rehearse(*h);
    return 0;
}
