// nexus application, layer A7: nexus_registry and nexus_config, nova-config inside nexus (v1 parity).
//
// Ported from v1 (main): tools/secrets/registry.go (registryPermit, registryGrant, errWatchStreams, serverFlag),
// tools/secrets/registry_inventory.go (inventory shaped for an AI's context), tools/capabilities/grants.go (Granted,
// Refusal, WayOut), tools/capabilities/hints.go (a nova-config hint said as its nexus_registry call) and
// tools/config/call.go (nexus_config's structured request, command()).
//
// Every AI reads (help, schema, inventory, history, <kind> list, <kind> show). A write (<kind> add|set|remove) runs for
// the AI marked admin, or for one holding registry.<kind>.<op> in the server's tool-grants. --pg, --actor and --output
// are nexus's own: the registry's address comes from NOVA_PG_DSN and the actor a write is recorded under is the
// caller, NOVA_ACTOR; an AI that names one of them is refused, the admin too. friend watch streams until stopped and a
// tool call answers once, so it is refused for every AI, with the call that answers now.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// Whether ai holds capability (a tool-grants line "<ai> <capability>").
using GrantCheck = std::function<bool(const std::string& ai, const std::string& capability)>;

// How nexus answers an inventory call itself, from nova-config's `inventory --list` (registry_inventory.go).
enum class InventoryShape { none, summary, group, hosts };

// One nova-config run, decided before anything runs.
struct NovaConfigPlan {
    bool ok = false;
    std::string refusal;                 // the one line the AI is given when !ok
    std::vector<std::string> args;       // nova-config's arguments (the program is not among them)
    std::vector<std::string> env;        // what nexus adds to the bridge's environment: NOVA_ACTOR, NOVA_PG_*
    bool writes = false;
    std::string grant;                   // registry.<kind>.<op> for a write, else ""
    std::string action;                  // the audit's action: the args' first words
    int timeout_seconds = 120;
    InventoryShape shape = InventoryShape::none;
    std::string shape_arg;               // the group, or the comma-separated hosts
};

// v1 capabilities.Granted: the tool-grants file at path holds "<ai> <capability>". The file must be a regular file of
// this login, not a link, with one link, no group or other permission bits, at most 64 KiB; one malformed line and
// nothing is granted. Fails closed: absent or unsafe grants grant nothing.
bool tool_grants_allow(const std::string& path, const std::string& ai, const std::string& capability);

// Where the server's tool-grants file is during the day-1 cutover: v1's, <HOME>/.nexus/server/tool-grants, HOME from
// the engine's environment. "" when there is no HOME (then nothing is granted).
std::string default_tool_grants_path(const std::vector<std::string>& inherited_env);

// The server's tool-grants: <server_dir>/tool-grants when the engine names its server directory
// (BrokerDirectory::server_dir), else default_tool_grants_path.
std::string tool_grants_path(const std::string& server_dir, const std::vector<std::string>& inherited_env);

// v1 capabilities.Refusal: the refusal of a capability not held, naming who grants it and how.
std::string capability_refusal(const std::string& grants_path, const std::string& ai, const std::string& capability);

// The registry permit (v1 registryPermit.allows): "" when the caller may run nova-config args, else the refusal.
// admin is the caller's admin mark; a child agent is never treated as the admin (v2's rule for admin acts).
std::string registry_permit(const std::vector<std::string>& args, bool admin, const std::string& ai,
                            const GrantCheck& granted, const std::string& grants_path, std::string* grant_out = nullptr);

// nexus_registry {args, timeoutSeconds}: nova-config with the AI's arguments as given.
NovaConfigPlan plan_registry_call(const CallerContext& caller, const JsonValue& arguments, const GrantCheck& granted,
                                  const std::string& grants_path, const std::vector<std::string>& inherited_env);

// nexus_config {action, kind, name, fields, reason, since, limit, dryRun, ...}: v1's structured request, said as
// nova-config arguments (tools/config/call.go command()) and run under the same permit as nexus_registry.
NovaConfigPlan plan_config_call(const CallerContext& caller, const JsonValue& arguments, const GrantCheck& granted,
                                const std::string& grants_path, const std::vector<std::string>& inherited_env);

// nova-config's answer as the AI is given it: inventory shaped when the plan says so, and each "next:"/"run:"
// nova-config hint said as its nexus_registry call. ok is cleared when shaping fails.
std::string finish_nova_config_output(const NovaConfigPlan& plan, std::string text, bool& ok);

// The pieces, for tests.
std::string inventory_summary(const std::string& full, std::string& why);
std::string inventory_group(const std::string& full, const std::string& group, std::string& why);
std::string inventory_hosts(const std::string& full, const std::vector<std::string>& hosts, std::string& why);
std::string nova_config_hints(const std::string& text);

}  // namespace nexus::app::broker
