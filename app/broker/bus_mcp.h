// nexus application, layer A7: v1's nexus_bus_send and nexus_bus_status on the native bus.
// Identity is the connection's CallerContext. A missing store is named, never answered as success.
#pragma once

#include <string>

#include "app/broker/duty_tool.h"
#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

inline constexpr const char* kNativeBusMissing = "The native bus is not connected.";
inline constexpr const char* kPresenceMissing = "The presence store is not connected.";
inline constexpr const char* kSessionStartMissing =
    "The session manager is not connected, so this server cannot start a driver.";
inline constexpr const char* kSessionRestartMissing =
    "The session manager is not connected, so this server cannot restart a driver.";
inline constexpr const char* kSessionNameMissing =
    "The session manager is not connected, so this server cannot name a session.";
inline constexpr const char* kSessionListMissing =
    "The session manager is not connected, so this server cannot list sessions.";
inline constexpr const char* kArrayToRefusal =
    "Give to as one name. An array of recipients is not accepted.";
inline constexpr const char* kIdentityRefusal =
    "Identity comes from the connection, never from a request field.";

// name, show sessions, start and restart. The bus answers name and show sessions; start and restart
// call the driver session manager when one is connected.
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
