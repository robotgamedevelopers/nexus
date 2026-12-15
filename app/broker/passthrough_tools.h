// nexus application, layer A7: the passthrough tools nexus_sprint, nexus_tools and nexus_go_cache_clean, at parity
// with v1 (main).
//
// v1 runs each through a helper (drivers/claude/src/sprint.ts, toolkit.ts, nova.ts):
//   nexus_sprint         nexus-sprint mcp-call (tools/sprint): the verb as the caller, --as added by nexus and refused
//                        from the AI, path arguments kept in the AI's own directory, a "hook in first" refusal sent back
//                        with the hook call the AI makes itself (never one nexus makes: models/SprintHook.tla), show and
//                        queue as a summary unless full, nova-* hints as nexus_* calls.
//   nexus_tools          nexus-tools mcp-call (tools/toolkit): embedded reference data and two fixed diagnostics.
//   nexus_go_cache_clean nexus-nova mcp-call go-cache-clean (tools/nova): the cache and its ages as nova-go-cache-clean's
//                        environment, never a command line; only a real Go build cache.
//
// Here: nexus_sprint is the helper's call logic ported to C++ over v2's own launcher (nova_bin_dir/nova-sprint and the
// bridge's scrubbed environment; v2 has no services.json to read a launcher from). nexus_tools and
// nexus_go_cache_clean run the v1 helpers themselves, packaged beside the server (nexus-tools, nexus-nova), with v1's
// request on standard input: their data and checks are reused, not rewritten.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

bool is_passthrough_tool(std::string_view tool_name);

BrokerInfraResult handle_passthrough(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env);

// Pure parts, exposed for the unit tests.
namespace passthrough {

// tools/capabilities NexusHints: each "next:"/"run:" hint naming nova-sprint/sandbox/fleet/config as its nexus_* call.
std::string nexus_hints(std::string_view text);
// tools/sprint inNexus: nexus_hints, then the UNSEEN line's upstream fix replaced by the one an AI in Nexus can act on.
std::string in_nexus(std::string_view text);
// tools/sprint shaped: show (no record) and queue as a summary under 16 KB; any other verb as it is.
std::string sprint_shaped(const std::string& verb, const std::vector<std::string>& args, const std::string& out);
// tools/sprint hookFix.
std::string sprint_hook_fix(const std::string& verb, const std::string& role);

}  // namespace passthrough
}  // namespace nexus::app::broker
