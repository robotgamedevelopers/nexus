// The registry query behind BusGrants (app/bus/bus_grants.h; roadmap row 6.1, t-sp-bridge part 3c): the program it
// runs and how its end becomes a roster. Nothing here runs it: the engine hands the request to
// WalledProcessRunner::submit (off the loop) and the result, on the loop, to bus_roster_query_end and then to
// BusGrants::complete.
//
// v1.0.80 asks the registry through its profile's launcher, `<launcher> -I -m nexus_policy bus-roster <profile>
// --startup-policy`: the policy runs `nova-config friend list --json` and prints each enabled AI as a
// nexus-bus-roster-v1 line (policy/ai_identity.py bus_roster, policy/nexus_policy.py bus-roster). v2 has no policy
// launcher and no profiles: its one registry is nova-config, a pinned helper (the nova.cli.bridge's nova-config).
// So v2 runs `nova-config friend list --json` as a pinned helper and does the policy's part here
// (bus_roster_from_friend_list), into the same nexus-bus-roster-v1 text that BusGrants reads as v1's server does.
// v1's retry without --startup-policy for launchers older than it has no v2 counterpart (there are none).
#pragma once

#include "app/bus/bus_grants.h"
#include "app/engine/walled_runner.h"

#include <string>
#include <string_view>

namespace nexus::app::engine {

// The helper and its arguments (v1 ai_identity.registry_items: [nova-config, "friend", "list", "--json"]).
inline constexpr std::string_view kBusRosterHelper = "nova-config";
inline constexpr std::string_view kBusRosterTool = "nexus.bus.roster";
// The runner captures at most this much of its output: nexus_registry's own bound on a whole nova-config read
// (app/broker/registry_tool.cpp parse_inventory, 64 MiB). v1 captured without a bound; the walled runner always
// bounds its capture.
inline constexpr std::size_t kBusRosterCaptureBytes = 64u * 1024u * 1024u;

// The policy's part of v1's query, ported whole: nova-config's answer (an object whose result.status is "ok" and
// whose items are a list) to the nexus-bus-roster-v1 text, one line per enabled friend row: name, harness, its
// listener when startup.bus_owner is nexus-server (startup.bus_listener, 127.0.0.1:<port>, required then), and
// sandbox or no-sandbox (startup.no_sandbox, a boolean). Every refusal of v1's policy refuses the whole answer, with
// why (v1's words, in the log only: the policy's exception).
bool bus_roster_from_friend_list(std::string_view json, std::string& roster_text, std::string& why);

// The run of the query: the server's own, for no AI, as v1's server ran its policy (WalledRunMode::ServerHelper). The
// registry's address and password (NOVA_PG_DSN, NOVA_PG_PASSWORD) are the caller's to add (server_env, secret_names),
// as nexus_registry's.
WalledRunRequest bus_roster_run_request(AsyncConnectionTag conn);

// How the run ended, for BusGrants::complete: a run that exited 0 carries its answer as roster text; an answer the
// policy's part refuses carries no roster (BusGrants then says not_a_roster).
bus::BusRosterQueryEnd bus_roster_query_end(const WalledRunResult& run);

}  // namespace nexus::app::engine
