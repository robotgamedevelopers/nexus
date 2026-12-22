#pragma once

// Requests a harness sends nexus in the middle of a turn and then waits on (swap row 2.4, audit 02-drivers F-H1).
// Every one is answered at once, so no turn waits on an answer that never comes: a permission or approval by policy
// (v1.0.80 drivers/rpc/nexus_rpc/project_tools.py permission and muse_choice), anything else refused with a
// well-formed error for that harness's protocol (v1.0.80 drivers/rpc/nexus_rpc/driver.py Rpc.read, -32601
// "Client capability unavailable"; Claude's control protocol answers an error response). Pure functions of the
// line and what the adapter knows: no clock, no I/O; the session manager writes the lines.

#include "json.h"
#include "protocol.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

namespace agent_requests {

// JSON-RPC 2.0's answer to a request nexus has no answer for: v1's, word for word.
inline constexpr std::int64_t kNoCapabilityCode = -32601;
inline constexpr std::string_view kNoCapabilityMessage = "Client capability unavailable";
// A permission request whose params are not an object: v1 raised on it and ended the driver's read; v2 refuses that
// one request and reads on.
inline constexpr std::int64_t kInvalidParamsCode = -32602;
inline constexpr std::string_view kInvalidParamsMessage = "Invalid params";
// The JSON-RPC id prefix of the approval/decide commands nexus sends Muse (v1 driver.py DECIDE): their answers are
// not a turn's and never end one.
inline constexpr std::string_view kDecideIdPrefix = "nexus-decide-";

// What answering a line produced: lines owed to the harness's stdin, in order, and lines for the server's log.
struct Answer {
    std::vector<std::string> replies;
    std::vector<std::string> log;
};

// What the adapter knows that a policy needs.
struct Context {
    Harness harness = Harness::Mock;
    std::string_view session;                     // the vendor session nexus serves tools to ("" before it is known)
    const std::set<std::string>* served = nullptr; // the tools nexus serves that session, by bare name
    bool claude_bypass = false;                   // Claude runs with its permission bypass (behind the wall)
    std::size_t max_reply_bytes = 0;              // the longest line the harness's stdin takes (0: no check)
    std::uint64_t now_ms = 0;                     // for Muse's commandId (UUIDv7 time field)
    std::uint64_t* decisions = nullptr;           // the adapter's count of approval/decide commands sent
};

// v1.0.80 project_tools.permission: the outcome a session/request_permission gets. allow_once only for a tool
// nexus serves this session (call_mcp_tool on nexus_project or its renamed alias nexus_project_<8 hex>, with
// rawInput equal to args; mcp_nexus_project_<tool> on resume; Grok's use_tool of nexus_project__<tool> or the bare
// served name; Grok's task tool starting a nexus-worker[-<effort>] sub-agent), on that session; else reject_once,
// only that call; with no option of the kind, {"outcome":"cancelled"}.
JsonValue acp_permission_outcome(const JsonValue& params, std::string_view session,
                                 const std::set<std::string>& served);

// v1.0.80 project_tools.muse_choice: the choiceId an approval/request is decided with (allow once a served
// mcp__nexus__<tool> on the session, else the reject, once before any other scope), or nullopt when it offers none.
std::optional<std::string> muse_choice(const JsonValue& params, std::string_view session,
                                       const std::set<std::string>& served);

// v1.0.80 grok_account.worker_effort is not None: nexus-worker or nexus-worker-<1 to 16 lowercase letters>.
bool is_grok_worker_type(std::string_view type_name);

// The answer lines themselves.
std::string jsonrpc_result_line(const JsonValue& id, JsonValue result);
std::string jsonrpc_error_line(const JsonValue& id, std::int64_t code, std::string_view message);
std::string claude_success_line(std::string_view request_id, JsonValue response);
std::string claude_error_line(std::string_view request_id, std::string_view error);
// A UUIDv7 for Muse's commandId: now_ms in the time field, n in the rest, so each decide of one adapter differs.
std::string muse_command_id(std::uint64_t now_ms, std::uint64_t n);

// A JSON-RPC request (an object with both "id" and "method") from Grok, Antigravity, Codex or Muse: answered into
// out, and true. False, out untouched, for any other line (a notification or an answer), which the adapter reads on.
bool answer_jsonrpc_request(const JsonValue& doc, const Context& ctx, Answer& out);

// The answer to one of nexus's own approval/decide commands to Muse: true, and a log line if Muse refused it. Such an
// answer is never a turn's (v1 keeps it out of the turn and only says a refusal).
bool take_decide_answer(const JsonValue& doc, Answer& out);

// A Claude stream-json control_request (the CLI asks and waits for a control_response with its request_id): answered
// into out, and true. can_use_tool is allowed with its input when Claude runs with its permission bypass (v1.0.80
// drivers/claude/src/main.ts: bypassPermissions with canUseTool -> allow), else denied; hook_callback is left for the
// admin guards (false: not taken); every other subtype gets an error response. False for any other line.
bool answer_claude_control_request(const JsonValue& doc, const Context& ctx, Answer& out);

} // namespace agent_requests

// The row-02 v1-parity suite's hook (tests/behaviour/v1-parity/row-02, check D): v1's permission answer.
JsonValue answer_acp_permission(const JsonValue& params, std::string_view session,
                                const std::vector<std::string>& tools);

} // namespace nexus::app::drivers
