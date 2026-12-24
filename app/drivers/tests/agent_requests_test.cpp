// Requests from the agent are answered (swap row 2.4, audit 02-drivers F-H1): a harness's request in the middle of a
// turn is answered at once, a permission or approval by v1.0.80's policy and anything else refused with a well-formed
// error for its protocol, and the turn goes on. The cases are v1.0.80's own (drivers/rpc/test_harness_tools.py,
// drivers/rpc/test_driver.py, drivers/rpc/test_muse_approval_sweep.py, drivers/rpc/nexus_rpc/driver.py Rpc.read),
// for each of the five harnesses, with an unknown request kind and malformed requests for each.
//
// Unit tests: mock processes and an in-memory store only; no real time, sockets, network or harness binaries, and no
// file outside the test's own working directory (nothing here writes a file).
#include "adapters.h"
#include "agent_requests.h"
#include "sessions.h"

#include "store/fs.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace ar = nexus::app::drivers::agent_requests;
namespace st = nexus::app::store;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

JsonValue parse(std::string_view text) {
    JsonValue v;
    CHECK(parse_json(text, v).is_ok());
    return v;
}

const std::set<std::string> kShell = {"project_shell"};
const std::set<std::string> kNone = {};

// ---- v1.0.80 test_harness_tools.py's request shapes ----

const char* kOptions = R"([{"optionId":"always-allow","kind":"allow_always"},{"optionId":"allow-once","kind":"allow_once"},)"
                       R"({"optionId":"reject-once","kind":"reject_once"}])";

// Grok 1.0.88's session/request_permission for a use_tool call (grok_use_tool).
JsonValue grok_use_tool(const std::string& session, const std::string& tool, const std::string& xtool = "use_tool",
                        const std::string& requesting = "") {
    std::string meta = R"({"x.ai/tool":{"version":1,"name":")" + xtool + R"(","kind":"use_tool","namespace":"grok_build"})";
    if (!requesting.empty()) meta += R"(,"x.ai/requestingSessionId":")" + requesting + "\"";
    meta += "}";
    return parse(R"({"sessionId":")" + session + R"(","options":)" + kOptions +
                 R"(,"toolCall":{"toolCallId":"call-1","kind":"other","title":")" + tool +
                 R"(","rawInput":{"variant":"UseTool","tool_name":")" + tool +
                 R"(","tool_input":{"command":"date"}},"_meta":)" + meta + "}}");
}

// Grok 1.0.88's session/request_permission before its task tool starts a sub-agent (grok_task), options[1:].
JsonValue grok_task(const std::string& session, const char* subagent_type, const std::string& xtool = "task") {
    std::string raw = R"({"variant":"Task","prompt":"Run hostname with project_shell and report it.",)"
                      R"("description":"hostname probe","run_in_background":false,"task_id":null)";
    if (subagent_type) raw += R"(,"subagent_type":")" + std::string(subagent_type) + "\"";
    raw += "}";
    return parse(R"({"sessionId":")" + session +
                 R"(","options":[{"optionId":"allow-once","kind":"allow_once"},{"optionId":"reject-once","kind":"reject_once"}],)"
                 R"("toolCall":{"toolCallId":"call-5","kind":"other","title":"hostname probe","rawInput":)" + raw +
                 R"(,"_meta":{"x.ai/tool":{"version":1,"name":")" + xtool +
                 R"(","kind":"task","namespace":"grok_build","label":"Subagent","read_only":false},)"
                 R"("x.ai/requestingSessionId":")" + session + "\"}}}");
}

// Antigravity 1.5.16's session/request_permission for call_mcp_tool (the recorded subagent-spawn fixture's shape).
JsonValue agy_call(const std::string& session, const std::string& server, const std::string& tool,
                   const std::string& name = "call_mcp_tool", bool raw_differs = false, bool with_reject = true) {
    const std::string args = R"({"Arguments":{"command":"hostname"},"ServerName":")" + server + R"(","ToolName":")" +
                             tool + "\"}";
    const std::string raw = raw_differs ? R"({"Arguments":{"command":"id"},"ServerName":")" + server +
                                              R"(","ToolName":")" + tool + "\"}"
                                        : args;
    const std::string options = with_reject
        ? R"([{"kind":"allow_once","name":"Allow","optionId":"allow"},{"kind":"reject_once","name":"Deny","optionId":"deny"}])"
        : R"([{"kind":"allow_once","name":"Allow","optionId":"allow"}])";
    return parse(R"({"sessionId":")" + session + R"(","options":)" + options +
                 R"(,"toolCall":{"toolCallId":"worker-conv:tc-1","name":")" + name + R"(","args":)" + args +
                 R"(,"status":"pending","kind":"execute","title":"MCP Tool","rawInput":)" + raw + "}}");
}

// Muse 1.4.25's approval/request params for a session MCP tool call (muse_request).
JsonValue muse_request(const std::string& session, const std::string& tool, const std::string& kind = "tool",
                       const std::string& extra = "", const std::string& approval = "ap-1") {
    return parse(R"({"sessionId":")" + session + R"(","approvalId":")" + approval + R"(","toolName":")" + tool +
                 R"(","rawArgs":"{\"command\":\"date\"}","subject":{"kind":")" + kind + R"(","toolName":")" + tool +
                 R"("},"availableChoices":[{"choiceId":"allow_once","decision":"approved","scope":"once"},)"
                 R"({"choiceId":"allow_session","decision":"approvedForSession","scope":"session"},)"
                 R"({"choiceId":"allow_local_mcp_tool","decision":"approvedPolicyAmendment","scope":"localPersistent"},)"
                 R"({"choiceId":"abort","decision":"abort","scope":"once","acceptsFeedback":true}],)"
                 R"("currentRequirementId":{"approvalId":")" + approval + R"(","sourceIndex":0})" + extra + "}");
}

JsonValue selected(const char* option) {
    return parse(std::string(R"({"outcome":"selected","optionId":")") + option + "\"}");
}

// ---- the policies, case by case as v1 ----

