// The fleet as nexus-server reads it, for the server policy (policy/rules/server/fleet.star): the C++ side only reads
// and normalises; which machine a name reaches, every refusal about the fleet, and every nexus_fleet read verb
// (machines, host, tailnet, rented) are the policy's. Glenn, 2026-11-30: "Can we make it so that the fleet stuff is
// easily readable via mcp, and we have tight integration eg. ssh to fleet (tailscale name)", and "and Ais can walk the
// tailscale fleet details via mcp etc.".
//
//   the inventory   `nova-config machine list --json` (and `rented list --json`): {"items":[{"fields":{...}}]}
//   the tailnet     `tailscale status --json`: Self and Peer, each node's MagicDNS name, addresses, online, last seen,
//                   OS and tags
//
// How the text is fetched (a process, a file) is the caller's. Nothing here runs anything; tests/server/ssh_call_test.cpp
// reads made-up texts, and tests/policy/fleet.cpp runs the shipped policy on them.

#pragma once

#include <string>
#include <vector>

#include "policy/host.h"
#include "server/ssh_call.h"

namespace nexus::server {

// One machine of the inventory (nova-config's machine fields that the fleet's readers need).
struct FleetMachine {
    std::string name, address, user, os, arch, note;
    int cores = 0, runners = 0;
    std::vector<std::string> roles;
};

// One rented machine (nova-config's rented fields).
struct RentedMachine {
    std::string name, provider, address, user, price, purpose, rentedBy, rentedAt, returnBy;
};

// One node of the tailnet.
struct TailnetNode {
    std::string name;     // the MagicDNS name's first label: its tailscale name (amd-2, hetzner1, ...)
    std::string hostName; // the name the machine gave itself
    std::string dnsName;  // its full MagicDNS name, without the trailing '.'
    std::vector<std::string> addresses;
    std::string os, lastSeen;
    std::vector<std::string> tags;
    bool online = false;
    bool self = false; // this machine
};

// Each is false with why when the text is not what the command prints; never a partial list.
bool parseMachines(const std::string& text, std::vector<FleetMachine>& out, std::string& why);
bool parseRented(const std::string& text, std::vector<RentedMachine>& out, std::string& why);
bool parseTailnet(const std::string& text, std::vector<TailnetNode>& out, std::string& why);

// What the policy reads: {"machines":[...],"tailnet":[...],"rented":[...]} with each struct's fields in snake_case.
std::string fleetContext(const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet,
    const std::vector<RentedMachine>& rented);

// decide("ssh_target"): where `host` reaches, from the inventory and the tailnet. The policy answers {address, user,
// host_key_alias} or {refused: "<why, with the names it knows>"}; either way checkSshTarget runs on the answer, so a
// policy can refuse more but never pass an address or user ssh would read as an option. False with why when refused,
// failed or malformed. `login`: the calling AI's own login (an AI's own call, aiSshCallPlan), which the policy logs in
// as on every fleet machine, this one included; empty for the admin's path (the inventory's user).
bool policySshTarget(policy::Host& host, const std::string& path, const std::string& name,
    const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet, SshTarget& out,
    std::string& why, const std::string& login = {});

// decide("fleet"): nexus_fleet's read verbs, machines, host <name>, tailnet and rented. The policy answers {text} for
// the AI, or {refused}. False with why when refused, failed or malformed.
bool policyFleetView(policy::Host& host, const std::string& path, const std::string& verb, const std::string& name,
    const std::vector<FleetMachine>& machines, const std::vector<TailnetNode>& tailnet,
    const std::vector<RentedMachine>& rented, std::string& text, std::string& why);

} // namespace nexus::server
