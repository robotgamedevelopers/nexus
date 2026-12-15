// nexus application, layer A7: nexus_sandbox, v1's tool on the v2 broker.
//
// v1 (main, drivers/claude/src/nova.ts callNova and drivers/rpc/nexus_rpc/nova_tool.py) runs nexus_sandbox through the
// nexus-nova helper (tools/nova): the call's arguments, timeoutSeconds taken out, go to `nexus-nova mcp-call sandbox
// <packaged nexus-sandbox> <the AI's work directory>` on standard input, and the helper checks them, checks each read
// and write grant against the process wall (NEXUS_WALL_READ, NEXUS_WALL_WRITE, NEXUS_WALL_DENY), applies the root rule
// and runs the packaged nova-sandbox. v2 runs the same helper the same way, so the checks stay one Go implementation
// and the AI sees v1's behaviour: run, check, probe and help; read and write directories; netDeny and netAllow; gpu;
// env; argv; a run naming no directory runs read only in the AI's work directory; timeoutSeconds of any length
// (default 10800); and nova-sandbox's own exit (the command's own, 2 malformed, 125 the wall refused, 126 not
// executable, 127 not found), as "Exit N" and the output, an error when N is not 0.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// tools.json's nexus_sandbox (v1): the description and input schema the AI sees.
const char* sandbox_tool_description();
const char* sandbox_tool_schema_json();

// tools.json's timeoutArg for nexus_sandbox (timeoutFrom nexus_fleet): three hours when the call names none.
inline constexpr int kSandboxDefaultTimeoutSeconds = 10800;
// What the result keeps of the output: its end (nova.ts kNovaKeep).
inline constexpr std::size_t kSandboxKeepBytes = 131072;
// The most the arguments may be (nova.ts: "Tool request exceeds 1 MiB").
inline constexpr std::size_t kSandboxMaxRequestBytes = 1024u * 1024u;

// Where the helper, the packaged sandbox and the AI's work directory are: from the server, never from the AI.
struct SandboxToolPaths {
    std::string helper;    // nexus-nova
    std::string sandbox;   // nexus-sandbox, the packaged nova-sandbox
    std::string work_dir;  // the caller's own work directory; empty: a run must name a directory
};

// The server's paths for this caller: <nova_bin_dir>/nexus-nova and <nova_bin_dir>/nexus-sandbox (the builds staged
// beside the server), and <ai_work_root_base>/<ai>. A path the directory does not give is left empty.
SandboxToolPaths sandbox_tool_paths_for(const BrokerDirectory& dir, const CallerContext& caller);

// One nexus_sandbox call. The policy is asked as for every bridged tool (capability bridge.nexus_sandbox.<action>), so
// a Starlark hook may still refuse. env is what the helper runs with: the broker's own, holding the wall's lists.
BrokerInfraResult handle_sandbox(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const SandboxToolPaths& paths, ProcessRunner& runner,
                                 const std::vector<std::string>& env);

}  // namespace nexus::app::broker