void test_grok_permission_is_v1s() {
    // test_use_tool_of_a_served_tool_is_allowed_once
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "nexus_project__project_shell"), "s", kShell) ==
          selected("allow-once"));
    // test_anything_else_is_rejected_without_ending_the_turn
    const JsonValue rejected = selected("reject-once");
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "nexus_project__project_shell"), "other", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "nexus_project__project_shell"), "s", kNone) == rejected);
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "other__project_shell"), "s", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "bind_local_session"), "s", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "nexus_project__project_shell", "run_terminal_cmd"), "s",
                                     kShell) == rejected);
    // v1.0.80: a served tool's bare name is let through (Grok fails that call itself and the turn goes on).
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "project_shell"), "s", kShell) == selected("allow-once"));
    // No session known yet: nothing is allowed.
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "nexus_project__project_shell"), "", kShell) == rejected);
    // test_a_worker_sub_agent_is_allowed_once, and nexus-worker-<effort>
    CHECK(ar::acp_permission_outcome(grok_task("s", "nexus-worker"), "s", kShell) == selected("allow-once"));
    CHECK(ar::acp_permission_outcome(grok_task("s", "nexus-worker-high"), "s", kShell) == selected("allow-once"));
    // test_a_sub_agent_of_any_other_type_is_rejected
    CHECK(ar::acp_permission_outcome(grok_task("s", nullptr), "s", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_task("s", "general-purpose"), "s", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_task("s", "explore"), "s", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_task("s", "nexus-worker"), "other", kShell) == rejected);
    CHECK(ar::acp_permission_outcome(grok_task("s", "nexus-worker"), "s", kNone) == rejected);
    CHECK(ar::acp_permission_outcome(grok_task("s", "nexus-worker", "run_terminal_cmd"), "s", kShell) == rejected);
    // test_a_sub_agents_served_tool_call_comes_on_the_parents_session
    CHECK(ar::acp_permission_outcome(grok_use_tool("s", "nexus_project__project_shell", "use_tool", "child"), "s",
                                     kShell) == selected("allow-once"));
    // test_without_a_reject_option_the_prompt_is_cancelled
    JsonValue no_reject = grok_use_tool("s", "bind_local_session");
    (*no_reject.as_object_mut())["options"] =
        parse(R"([{"optionId":"always-allow","kind":"allow_always"},{"optionId":"allow-once","kind":"allow_once"}])");
    CHECK(ar::acp_permission_outcome(no_reject, "s", kShell) == parse(R"({"outcome":"cancelled"})"));
    // v1's refused_line: the tool is named, never its arguments; a sub-agent's call says so.
    JsonValue child = grok_use_tool("s", "open_page", "use_tool", "child");
    JsonValue& call = (*child.as_object_mut())["toolCall"];
    JsonValue& raw = (*call.as_object_mut())["rawInput"];
    (*raw.as_object_mut())["tool_input"] = parse(R"({"url":"https://example.invalid/secret-path"})");
    const auto line = format_grok_permission_refusal(child, ar::acp_permission_outcome(child, "s", kShell));
    CHECK(line && *line == "nexus-rpc-driver: refused open_page for a sub-agent: not a tool nexus serves to this "
                           "session; the harness may end that agent's turn over it");
    std::puts("  PASS test_grok_permission_is_v1s");
}

void test_worker_types() {
    CHECK(ar::is_grok_worker_type("nexus-worker"));
    CHECK(ar::is_grok_worker_type("nexus-worker-low"));
    CHECK(ar::is_grok_worker_type("nexus-worker-abcdefghijklmnop"));   // 16 letters
    CHECK(!ar::is_grok_worker_type("nexus-worker-abcdefghijklmnopq")); // 17
    CHECK(!ar::is_grok_worker_type("nexus-worker-"));
    CHECK(!ar::is_grok_worker_type("nexus-worker-High"));
    CHECK(!ar::is_grok_worker_type("nexus-worker-x1"));
    CHECK(!ar::is_grok_worker_type("nexus-workers"));
    CHECK(!ar::is_grok_worker_type("general-purpose"));
    std::puts("  PASS test_worker_types");
}

void test_antigravity_permission_is_v1s() {
    // test_an_antigravity_sub_agents_served_tool_call_is_allowed_on_the_parents_session, and the call_mcp_tool rules.
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_shell"), "p", kShell) == selected("allow"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_shell"), "other", kShell) ==
          selected("deny"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_shell"), "p", kNone) == selected("deny"));
    // v1.0.80 SERVER_ALIAS: agy's renamed second server, nexus_project_<8 hex digits>, is nexus's own.
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project_49fd85b9", "project_shell"), "p", kShell) ==
          selected("allow"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project_49fd85b", "project_shell"), "p", kShell) ==
          selected("deny"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project_49FD85B9", "project_shell"), "p", kShell) ==
          selected("deny"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "some_other_server", "project_shell"), "p", kShell) ==
          selected("deny"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_unserved"), "p", kShell) ==
          selected("deny"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_shell", "call_mcp_tool", true), "p",
                                     kShell) == selected("deny"));
    // On resume agy can name the tool directly.
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_shell", "mcp_nexus_project_project_shell"),
                                     "p", kShell) == selected("allow"));
    CHECK(ar::acp_permission_outcome(agy_call("p", "nexus_project", "project_shell", "call_mcp_tool", false, false),
                                     "p", kNone) == parse(R"({"outcome":"cancelled"})"));
    std::puts("  PASS test_antigravity_permission_is_v1s");
}

