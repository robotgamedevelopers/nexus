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

struct SessionPage {
    std::vector<SessionEndpoint> rows;
    std::optional<std::uint64_t> next_after;
};

// Select open sessions by ID, independent of the order in a restored snapshot.
[[nodiscard]] SessionPage session_page(const BusState& state, std::string_view ai, std::uint64_t after);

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

// Non-empty reason when an outside-bus sender name spoofs or looks like a local nexus AI, session, or 'nexus'.
std::string refused_outside_sender_reason(const BusState& state, std::string_view sender);

ResolvedTarget resolve_target(const BusState& state, std::string_view raw_to);

} // namespace nexus::app::bus
