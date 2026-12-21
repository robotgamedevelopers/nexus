// nexus application, layer A7: the timed-message MCP surface (v1 parity: docs/notes.md, "Wakes" and "Timers").
//
// nexus_bus_send with `at` or `in` (a wake), or `every` and a `key` (a timer), and nexus_bus_status `scheduled` and
// `cancel`, answered by the server's own bus (app/bus scheduler) through a TimerPort, never by a host CLI. The caller
// is the server-bound CallerContext; nothing in the arguments names who sets, lists or cancels.
#pragma once

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"

#include <string>

namespace nexus::app::broker {

struct TimerScheduleCall {
    std::string ai;          // the bound caller
    std::string session_id;  // the bound caller's session ("" or "0" when none)
    std::string to, subject, body, at, in, every, key;
};

struct TimerAnswer {
    bool ok = false;
    bool refused = false;
    std::string text;
};

// The server's timed messages. The engine gives the broker one over its bus (app/broker/bus_timer_port.h).
class TimerPort {
public:
    virtual ~TimerPort() = default;
    virtual TimerAnswer schedule(const TimerScheduleCall& call) = 0;
    virtual TimerAnswer scheduled(const std::string& ai, const std::string& session_id) = 0;
    virtual TimerAnswer cancel(const std::string& ai, const std::string& id) = 0;
};

// A nexus_bus_send that is a timed message: it carries at, in, every or key.
bool is_timer_send(const JsonValue& args);
// A nexus_bus_status that is about timed messages: action scheduled or cancel.
bool is_timer_status(const JsonValue& args);

BrokerInfraResult handle_timer_send(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                    TimerPort* port);
BrokerInfraResult handle_timer_status(const CallerContext& caller, const JsonValue& args,
                                      const PolicyEvaluator& policy, TimerPort* port);

}  // namespace nexus::app::broker