void test_muse_choice_is_v1s() {
    // test_served_tool_is_allowed_once
    CHECK(ar::muse_choice(muse_request("s", "mcp__nexus__project_shell"), "s", kShell) == std::string("allow_once"));
    // test_anything_else_is_rejected
    CHECK(ar::muse_choice(muse_request("s", "mcp__nexus__project_shell"), "other", kShell) == std::string("abort"));
    CHECK(ar::muse_choice(muse_request("s", "mcp__nexus__project_shell"), "s", kNone) == std::string("abort"));
    CHECK(ar::muse_choice(muse_request("s", "mcp__other__project_shell"), "s", kShell) == std::string("abort"));
    CHECK(ar::muse_choice(muse_request("s", "mcp__nexus__project_shell", "shell"), "s", kShell) ==
          std::string("abort"));
    // test_a_muse_sub_agents_served_tool_call_is_allowed_on_the_parents_session: the child named in subagentOrigin.
    const JsonValue sub = muse_request("root", "mcp__nexus__project_shell", "tool",
                                       R"(,"subagentOrigin":{"subagentId":"subagent-1","childSessionId":"child"})");
    CHECK(ar::muse_choice(sub, "root", kShell) == std::string("allow_once"));
    CHECK(ar::muse_choice(sub, "child", kShell) == std::string("abort"));
    // The reject that is once comes before one of a wider scope; none offered, no decision.
    const JsonValue scoped = parse(
        R"({"sessionId":"s","toolName":"x","subject":{"kind":"tool","toolName":"x"},"availableChoices":[)"
        R"({"choiceId":"deny_session","decision":"denied","scope":"session"},{"choiceId":"deny_once","decision":"denied","scope":"once"}]})");
    CHECK(ar::muse_choice(scoped, "s", kShell) == std::string("deny_once"));
    const JsonValue none = parse(R"({"sessionId":"s","availableChoices":[{"choiceId":"ok","decision":"approved","scope":"once"}]})");
    CHECK(!ar::muse_choice(none, "s", kShell).has_value());
    std::puts("  PASS test_muse_choice_is_v1s");
}

// ---- the adapter: each request answered, no event, the turn goes on ----

struct Fed {
    std::vector<proto::DriverMessage> events;
    std::vector<JsonValue> replies;
    std::vector<std::string> log;
};

Fed feed(HarnessAdapter& a, std::string_view line, std::uint64_t turn, std::uint64_t now_ms = 1000) {
    Fed f;
    CHECK(a.feed_vendor_line(line, turn, f.events, now_ms).is_ok());
    for (const auto& r : a.take_agent_replies()) f.replies.push_back(parse(r));
    f.log = a.take_agent_request_log();
    CHECK(!a.has_agent_replies());
    return f;
}

bool is_error_answer(const JsonValue& reply, const JsonValue& id, std::int64_t code, std::string_view message) {
    const JsonValue* err = reply.get("error");
    return reply.get_str("jsonrpc") == std::string("2.0") && reply.get("id") && *reply.get("id") == id && err &&
           err->get_i64("code") == code && err->get_str("message") == std::string(message) && !reply.get("result");
}

bool no_turn_event(const Fed& f) {
    for (const auto& e : f.events) {
        if (std::holds_alternative<proto::Done>(e) || std::holds_alternative<proto::Error>(e)) return false;
    }
    return true;
}

// Every JSON-RPC harness: a request kind nexus has never heard of, with a number and a string id, is refused with
// v1's -32601; a request whose method is no string too; a permission request whose params are no object gets -32602;
// an approval/request whose params are no object gets -32601 as in v1. None is an event of the turn.
void test_every_rpc_harness_refuses_the_unknown_and_the_malformed() {
    for (const Harness h : {Harness::Grok, Harness::Antigravity, Harness::Codex, Harness::Muse}) {
        HarnessAdapter a(h);
        Fed f = feed(a, R"({"jsonrpc":"2.0","id":41,"method":"fs/read_text_file","params":{"path":"/tmp/x"}})", 1);
        CHECK(f.events.empty() && f.replies.size() == 1);
        CHECK(is_error_answer(f.replies[0], JsonValue(41), -32601, "Client capability unavailable"));
        CHECK(f.log.size() == 1 && f.log[0].find("fs/read_text_file") != std::string::npos);

        f = feed(a, R"({"jsonrpc":"2.0","id":"req-x","method":"vendor/neverHeardOf"})", 1);
        CHECK(f.events.empty() && f.replies.size() == 1);
        CHECK(is_error_answer(f.replies[0], JsonValue("req-x"), -32601, "Client capability unavailable"));

        f = feed(a, R"({"jsonrpc":"2.0","id":42,"method":7,"params":{}})", 1);
        CHECK(f.events.empty() && f.replies.size() == 1);
        CHECK(is_error_answer(f.replies[0], JsonValue(42), -32601, "Client capability unavailable"));

        f = feed(a, R"({"jsonrpc":"2.0","id":43,"method":"session/request_permission","params":"oops"})", 1);
        CHECK(f.events.empty() && f.replies.size() == 1);
        CHECK(is_error_answer(f.replies[0], JsonValue(43), -32602, "Invalid params"));

        f = feed(a, R"({"jsonrpc":"2.0","id":44,"method":"approval/request","params":[1]})", 1);
        CHECK(f.events.empty() && f.replies.size() == 1);
        CHECK(is_error_answer(f.replies[0], JsonValue(44), -32601, "Client capability unavailable"));

        // A null id is still a request's: answered with it.
        f = feed(a, R"({"jsonrpc":"2.0","id":null,"method":"terminal/create"})", 1);
        CHECK(f.replies.size() == 1 && is_error_answer(f.replies[0], JsonValue(nullptr), -32601,
                                                       "Client capability unavailable"));
        // A notification is never answered.
        f = feed(a, R"({"jsonrpc":"2.0","method":"vendor/somethingHappened","params":{}})", 1);
        CHECK(f.replies.empty());
    }
    std::puts("  PASS test_every_rpc_harness_refuses_the_unknown_and_the_malformed");
}

std::string texts(const std::vector<Fed>& fs) {
    std::string out;
    for (const auto& f : fs) {
        for (const auto& e : f.events) {
            if (const auto* t = std::get_if<proto::Text>(&e)) out += t->delta;
        }
    }
    return out;
}

const proto::Done* done_of(const Fed& f) {
    for (const auto& e : f.events) {
        if (const auto* d = std::get_if<proto::Done>(&e)) return d;
    }
    return nullptr;
}

std::string acp_chunk(const char* sid, const char* text) {
    return std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":")") + sid +
           R"(","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":")" + text + "\"}}}}";
}

std::string request_line(const std::string& id, const char* method, const JsonValue& params) {
    return R"({"jsonrpc":"2.0","id":)" + id + R"(,"method":")" + method + R"(","params":)" + params.dump() + "}";
}

