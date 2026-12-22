#pragma once

// Row 1.19 (v1 b74f35a7e, b5f7bab6c and 1f4d53edf; policy/ai_login.py at v1.0.80): the fleet machines on which an AI
// other than the admin has no shell login through nexus_ssh, and why. v1 asks this of every run, wait and copy a
// non-admin AI makes (drivers/rpc/nexus_rpc/broker_tools.py _pq_options_for), by the machine's registry name; the
// admin keeps every machine. A deploy login (nexus_ssh action login) is separate and never asks it.

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::broker {

// nova-fleet ai-logins' default (crash, uptime) and the managed hosts with no non-admin AI shell. crash is the
// crash-report store, service only. hetzner-1 left this list on 2026-12-20 (v1 1f4d53edf): it became a CI runner and
// AI worker machine like amd-1/2/3.
inline constexpr std::array<std::string_view, 6> kAiLoginsNever = {"crash", "uptime", "git-mas", "git-robot", "web",
                                                                   "mail"};

// WSL hosts: a login there is root-equivalent, so only the admin AI has one.
inline constexpr std::array<std::string_view, 2> kAiLoginsAdminOnly = {"captain", "captain-ci"};

// Why a non-admin AI has no shell login on the fleet machine `name` (its registry name; matched without letter case
// and without a trailing dot), or nothing. `os_name` is the registry's os for it: a Darwin machine is refused too,
// its post-quantum login not provisioned yet. The words are v1's ai_shell_login_refusal's.
std::optional<std::string> ai_shell_login_refusal(std::string_view name, std::string_view os_name);

}  // namespace nexus::app::broker
