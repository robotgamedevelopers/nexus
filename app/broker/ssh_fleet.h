// nexus_ssh's fleet (row 1.12 part 4, t-sp-ssh-github): the machines it may reach, from the registry, as v1.0.80.
//
// v1 (drivers/rpc/nexus_rpc/broker_tools.py ssh_checked, fleet_rows, fleet_endpoint, this_machine, reaches_here;
// policy/ai_login.py) reads the registry on every call (`nova-config machine list --json`), matches the host the AI
// named against it (the record's name, `<name>.<tailnet>.ts.net`, or its address; no case, a trailing dot dropped),
// refuses this machine, and refuses a non-admin AI the machines that have no AI shell login. ssh checks the host key
// against the fleet's known_hosts file (`~/.ssh/nova-fleet.known_hosts` of the server login, kept by the ssh-names
// play).
//
// In v2 the broker plans on the loop and runs nothing there, so the facts a plan needs are read first, off the loop:
// read_fleet_for runs on an async job's worker (the engine's ssh_fleet_read) and answers a FleetSnapshot, which the
// broker applies on the loop before plan_ssh. Everything here that touches the system (the registry run, the name
// lookups, the known_hosts copy) takes its seam as an argument, so the unit tests run none of it for real.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/policy.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// One machine of the registry (v1 fleet_rows): its name, its address ("" when the record has none) and its os ("").
struct FleetRow {
    std::string name;
    std::string address;
    std::string os;
};

// nova-config `machine list --json`'s answer ({"items":[{"fields":{"name":..,"address":..,"os":..}},..]}) as rows.
// False: the answer is not that shape; `why` says so.
bool parse_fleet_rows(std::string_view json_text, std::vector<FleetRow>& rows, std::string& why);

// v1 fleet_endpoint: true when `host` names the machine `name` at `address`: its name, `<name>.<tailnet>.ts.net`
// (one label between), or its address; compared without case, a trailing dot dropped.
bool fleet_host_matches(std::string_view host, std::string_view name, std::string_view address);

// The SshHostEntry map the broker plans with: one entry per row, keyed by its name. Rows the registry holds twice
// keep the first, as v1's first match does. `os_out`, when given, gets each kept row's os by its name.
std::map<std::string, SshHostEntry> ssh_hosts_from_rows(const std::vector<FleetRow>& rows,
                                                        std::map<std::string, std::string>* os_out = nullptr);


// v1 reaches_here: whether a connection to `target` (the record's address, else the host as named) reaches this
// machine. `own_hostname` is this machine's name; `resolve` gives the addresses a name resolves to (numeric, as
// getaddrinfo gives them; empty when it resolves to none); `holds` says whether this machine can bind an address.
struct HereProbe {
    std::string own_hostname;
    std::function<std::vector<std::string>(const std::string& name)> resolve;
    std::function<bool(const std::string& address)> holds;
};
bool reaches_here(std::string_view host, std::string_view target, const HereProbe& probe);

// This machine's own probe: gethostname, getaddrinfo (port 22, stream) and a datagram bind to port 0. Blocking:
// only ever run off the loop (read_fleet_for, on a job's worker).
HereProbe os_here_probe();

// Copies the fleet's known_hosts (`source`, the server login's) to `dest` (the broker's, which the broker run's wall
// grants), whole, through descriptors: the source must be a regular file reached with no link in its last part;
// the copy is written beside `dest` (0600) and renamed over it. A source that is not there removes `dest`, so ssh
// finds no key and refuses the host as v1's ssh does with no fleet file. False: `why` says why, `dest` is unchanged.
bool copy_fleet_known_hosts(const std::string& source, const std::string& dest, std::string& why);

// `ssh -Q key`'s lines as a set.
std::set<std::string> parse_ssh_key_types(std::string_view text);

// What nexus_ssh learns before it plans (read_fleet_for). ok false: `why` is the whole answer (the registry could not
// be read). Otherwise `rows` is the registry's fleet, `here` whether the host the AI named reaches this machine (only
// looked up when it is a fleet machine), and `key_types` the host's ssh key types (when asked for).
struct FleetSnapshot {
    bool ok = false;
    std::string why;
    std::vector<FleetRow> rows;
    std::string host;
    bool here = false;
    std::set<std::string> key_types;
    bool call_ended = false;  // the call was ended while it read (CommandOutput::call_ended): not ok, and nothing was run
};

// The work of one nexus_ssh call's fleet read, as v1's ssh_checked does it before ssh_argv: the registry
// (`registry_read`, run with `runner` and its own `registry_timeout_seconds`), then, when `host` is a fleet machine,
// whether it is this machine (`probe`), the fleet's known_hosts copied from `known_hosts_source` to
// `known_hosts_dest` (both empty: no copy), and when `want_key_types`, `/usr/bin/ssh -Q key`. Blocking: run off the
// loop only.
// `password`: the registry's, hidden in what is said of a failed read. `registry_read_done` is called once its program
// has ended, before anything else is looked up.
FleetSnapshot read_fleet_for(const std::string& host, const CommandSpec& registry_read, int registry_timeout_seconds,
                             ProcessRunner& runner, const HereProbe& probe, const std::string& known_hosts_source,
                             const std::string& known_hosts_dest, bool want_key_types,
                             std::string_view password = {},
                             const std::function<void()>& registry_read_done = {});

// Reads one of the server's own configuration files whole (at most `most` bytes): `present` false for one that is not
// there. A link, or a file of another login's or that others may write, is refused, `name` in the words.
bool read_own_config_file(const std::string& path, const std::string& name, std::uint64_t most, std::string& text,
                          bool& present, std::string& why);

// Where the fleet's registry is and the name of its password among the server's secrets (v1 capabilities.Registry).
struct FleetRegistryAddress {
    std::string dsn = "postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable";
    std::string password_secret = "NOVA_PG_CONFIG_PASSWORD";
};
// Reads `path` ({"dsn": ..., "passwordSecret": NAME}, either left out keeps the default), v1's ReadRegistry: a missing
// file is the defaults; one that is not this login's own, or that others may write, or that is not that shape, is
// refused. False: `why` says why.
bool read_fleet_registry_address(const std::string& path, FleetRegistryAddress& out, std::string& why);

// v1's words (broker_tools.py ssh_argv).
std::string not_a_fleet_machine_words(std::string_view host);
std::string this_machine_words(std::string_view host);

}  // namespace nexus::app::broker