void test_grok_and_antigravity_answer_and_the_turn_goes_on() {
    for (const Harness h : {Harness::Grok, Harness::Antigravity}) {
        const bool grok = h == Harness::Grok;
        HarnessAdapter a(h);
        a.set_served_tools(kShell);
        CHECK(feed(a, R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"root"}})", 0).replies.empty());
        a.begin_turn_context(2, "fixture", false, false, 1000);
        a.set_turn_active(true);
        std::vector<Fed> turn;
        turn.push_back(feed(a, acp_chunk("root", "before "), 1));
        const JsonValue served = grok ? grok_use_tool("root", "nexus_project__project_shell")
                                      : agy_call("root", "nexus_project", "project_shell");
        const JsonValue unserved = grok ? grok_use_tool("root", "open_page")
                                        : agy_call("root", "nexus_project", "project_unserved");
        Fed allow = feed(a, request_line("7", "session/request_permission", served), 1);
        CHECK(allow.replies.size() == 1 && allow.log.empty() && no_turn_event(allow));
        CHECK(allow.replies[0].get("id") && *allow.replies[0].get("id") == JsonValue(7));
        CHECK(*allow.replies[0].get("result") ==
              parse(std::string(R"({"outcome":)") + selected(grok ? "allow-once" : "allow").dump() + "}"));
        Fed deny = feed(a, request_line("\"p-8\"", "session/request_permission", unserved), 1);
        CHECK(deny.replies.size() == 1 && no_turn_event(deny));
        CHECK(*deny.replies[0].get("id") == JsonValue("p-8"));
        CHECK(*deny.replies[0].get("result") ==
              parse(std::string(R"({"outcome":)") + selected(grok ? "reject-once" : "deny").dump() + "}"));
        CHECK(deny.log.size() == 1 && deny.log[0].find("refused") != std::string::npos);
        turn.push_back(allow);
        turn.push_back(deny);
        turn.push_back(feed(a, R"({"jsonrpc":"2.0","id":9,"method":"fs/write_text_file","params":{"path":"/x"}})", 1));
        turn.push_back(feed(a, R"({"jsonrpc":"2.0","id":10,"method":"session/request_permission"})", 1));
        CHECK(is_error_answer(turn.back().replies.at(0), JsonValue(10), -32602, "Invalid params"));
        turn.push_back(feed(a, acp_chunk("root", "after"), 1));
        turn.push_back(feed(a, R"({"jsonrpc":"2.0","id":2,"result":{"stopReason":"end_turn"}})", 1));
        for (std::size_t i = 0; i + 1 < turn.size(); ++i) CHECK(no_turn_event(turn[i]));
        const proto::Done* d = done_of(turn.back());
        CHECK(d && d->turn == 1 && d->outcome == proto::Outcome::Ok);
        CHECK(texts(turn) == "before after");
    }
    std::puts("  PASS test_grok_and_antigravity_answer_and_the_turn_goes_on");
}

void test_codex_refuses_every_request_as_v1_and_the_turn_goes_on() {
    // v1 runs Codex with approvalPolicy never and approves the served tools in its config, so nothing asks; whatever
    // does is answered -32601 (driver.py Rpc.read's else).
    HarnessAdapter a(Harness::Codex);
    a.set_served_tools(kShell);
    std::vector<Fed> turn;
    turn.push_back(feed(a, R"({"method":"turn/started","params":{"turn":{"id":"t"}}})", 1));
    turn.push_back(feed(a, R"({"method":"item/agentMessage/delta","params":{"turnId":"t","itemId":"m","delta":"before "}})", 1));
    std::uint64_t id = 100;
    for (const char* method : {"item/commandExecution/requestApproval", "item/fileChange/requestApproval",
                               "item/tool/requestUserInput", "mcpServer/elicitation/request", "execCommandApproval",
                               "applyPatchApproval", "account/chatgptAuthTokens/refresh", "item/tool/call"}) {
        Fed f = feed(a, request_line(std::to_string(id), method,
                                     parse(R"({"threadId":"th","turnId":"t","itemId":"i"})")), 1);
        CHECK(f.replies.size() == 1 && no_turn_event(f));
        CHECK(is_error_answer(f.replies[0], JsonValue(static_cast<std::int64_t>(id)), -32601,
                              "Client capability unavailable"));
        turn.push_back(f);
        ++id;
    }
    turn.push_back(feed(a, R"({"method":"item/agentMessage/delta","params":{"turnId":"t","itemId":"m","delta":"after"}})", 1));
    turn.push_back(feed(a, R"({"method":"turn/completed","params":{"turn":{"id":"t","status":"completed"}}})", 1));
    const proto::Done* d = done_of(turn.back());
    CHECK(d && d->turn == 1 && d->outcome == proto::Outcome::Ok);
    CHECK(texts(turn) == "before after");
    std::puts("  PASS test_codex_refuses_every_request_as_v1_and_the_turn_goes_on");
}

