#pragma once

#include "types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

bool valid_ai_name(std::string_view name, std::string* why = nullptr);
// One log line for each stored (not removed) AI whose name valid_ai_name now refuses, naming the AI and why. Such an AI
// keeps its bus endpoint (stored state is not re-validated), but add_ai refuses it again and the broker refuses it as
// a caller, so the server says so at startup instead of failing quietly.
std::vector<std::string> refused_stored_ai_names(const BusState& state);
const AiEndpoint* find_ai(const BusState& state, std::string_view name);
AiEndpoint* find_ai_mut(BusState& state, std::string_view name);
const SessionEndpoint* find_session(const BusState& state, std::uint64_t id);
SessionEndpoint* find_session_mut(BusState& state, std::uint64_t id);

std::string session_identity(const BusState& state, std::uint64_t session_id);
std::string session_id_address(const SessionEndpoint& sess);
std::string session_short_slug_address(const SessionEndpoint& sess);
bool short_address_taken(const BusState& state, std::string_view candidate, std::uint64_t ignore_session = 0);
std::string primary_address(const BusState& state, const SessionEndpoint& sess);
std::vector<std::string> session_addresses(const BusState& state, const SessionEndpoint& sess);

std::uint64_t ensure_continuing_session(BusState& state, std::uint64_t ai_uid);
std::optional<std::uint64_t> continuing_session_id(const BusState& state, std::uint64_t ai_uid);
void withdraw_colliding_addresses(BusState& state, std::string_view reserved_lower);
void retire_bridge_stream(BusState& state, std::string_view stream_lower, std::uint64_t session_id,
                          std::string_view ai_name, std::uint64_t now_ms);
void prune_retired_bridges(BusState& state, std::uint64_t now_ms);

ResolvedTarget resolve_target(const BusState& state, std::string_view raw_to);

// v1.0.50 tab addresses (v1 #1134, #1170; docs/peer-talk.md, Addressing a conversation tab): nexus-<ai>-<id> names
// one open tab (session) of <ai> and survives a rename; nexus-<ai>-* names every open tab of <ai>. Never nexus/
// prefixed, and a configured AI or outside endpoint of that exact name wins. A stale or wrong-owner address is refused
// and never opens a tab. The sending session is never among the tabs: a send to all of its own AI's tabs reaches the
// others, and an address naming only the sender is refused (self).
struct TabTarget {
    bool matched = false;            // the address has the tab form; error or sessions say the rest
    bool wildcard = false;           // nexus-<ai>-*
    std::string ai_name;             // the configured AI's name, as stored
    std::vector<std::uint64_t> sessions;  // open tabs reached, ascending session id, sender excluded
    Status error;                    // ok, or why no tab is reached
};
TabTarget resolve_tab_address(const BusState& state, std::string_view raw_to, std::uint64_t from_session);
// The tab address of one session, as show sessions and a Reply address line give it.
std::string tab_address(std::string_view ai_name, std::uint64_t session_id);

} // namespace nexus::app::bus
