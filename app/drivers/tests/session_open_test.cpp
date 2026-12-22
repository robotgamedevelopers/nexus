// Row 2.3, the adapter's part: the session-open's answer binds the session id, and an ACP load's replay is dropped.
// v1.0.80: drivers/rpc/nexus_rpc/backends.py acp() 2195-2202 (capture_replay drops every notification during the
// open, all but Grok's _x.ai/models/update), 2256 (a load's id is the one loaded when the answer names none), muse()
// 2888 (Muse names it result.session.sessionId), codex() 1766-1769 (thread/resume with excludeTurns).
// HarnessAdapter alone: no process, clock or file.

#include "adapters.h"
#include "json.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

using namespace nexus::app::drivers;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

namespace {

std::vector<std::string> sessions(const std::vector<proto::DriverMessage>& events) {
    std::vector<std::string> out;
    for (const auto& e : events) {
        if (const auto* s = std::get_if<proto::Session>(&e)) out.push_back(s->id);
    }
    return out;
}

bool any_output(const std::vector<proto::DriverMessage>& events) {
    for (const auto& e : events) {
        if (std::holds_alternative<proto::Text>(e) || std::holds_alternative<proto::Tool>(e) ||
            std::holds_alternative<proto::ChildAgents>(e) || std::holds_alternative<proto::Wake>(e) ||
            std::holds_alternative<proto::Busy>(e)) {
            return true;
        }
    }
    return false;
}

std::string update(const std::string& sid, const std::string& body) {
    return R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":")" + sid + R"(","update":)" + body +
           "}}";
}

// An ACP load (Grok, Antigravity): what comes before its answer is replay and shows nothing, even with a turn open
// (v2 writes the prompt before the load answers until the boot gate lands); the answer, which names no id, binds the
// id loaded; what comes after is the turn's.
void acp_load_drops_replay(Harness h) {
    HarnessAdapter a(h);
    std::vector<proto::DriverMessage> ev;
    JsonValue open;
    CHECK(parse_json(a.encode_session_open(7, "/example/room", "stored-1", false), open).is_ok());
    CHECK(open.get_str("method") == "session/load");
    a.begin_turn_context(8, "prompt", false, false, 1000);
    const std::uint64_t turn = 1;
    const std::vector<std::string> replay = {
        update("stored-1", R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"old prompt"}})"),
        update("stored-1", R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"old reply"}})"),
        update("stored-1", R"({"sessionUpdate":"tool_call","toolCallId":"old-call","kind":"subagent","title":"old","status":"in_progress"})"),
        R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"stored-1","type":"subagent_started","subagentSessionId":"old-child","description":"old"}})",
        R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"stored-1","type":"subagent_finished","subagentSessionId":"old-child","summary":"old"}})",
        // An agent's own request carrying the open's id is not the open's answer.
        R"({"jsonrpc":"2.0","id":7,"method":"session/request_permission","params":{"sessionId":"stored-1"}})",
    };
    for (const auto& l : replay) {
        CHECK(a.feed_vendor_line(l, turn, ev, 1000).is_ok());
        CHECK(!any_output(ev));
        CHECK(sessions(ev).empty());
    }
    CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":7,"result":{}})", turn, ev, 1000).is_ok());
    CHECK(sessions(ev) == std::vector<std::string>{"stored-1"});
    CHECK(a.vendor_session_id() == "stored-1");
    CHECK(a.feed_vendor_line(update("stored-1", R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"new reply"}})"),
                             turn, ev, 1000).is_ok());
    bool text = false;
    for (const auto& e : ev) {
        if (const auto* t = std::get_if<proto::Text>(&e)) text = text || t->delta == "new reply";
    }
    CHECK(text);
}

// A new ACP session: its answer's id, bound once (not twice by the general result path).
void acp_new_binds_once(Harness h) {
    HarnessAdapter a(h);
    std::vector<proto::DriverMessage> ev;
    (void)a.encode_session_open(3, "/example/room", "", false);
    CHECK(a.feed_vendor_line(update("x", R"({"sessionUpdate":"available_commands_update","availableCommands":[]})"),
                             0, ev, 1000).is_ok());
    CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":3,"result":{"sessionId":"new-1"}})", 0, ev, 1000).is_ok());
    CHECK(sessions(ev) == std::vector<std::string>{"new-1"});
    CHECK(a.vendor_session_id() == "new-1");
}

// Muse: the recorded session/start answer names the id session.sessionId; its modelId is still read.
void muse_session_id() {
    HarnessAdapter a(Harness::Muse);
    std::vector<proto::DriverMessage> ev;
    (void)a.encode_session_open(2, "/example/room", "", false);
    CHECK(a.feed_vendor_line(
              R"({"jsonrpc":"2.0","id":2,"result":{"session":{"sessionId":"muse-1","modelId":"muse-spark-1.3","status":"idle"},"viewCursor":"v1"}})",
              0, ev, 1000).is_ok());
    CHECK(sessions(ev) == std::vector<std::string>{"muse-1"});
    CHECK(a.vendor_session_id() == "muse-1");
}

// Codex resumes without its history in the answer.
void codex_resume_excludes_turns() {
    HarnessAdapter a(Harness::Codex);
    JsonValue open;
    CHECK(parse_json(a.encode_session_open(4, "/example/room", "thread-1", false), open).is_ok());
    CHECK(open.get_str("method") == "thread/resume");
    const JsonValue* p = open.get("params");
    CHECK(p && p->get_str("threadId") == "thread-1" && p->get_bool("excludeTurns") == true);
    CHECK(parse_json(a.encode_session_open(5, "/example/room", "", false), open).is_ok());
    CHECK(open.get_str("method") == "thread/start" && !open.get("params")->get("excludeTurns"));
}

} // namespace

int main() {
    try {
        acp_load_drops_replay(Harness::Grok);
        acp_load_drops_replay(Harness::Antigravity);
        acp_new_binds_once(Harness::Grok);
        acp_new_binds_once(Harness::Antigravity);
        muse_session_id();
        codex_resume_excludes_turns();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "session_open_test: CHECK failed: %s\n", e.what());
        return 1;
    }
    std::printf("session_open_test: ok\n");
    return 0;
}