// test_the_driver_answers_and_decides: Muse's approval/request gets a receipt, then approval/decide naming one of its
// own choices; the decide's answer is no answer of the turn's, and Muse's refusal of it is said, never a turn's end.
void test_muse_receipt_decide_and_the_turn_goes_on() {
    HarnessAdapter a(Harness::Muse);
    a.set_served_tools(kShell);
    CHECK(feed(a, R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":"s"}}})", 0).replies.empty());
    a.begin_turn_context(2, "fixture", false, false, 1000);
    CHECK(feed(a, R"({"jsonrpc":"2.0","id":2,"result":{"turnId":"t"}})", 1).replies.empty());

    Fed f = feed(a, request_line("7", "approval/request", muse_request("s", "mcp__nexus__project_shell")), 1,
                 1765000000123ULL);
    CHECK(no_turn_event(f) && f.replies.size() == 2);
    CHECK(f.replies[0] == parse(R"({"jsonrpc":"2.0","id":7,"result":{}})"));
    const JsonValue& decide = f.replies[1];
    CHECK(decide.get_str("method") == std::string("approval/decide"));
    CHECK(decide.get_str("id") == std::string("nexus-decide-1"));
    JsonValue params = *decide.get("params");
    const auto command = params.get_str("commandId");
    CHECK(command && command->size() == 36 && (*command)[14] == '7');
    CHECK(command->compare(0, 13, "019af232-b27b") == 0);   // 1765000000123 ms in the UUIDv7 time field
    params.as_object_mut()->erase("commandId");
    CHECK(params == parse(R"({"sessionId":"s","approvalId":"ap-1","choiceId":"allow_once",)"
                          R"("requirementId":{"approvalId":"ap-1","sourceIndex":0}})"));

    // An unserved tool: receipt, and the reject.
    f = feed(a, request_line("8", "approval/request", muse_request("s", "mcp__nexus__unserved", "tool", "", "ap-2")), 1);
    CHECK(f.replies.size() == 2 && f.replies[1].get("params")->get_str("choiceId") == std::string("abort"));
    CHECK(f.replies[1].get_str("id") == std::string("nexus-decide-2"));
    // No choice to make: the receipt alone.
    f = feed(a, request_line("9", "approval/request", parse(R"({"sessionId":"s","approvalId":"ap-3"})")), 1);
    CHECK(f.replies.size() == 1 && *f.replies[0].get("id") == JsonValue(9));

    // The decide's answers: taken, no event, no reply; a refusal is said.
    f = feed(a, R"({"jsonrpc":"2.0","id":"nexus-decide-1","result":{}})", 1);
    CHECK(f.events.empty() && f.replies.empty() && f.log.empty());
    f = feed(a, R"({"jsonrpc":"2.0","id":"nexus-decide-2","error":{"code":-32000,"message":"approval\nalready resolved"}})", 1);
    CHECK(f.events.empty() && f.replies.empty());
    CHECK(f.log.size() == 1 && f.log[0] == "muse: the harness refused approval/decide for approval ap-2 "
                                           "(mcp__nexus__unserved): The harness refused approval/decide: approval "
                                           "already resolved");

    f = feed(a, R"({"jsonrpc":"2.0","id":11,"method":"session/neverHeardOf","params":{}})", 1);
    CHECK(f.replies.size() == 1 && is_error_answer(f.replies[0], JsonValue(11), -32601, "Client capability unavailable"));
    f = feed(a, R"({"method":"turn/completed","params":{"sessionId":"s","turnId":"t","terminal":"completed"}})", 1);
    const proto::Done* d = done_of(f);
    CHECK(d && d->turn == 1 && d->outcome == proto::Outcome::Ok);
    std::puts("  PASS test_muse_receipt_decide_and_the_turn_goes_on");
}

void test_claude_control_requests_and_the_turn_goes_on() {
    for (const bool bypass : {false, true}) {
        HarnessAdapter a(Harness::Claude);
        a.set_claude_permission_bypass(bypass);
        std::vector<Fed> turn;
        turn.push_back(feed(a, R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"before "}}})", 1));
        Fed f = feed(a, R"({"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool","tool_name":"Bash",)"
                        R"("input":{"command":"date"},"tool_use_id":"toolu_1"}})", 1);
        CHECK(f.replies.size() == 1 && no_turn_event(f));
        const JsonValue* resp = f.replies[0].get("response");
        CHECK(f.replies[0].get_str("type") == std::string("control_response") && resp);
        CHECK(resp->get_str("subtype") == std::string("success") && resp->get_str("request_id") == std::string("r1"));
        if (bypass) {
            // v1: canUseTool -> allow, with the input as it came.
            CHECK(*resp->get("response") ==
                  parse(R"({"behavior":"allow","updatedInput":{"command":"date"},"toolUseID":"toolu_1"})"));
        } else {
            CHECK(resp->get("response")->get_str("behavior") == std::string("deny"));
            CHECK(resp->get("response")->get_str("toolUseID") == std::string("toolu_1"));
        }
        turn.push_back(f);
        // A hook_callback is left for the admin guards (their PreToolUse hook): not taken, not answered, no event.
        for (const char* callback : {"nexus_admin_guards", "hook_0"}) {
            const std::string hook = std::string(R"({"type":"control_request","request_id":"h1","request":)"
                                                 R"({"subtype":"hook_callback","callback_id":")") + callback +
                                     R"(","input":{"tool_name":"Bash","tool_input":{"command":"date"}}}})";
            ar::Answer left;
            ar::Context cctx;
            cctx.harness = Harness::Claude;
            cctx.claude_bypass = bypass;
            CHECK(!ar::answer_claude_control_request(parse(hook), cctx, left));
            CHECK(left.replies.empty() && left.log.empty());
            f = feed(a, hook, 1);
            CHECK(f.replies.empty() && f.log.empty() && no_turn_event(f));
            turn.push_back(f);
        }
        // Any other subtype, one nexus has never heard of included: an error response at once.
        for (const char* subtype : {"mcp_message", "elicitation", "some_future_kind"}) {
            f = feed(a, std::string(R"({"type":"control_request","request_id":"r-)") + subtype +
                            R"(","request":{"subtype":")" + subtype + R"("}})", 1);
            CHECK(f.replies.size() == 1 && no_turn_event(f));
            CHECK(*f.replies[0].get("response") ==
                  parse(std::string(R"({"subtype":"error","request_id":"r-)") + subtype +
                        R"(","error":"Unsupported control request subtype: )" + subtype + "\"}"));
            turn.push_back(f);
        }
        // Malformed: no request object; can_use_tool with no input object; no request_id (nothing can wait on it).
        f = feed(a, R"({"type":"control_request","request_id":"r2","request":"oops"})", 1);
        CHECK(f.replies.size() == 1 &&
              *f.replies[0].get("response") ==
                  parse(R"({"subtype":"error","request_id":"r2","error":"Malformed control request"})"));
        turn.push_back(f);
        f = feed(a, R"({"type":"control_request","request_id":"r3","request":{"subtype":"can_use_tool","input":"x"}})", 1);
        CHECK(f.replies.size() == 1 && f.replies[0].get("response")->get_str("subtype") == std::string("error"));
        turn.push_back(f);
        f = feed(a, R"({"type":"control_request","request":{"subtype":"can_use_tool","input":{}}})", 1);
        CHECK(f.replies.empty() && f.log.size() == 1 && no_turn_event(f));
        turn.push_back(f);
        turn.push_back(feed(a, R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"after"}}})", 1));
        turn.push_back(feed(a, R"({"type":"result","subtype":"success","is_error":false})", 1));
        const proto::Done* d = done_of(turn.back());
        CHECK(d && d->turn == 1 && d->outcome == proto::Outcome::Ok);
        CHECK(texts(turn) == "before after");
    }
    std::puts("  PASS test_claude_control_requests_and_the_turn_goes_on");
}

