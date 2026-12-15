// nexus application, layer A7: the session directory as an AI reads and names it through nexus_bus_status, ported
// from v1 (Hub::busStatus "name " and "show sessions "; v1 PRs #1134, #1209, #1213; docs/peer-talk.md,
// "Addressing a conversation tab"; docs/merge.md).
//
//   action name, with text: names the session the caller is in. The name is the text's first line with anything on
//     it, trimmed, at most 48 characters (cut between UTF-8 sequences with "…"), lowercased; empty or "clear" is
//     refused. The answer: This session is named "<name>": its AI's session menu shows it.
//   action show sessions, with optional name (one AI) and after (the last ID seen): open tabs of every nexus AI, or
//     of one, by ID ascending, 32 a page, as tab-separated lines under the header
//     ID  AI  Tab name  Address  Model  Effort
//     with the address nexus-<ai>-<id>, an unnamed tab as "new session" and an unset model or effort as "default".
//     A full page ends "More sessions: repeat with after=<last ID shown>".
//
// The broker owns the wording and the checks; the engine owns the sessions, through SessionDirectoryHost.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// One open session (tab) as the directory lists it. `model` and `effort` are the words another AI reads (the
// session's own, or what its default resolves to when the engine knows it); empty for the harness's default.
struct SessionListing {
    std::uint64_t id = 0;
    std::string ai, name, model, effort;
};

class SessionDirectoryHost {
public:
    virtual ~SessionDirectoryHost() = default;
    // Every open (not archived) session of every nexus AI, in any order.
    virtual std::vector<SessionListing> open_sessions() const = 0;
    // Whether `name` is a nexus AI of this server (case as the roster keeps it).
    virtual bool is_nexus_ai(std::string_view name) const = 0;
    // Keeps `name` (already cut and lowercased here) as the own name of the session `session_id` of `ai`, the caller's
    // own session: false with `why` when it was not kept.
    virtual bool name_session(const std::string& ai, const std::string& session_id, const std::string& name,
                              std::string& why) = 0;
};

inline constexpr std::size_t kSessionNameChars = 48;
inline constexpr std::size_t kSessionsPage = 32;

// v1 shortName then lowered: the first line with anything on it, trimmed of spaces, tabs and carriage returns, at
// most kSessionNameChars characters cut between UTF-8 sequences with "…", ASCII letters lowercased; empty for none.
std::string session_name_from_text(std::string_view text);

// The show sessions answer for `rows`: those of `ai` ("*" for every AI) with an ID above `after`, a page of
// kSessionsPage at most.
std::string format_show_sessions(std::vector<SessionListing> rows, std::string_view ai, std::uint64_t after);

// Whether a nexus_bus_status call is one of the directory's actions (name, show sessions): the broker answers those
// itself, never the host bridge.
bool is_session_directory_call(std::string_view tool_name, const JsonValue& args);

BrokerInfraResult handle_session_directory(const CallerContext& caller, const JsonValue& args,
                                           const PolicyEvaluator& policy, SessionDirectoryHost* host);

}  // namespace nexus::app::broker
