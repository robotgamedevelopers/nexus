// nexus application, layer A7: v1's nexus_bus_send and nexus_bus_status on the native bus.
// Identity is the connection's CallerContext. A missing store is named, never answered as success.
#pragma once

#include <cstddef>
#include <string>

#include "app/broker/duty_tool.h"
#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

inline constexpr const char* kNativeBusMissing = "The native bus is not connected.";
inline constexpr const char* kPresenceMissing = "The presence store is not connected.";
// start and restart: v1's keep the person's stop, end any other and tell the AI (src/server/drivers.cpp adminStart,
// adminRestart). Until this server has that, both say who can do it.
inline constexpr const char* kSessionStartMissing =
    "This nexus server does not start or restart an AI's driver for another AI yet: ask the person, whose /restart in "
    "that AI's tab does it.";
inline constexpr const char* kSessionRestartMissing = kSessionStartMissing;
inline constexpr const char* kAllTabsNotServed = "Sending to every tab of an AI is not served yet.";
inline constexpr const char* kBodyNeedsText = "The message needs nonempty UTF-8 text.";
inline constexpr const char* kBodyPromptLimit = "The message exceeds this nexus server's prompt limit.";
inline constexpr std::size_t kBusPromptBytes = 32 * 1024;
inline constexpr const char* kSessionNameMissing =
    "The session manager is not connected, so this server cannot name a session.";
inline constexpr const char* kSessionListMissing =
    "The session manager is not connected, so this server cannot list sessions.";
inline constexpr const char* kArrayToRefusal =
    "Give to as one name. An array of recipients is not accepted.";
inline constexpr const char* kIdentityRefusal =
    "Identity comes from the connection, never from a request field.";

// name and show sessions. start and restart answer that they are not served yet.
class SessionToolsHost {
public:
    virtual ~SessionToolsHost() = default;
    virtual DutyAnswer name_session(const CallerContext& caller, const std::string& text) = 0;
    virtual DutyAnswer show_sessions(const CallerContext& caller, const std::string& name,
                                     const std::string& after) = 0;
    virtual DutyAnswer start_ai(const CallerContext& caller, const std::string& name) = 0;
    virtual DutyAnswer restart_ai(const CallerContext& caller, const std::string& name) = 0;
};

// Validated nexus_bus_send / nexus_bus_status for the native bus, the presence store and the session manager.
// peer or sessions may be null: the answer then names the store that is missing.
BrokerInfraResult handle_nexus_bus(const CallerContext& caller, const std::string& tool, const JsonValue& args,
                                   const PolicyEvaluator& policy, PeerBusHost* peer, SessionToolsHost* sessions);

}  // namespace nexus::app::broker