// An answer longer than the harness's stdin takes would never arrive: that one request is refused instead.
void test_an_answer_too_long_to_write_is_a_refusal() {
    ar::Context ctx;
    ctx.harness = Harness::Claude;
    ctx.claude_bypass = true;
    ctx.max_reply_bytes = 200;
    ar::Answer out;
    const std::string big(400, 'x');
    CHECK(ar::answer_claude_control_request(
        parse(R"({"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool","input":{"content":")" +
              big + "\"}}}"),
        ctx, out));
    CHECK(out.replies.size() == 1 && out.replies[0].size() <= 200);
    CHECK(parse(out.replies[0]).get("response")->get_str("subtype") == std::string("error"));

    ar::Context rpc;
    rpc.harness = Harness::Grok;
    rpc.session = "s";
    rpc.served = &kShell;
    rpc.max_reply_bytes = 80;  // the refusal (72 bytes) fits; the allow (92) does not
    out = {};
    CHECK(ar::answer_jsonrpc_request(
        parse(request_line("5", "session/request_permission", grok_use_tool("s", "nexus_project__project_shell"))),
        rpc, out));
    CHECK(out.replies.size() == 1);
    CHECK(is_error_answer(parse(out.replies[0]), JsonValue(5), -32602, "Invalid params"));

    // Even the refusal is too long (it echoes an id longer than the limit): nothing can answer it, the log says so.
    rpc.max_reply_bytes = 200;
    out = {};
    CHECK(ar::answer_jsonrpc_request(parse(R"({"jsonrpc":"2.0","id":")" + big + R"(","method":"fs/read_text_file"})"),
                                     rpc, out));
    CHECK(out.replies.empty());
    CHECK(out.log.size() == 2 && out.log[0].find("is not sent") != std::string::npos);
    out = {};
    CHECK(ar::answer_claude_control_request(
        parse(R"({"type":"control_request","request_id":")" + big + R"(","request":{"subtype":"mcp_message"}})"), ctx,
        out));
    CHECK(out.replies.empty() && out.log.size() == 2 && out.log[0].find("is not sent") != std::string::npos);
    ctx.claude_bypass = false;
    out = {};
    CHECK(ar::answer_claude_control_request(
        parse(R"({"type":"control_request","request_id":")" + big +
              R"(","request":{"subtype":"can_use_tool","input":{}}})"),
        ctx, out));
    CHECK(out.replies.empty() && out.log.size() == 1);

    // A Muse decide too long to send: the receipt goes, the decide is said and not recorded as decided.
    ar::MuseApprovals muse;
    ar::Context m;
    m.harness = Harness::Muse;
    m.session = "s";
    m.served = &kShell;
    m.max_reply_bytes = 100;
    m.muse = &muse;
    out = {};
    CHECK(ar::answer_jsonrpc_request(
        parse(request_line("7", "approval/request", muse_request("s", "mcp__nexus__project_shell"))), m, out));
    CHECK(out.replies.size() == 1 && parse(out.replies[0]) == parse(R"({"jsonrpc":"2.0","id":7,"result":{}})"));
    CHECK(out.log.size() == 1 && out.log[0].find("the approval/decide for approval ap-1") != std::string::npos);
    CHECK(muse.decided().empty() && muse.deciding().empty() && muse.decisions() == 0);
    std::puts("  PASS test_an_answer_too_long_to_write_is_a_refusal");
}

void test_muse_command_ids() {
    const std::string a = ar::muse_command_id(1765000000123ULL, 1);
    const std::string b = ar::muse_command_id(1765000000123ULL, 2);
    CHECK(a.size() == 36 && b.size() == 36 && a != b);
    CHECK(a[8] == '-' && a[13] == '-' && a[18] == '-' && a[23] == '-');
    CHECK(a[14] == '7');
    CHECK(a[19] == '8' || a[19] == '9' || a[19] == 'a' || a[19] == 'b');
    CHECK(a == "019af232-b27b-7000-8000-000000000001");
    std::puts("  PASS test_muse_command_ids");
}

// ---- through the session manager: the answer reaches the driver's stdin, and the turn ends as it would have ----

// A stand-in for the engine's wall: it puts the command inside a test wall program, as the real wall does, so
// start_driver sees a wrapped command (a walled Claude gets its permission bypass only then). Nothing is run.
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> written;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    Rig() {
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "agent-requests", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
    }

    void add(const char* id, Harness h, const char* home) {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "fixture";
        cfg.harness = h;
        cfg.binary = "/bin/harness";
        cfg.account_home = home;
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }

    // The id of the last line written with this method.
    JsonValue id_of(std::string_view method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            JsonValue v;
            if (parse_json(*it, v).is_ok() && v.get_str("method") == std::string(method) && v.get("id")) {
                return *v.get("id");
            }
        }
        CHECK(false);
        return JsonValue();
    }

    // The answer written to the request with this id (a line with that id and no method).
    const JsonValue* answer_to(const JsonValue& id, std::vector<JsonValue>& keep) const {
        for (const auto& w : written) {
            JsonValue v;
            if (!parse_json(w, v).is_ok() || v.get("method") || !v.get("id") || !(*v.get("id") == id)) continue;
            keep.push_back(std::move(v));
            return &keep.back();
        }
        return nullptr;
    }

    std::string ai_text(const char* id) const {
        std::string out;
        for (const auto& t : mgr->session(id)->transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::AiText) out += t.text;
        }
        return out;
    }

    void ended_well(const char* id) const {
        const SessionSnapshot* s = mgr->session(id);
        CHECK(s->open_turn == 0);
        CHECK(!s->last_turn_errored);
        CHECK(s->driver_alive);
    }
};

