// nexus application, layer A7: nexus_roadmap, ported from v1 (main) at parity.
//
// v1 serves nexus_roadmap with the schema in drivers/rpc/nexus_rpc/tools.json and hands the call's arguments, as JSON
// on standard input, to the helper packaged beside nexus: `nova-roadmap mcp-call [<project>]` (tools/roadmap call.go,
// paths.go). That helper already does example, render, check, help and version, data or dataPath, page or pagePath,
// evidence and source, and confines every path to the AI's project. This module reuses it unchanged: it checks the
// arguments against v1's schema, names the AI's project (its own work dir, <ai_work_root_base>/<ai>), runs the helper
// once, and answers as v1's driver does (tool_helper.py call): standard output on success, standard error on a refusal,
// and a timeout said as one, with its limit.
#pragma once

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker {

inline constexpr std::string_view kRoadmapToolName = "nexus_roadmap";
inline constexpr std::string_view kRoadmapHelper = "nova-roadmap";
// v1 tools.json "timeoutSeconds": {"*": 15}: how long a call waits for the helper.
inline constexpr int kRoadmapTimeoutSeconds = 15;
// v1's bound on one request, as JSON: over it the call says "Tool request exceeds 1 MiB" and runs nothing. The MCP
// frame must be able to carry a little more than this for the AI to read that answer rather than a JSON-RPC error.
inline constexpr std::size_t kRoadmapRequestLimitBytes = 1024u * 1024u;

// v1's description and inputSchema for nexus_roadmap, byte for byte the meaning of tools.json.
const char* roadmap_tool_description();
const char* roadmap_tool_schema();

// One helper call, ready to run: the arguments after the program, the request on standard input, and whether it
// writes (render with pagePath writes the page in the AI's project).
struct RoadmapCall {
    std::string action;
    std::vector<std::string> argv_tail;  // {"mcp-call"} or {"mcp-call", <project>}
    std::string stdin_json;
    bool writes = false;
};

// The AI's project, the root dataPath and pagePath are read and written under: its own work dir, or empty when the
// directory names no per-AI root (the helper then asks for contents, as v1 does without a project).
std::string roadmap_project_dir(const CallerContext& caller, const BrokerDirectory& dir);

// Checks args against v1's schema (action required, enums, types, no other key) and builds the call. false and why
// on a request v1 would not have accepted.
bool prepare_roadmap_call(const CallerContext& caller, const JsonValue& args, const BrokerDirectory& dir,
                          RoadmapCall& out, std::string& why);

// v1's answer from the helper's output: ok with standard output on exit 0; otherwise its standard error, trimmed;
// a timeout says so, with the limit.
struct RoadmapAnswer {
    bool ok = false;
    std::string text;
};
RoadmapAnswer roadmap_answer(const CommandOutput& out, int timeout_seconds);

// The whole call: check, policy, run `<bin_dir>/nova-roadmap mcp-call [<project>]` with env, answer. bin_dir and env
// are the nova bridge's own (ssh_github.cpp resolve_nova_bin_dir and clean_nova_bridge_env).
BrokerInfraResult handle_roadmap(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner, const std::string& bin_dir,
                                 std::vector<std::string> env);

}  // namespace nexus::app::broker
