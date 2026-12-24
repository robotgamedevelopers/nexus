// Swap 2.15, offline rehearsal. Each case owns a fresh broker and a single turn.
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

constexpr auto prompt = "Call nexus_version once with no arguments.";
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
bool accepted(const broker::CallerContext& seat, const std::vector<broker::AuditRecord>& audit,
              const JsonValue& reply, const std::vector<proto::DriverMessage>& terminal) {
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
    const auto* done = terminal.size() == 1 ? std::get_if<proto::Done>(&terminal.front()) : nullptr;
    return done && done->turn == turn && done->outcome == proto::Outcome::Ok;
}

void rehearse(Harness h) {
    broker::CallerContext seat;
    seat.owner = "fixture";
    seat.ai_name = "probe-" + std::string(harness_name(h));
    seat.session_id = seat.ai_name + "-session";
    seat.versions.app_version = "2.0.0-" + std::string(harness_name(h));
    broker::BrokerConfig config;
    config.directory.owner = seat.owner;
    config.directory.enable_host_nova_bridge = false;
    config.clock_ms = [] { return 100u; };
    broker::McpServer server(config);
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
    if (h == Harness::Claude || acp) {
        const auto* tool = events.size() == 1 ? std::get_if<proto::Tool>(&events.front()) : nullptr;
        check(tool && tool->turn == turn && tool->name == "nexus_version", "tool announcement");
    }

    const auto reply = decode(server.handle_json(seat,
        R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"nexus_version","arguments":{}}})"));
    const auto result = field(reply, "result").dump();
    if (h == Harness::Claude) {
        feed(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"c","content":)" +
             field(field(reply, "result"), "content").dump() + "}]}}");
        check(events.empty(), "Claude tool reply");
        feed(R"({"type":"result","subtype":"success","is_error":false})");
    } else if (acp) {
        feed(R"({"method":"session/update","params":{"sessionId":"room","update":{"sessionUpdate":"tool_call_update","toolCallId":"c","status":"completed","rawOutput":)" + result + "}}}");
        check(events.empty(), "ACP tool reply");
        feed(R"({"jsonrpc":"2.0","id":7,"result":{"stopReason":"end_turn"}})");
    } else if (h == Harness::Codex) {
        feed(R"({"method":"item/completed","params":{"threadId":"room","turnId":"t","item":{"type":"mcpToolCall","id":"c","tool":"nexus_version","status":"completed","result":)" + result + "}}}");
        for (const auto& event : events) {
            const auto* tool = std::get_if<proto::Tool>(&event);
            check(tool && tool->turn == turn && tool->name == "nexus_version", "Codex tool reply");
        }
        feed(R"({"method":"turn/completed","params":{"threadId":"room","turn":{"id":"t","status":"completed"}}})");
    } else {
        feed(R"({"method":"turn/completed","params":{"sessionId":"room","turnId":"t","terminal":"completed"}})");
    }
    auto audit = server.default_audit().snapshot();
    check(accepted(seat, audit, reply, events), "successful tool and turn");
    check(!accepted(seat, {}, reply, events), "missing call");
    check(!accepted(seat, audit, reply, {}), "missing terminal");
    auto failed = reply;
    (*failed.as_object_mut())["result"] = JsonValue::Object{{"isError", true}};
    check(!accepted(seat, audit, failed, events), "tool error");
    auto& done = std::get<proto::Done>(events.front());
    done.outcome = proto::Outcome::Stopped;
    check(!accepted(seat, audit, reply, events), "stopped turn");
    done.outcome = proto::Outcome::Ok;
    audit.front().session_id = "other-session";
    check(!accepted(seat, audit, reply, events), "wrong session");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto h = parse_harness(argv[1]);
    if (!h || *h == Harness::Mock) return 2;
    rehearse(*h);
    std::cout << "offline " << harness_name(*h) << ": nexus_version and turn completed\n";
    return 0;
}