const char* kAsk =
    R"({"jsonrpc":"2.0","id":41,"method":"fs/read_text_file","params":{"sessionId":"root","path":"/tmp/x"}})"
    "\n"
    R"({"jsonrpc":"2.0","id":42,"method":["not","a","string"]})"
    "\n"
    R"({"jsonrpc":"2.0","id":"p-43","method":"session/request_permission","params":"oops"})";

void check_asks_answered(const Rig& r) {
    std::vector<JsonValue> keep;
    keep.reserve(8);
    const JsonValue* a41 = r.answer_to(JsonValue(41), keep);
    const JsonValue* a42 = r.answer_to(JsonValue(42), keep);
    const JsonValue* a43 = r.answer_to(JsonValue("p-43"), keep);
    CHECK(a41 && is_error_answer(*a41, JsonValue(41), -32601, "Client capability unavailable"));
    CHECK(a42 && is_error_answer(*a42, JsonValue(42), -32601, "Client capability unavailable"));
    CHECK(a43 && is_error_answer(*a43, JsonValue("p-43"), -32602, "Invalid params"));
}

void enqueue_lines(MockProcessHost& host, std::string_view text) {
    std::size_t at = 0;
    while (at <= text.size()) {
        const std::size_t nl = text.find('\n', at);
        const std::string_view line = text.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at);
        if (!line.empty()) host.enqueue_stdout_all(line);
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
}

void test_session_grok_and_antigravity() {
    for (const Harness h : {Harness::Grok, Harness::Antigravity}) {
        Rig r;
        // A directory of its own: a Grok or Antigravity start writes its profiles or room there (row 1.16, rooms.h).
        const auto home = std::filesystem::absolute(h == Harness::Grok ? "agent-requests-grok" : "agent-requests-agy");
        std::error_code ec;
        std::filesystem::remove_all(home, ec);
        r.add("acp", h, home.string().c_str());
        CHECK(r.mgr->submit_prompt("acp", "hello").is_ok());
        CHECK(r.mgr->poll_session("acp", 0, 1000).is_ok());
        const JsonValue open_id = r.id_of("session/new");
        // While the session opens no prompt is written, and what the agent asks is answered (row 2.3).
        enqueue_lines(r.host, kAsk);
        CHECK(r.mgr->poll_session("acp", 0, 1010).is_ok());
        check_asks_answered(r);
        CHECK(r.mgr->session("acp")->open_turn == 0);
        r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + open_id.dump() + R"(,"result":{"sessionId":"root"}})");
        CHECK(r.mgr->poll_session("acp", 0, 1020).is_ok());
        const JsonValue prompt_id = r.id_of("session/prompt");
        r.written.clear();
        r.host.enqueue_stdout_all(acp_chunk("root", "before "));
        enqueue_lines(r.host, kAsk);
        r.host.enqueue_stdout_all(request_line("44", "session/request_permission",
                                               h == Harness::Grok ? grok_use_tool("root", "nexus_project__project_shell")
                                                                  : agy_call("root", "nexus_project", "project_shell")));
        CHECK(r.mgr->poll_session("acp", 0, 1100).is_ok());
        CHECK(r.mgr->session("acp")->open_turn == 1);
        check_asks_answered(r);
        std::vector<JsonValue> keep;
        const JsonValue* a44 = r.answer_to(JsonValue(44), keep);
        // No tool is served to this session yet, so the call is refused, only that one.
        CHECK(a44 && *a44->get("result") ==
                         parse(std::string(R"({"outcome":)") +
                               selected(h == Harness::Grok ? "reject-once" : "deny").dump() + "}"));
        r.host.enqueue_stdout_all(acp_chunk("root", "after"));
        r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + prompt_id.dump() +
                                  R"(,"result":{"stopReason":"end_turn"}})");
        CHECK(r.mgr->poll_session("acp", 0, 1200).is_ok());
        r.ended_well("acp");
        CHECK(r.ai_text("acp") == "before after");
    }
    std::puts("  PASS test_session_grok_and_antigravity");
}

void test_session_codex() {
    Rig r;
    r.add("cx", Harness::Codex, "/srv/fixture-codex");
    CHECK(r.mgr->submit_prompt("cx", "hello", nullptr, false, 10).is_ok());
    for (int i = 0; i < 2; ++i) CHECK(r.mgr->poll_session("cx", 0, 11).is_ok());
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + r.id_of("initialize").dump() + R"(,"result":{}})");
    for (int i = 0; i < 2; ++i) CHECK(r.mgr->poll_session("cx", 0, 12).is_ok());
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + r.id_of("account/read").dump() +
                              R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
    for (int i = 0; i < 2; ++i) CHECK(r.mgr->poll_session("cx", 0, 12).is_ok());
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + r.id_of("thread/start").dump() +
                              R"(,"result":{"thread":{"id":"th-1"}}})");
    for (int i = 0; i < 2; ++i) CHECK(r.mgr->poll_session("cx", 0, 13).is_ok());
    CHECK(r.mgr->session("cx")->open_turn == 1);
    r.host.enqueue_stdout_all(R"({"method":"turn/started","params":{"threadId":"th-1","turn":{"id":"t"}}})");
    r.host.enqueue_stdout_all(
        R"({"method":"item/agentMessage/delta","params":{"threadId":"th-1","turnId":"t","itemId":"m","delta":"before "}})");
    enqueue_lines(r.host, kAsk);
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":44,"method":"item/commandExecution/requestApproval",)"
                              R"("params":{"threadId":"th-1","turnId":"t","itemId":"i","command":"date"}})");
    CHECK(r.mgr->poll_session("cx", 0, 14).is_ok());
    CHECK(r.mgr->session("cx")->open_turn == 1);
    check_asks_answered(r);
    std::vector<JsonValue> keep;
    const JsonValue* a44 = r.answer_to(JsonValue(44), keep);
    CHECK(a44 && is_error_answer(*a44, JsonValue(44), -32601, "Client capability unavailable"));
    r.host.enqueue_stdout_all(
        R"({"method":"item/agentMessage/delta","params":{"threadId":"th-1","turnId":"t","itemId":"m","delta":"after"}})");
    r.host.enqueue_stdout_all(R"({"method":"turn/completed","params":{"threadId":"th-1","turn":{"id":"t","status":"completed"}}})");
    CHECK(r.mgr->poll_session("cx", 0, 15).is_ok());
    r.ended_well("cx");
    CHECK(r.ai_text("cx") == "before after");
    std::puts("  PASS test_session_codex");
}

void test_session_muse() {
    Rig r;
    r.add("mu", Harness::Muse, "");
    CHECK(r.mgr->submit_prompt("mu", "hello").is_ok());
    CHECK(r.mgr->poll_session("mu", 0, 1000).is_ok());
    const JsonValue start_id = r.id_of("session/start");
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + start_id.dump() + R"(,"result":{"session":{"id":"root"}}})");
    CHECK(r.mgr->poll_session("mu", 0, 1010).is_ok());
    const JsonValue turn_id = r.id_of("turn/start");
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + turn_id.dump() + R"(,"result":{"turnId":"t"}})");
    enqueue_lines(r.host, kAsk);
    r.host.enqueue_stdout_all(request_line("44", "approval/request", muse_request("root", "mcp__nexus__project_shell")));
    CHECK(r.mgr->poll_session("mu", 0, 1100).is_ok());
    CHECK(r.mgr->session("mu")->open_turn == 1);
    check_asks_answered(r);
    std::vector<JsonValue> keep;
    const JsonValue* a44 = r.answer_to(JsonValue(44), keep);
    CHECK(a44 && *a44 == parse(R"({"jsonrpc":"2.0","id":44,"result":{}})"));
    // The decide follows the receipt: the reject, since no tool is served yet.
    JsonValue decide;
    CHECK(parse_json(r.written.back(), decide).is_ok());
    CHECK(decide.get_str("method") == std::string("approval/decide"));
    CHECK(decide.get("params")->get_str("choiceId") == std::string("abort"));
    // Muse refuses the decide: said, and the turn is still open.
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + decide.get("id")->dump() +
                              R"(,"error":{"code":-32000,"message":"stale requirement"}})");
    CHECK(r.mgr->poll_session("mu", 0, 1200).is_ok());
    CHECK(r.mgr->session("mu")->open_turn == 1);
    CHECK(!r.mgr->session("mu")->turn_errored);
    r.host.enqueue_stdout_all(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"t","terminal":"completed"}})");
    CHECK(r.mgr->poll_session("mu", 0, 1300).is_ok());
    r.ended_well("mu");
    std::puts("  PASS test_session_muse");
}

// Claude through feed_raw_chunk, the session manager's other read path.
void test_session_claude() {
    Rig r;
    r.add("cl", Harness::Claude, "/srv/fixture-claude");
    CHECK(r.mgr->submit_prompt("cl", "hello").is_ok());
    CHECK(r.mgr->session("cl")->open_turn == 1);
    proto::LineReader reader(proto::kMaxLineBytes);
    const std::string chunk =
        R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"before "}}})"
        "\n"
        R"({"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool","tool_name":"Bash","input":{"command":"date"}}})"
        "\n"
        R"({"type":"control_request","request_id":"r2","request":{"subtype":"some_future_kind"}})"
        "\n"
        R"({"type":"control_request","request_id":"r3","request":17})"
        "\n"
        R"({"type":"control_request","request_id":"h1","request":{"subtype":"hook_callback","callback_id":"nexus_admin_guards"}})"
        "\n";
    CHECK(r.mgr->feed_raw_chunk("cl", reader, chunk, 1000).is_ok());
    CHECK(r.mgr->session("cl")->open_turn == 1);
    std::vector<JsonValue> answers;
    std::vector<std::string> guard_answers;
    for (const auto& w : r.written) {
        JsonValue v;
        if (!parse_json(w, v).is_ok() || v.get_str("type") != std::string("control_response")) continue;
        if (v.get("response")->get_str("request_id") == std::string("h1")) {
            guard_answers.push_back(w);
        } else {
            answers.push_back(v);
        }
    }
    // r1, r2, r3 are this handler's; the hook_callback is the guards' (hook_calls.h), which with no judge here refuse it
    // at once, fail closed: one answer, theirs, never this handler's.
    CHECK(answers.size() == 3);
    CHECK(guard_answers.size() == 1 && guard_answers[0] == claude_hook_answer_line("h1", std::string("unjudged")));
    if (answers.size() != 3) return;
    CHECK(answers[0].get("response")->get_str("request_id") == std::string("r1"));
    // A walled Claude has its permission bypass (claude_turn_flags engine_wall): v1's allow, with the input as it came.
    CHECK(*answers[0].get("response")->get("response") ==
          parse(R"({"behavior":"allow","updatedInput":{"command":"date"}})"));
    CHECK(*answers[1].get("response") ==
          parse(R"({"subtype":"error","request_id":"r2","error":"Unsupported control request subtype: some_future_kind"})"));
    CHECK(*answers[2].get("response") ==
          parse(R"({"subtype":"error","request_id":"r3","error":"Malformed control request"})"));
    CHECK(r.mgr->feed_raw_chunk(
        "cl", reader,
        R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"after"}}})"
        "\n"
        R"({"type":"result","subtype":"success","is_error":false})"
        "\n",
        1100).is_ok());
    r.ended_well("cl");
    CHECK(r.ai_text("cl") == "before after");
    std::puts("  PASS test_session_claude");
}

} // namespace

int main() {
    std::puts("agent requests (swap row 2.4):");
    test_grok_permission_is_v1s();
    test_worker_types();
    test_antigravity_permission_is_v1s();
    test_muse_choice_is_v1s();
    test_every_rpc_harness_refuses_the_unknown_and_the_malformed();
    test_grok_and_antigravity_answer_and_the_turn_goes_on();
    test_codex_refuses_every_request_as_v1_and_the_turn_goes_on();
    test_muse_receipt_decide_and_the_turn_goes_on();
    test_claude_control_requests_and_the_turn_goes_on();
    test_an_answer_too_long_to_write_is_a_refusal();
    test_muse_command_ids();
    test_session_grok_and_antigravity();
    test_session_codex();
    test_session_muse();
    test_session_claude();
    std::printf("PASS: %d checks\n", g_checks);
    return 0;
}
