// nexus application, layer A7: nexus_version and nexus_health status formatters (pure C++17), ported from v1 so both
// answer in v1's words: nexus_health as drivers/claude/src/health.ts healthText (tests/driver/health_cases.json), its
// sub-agent line as running_readout (tests/driver/slots_cases.json), nexus_version as src/server/server.cpp
// formatVersionReply.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

class PeerBusHost;
BrokerInfraResult handle_presence_status(const CallerContext& caller, const JsonValue& args,
                                         const PolicyEvaluator& policy, PeerBusHost& host,
                                         const SecretRedactor& redactor);

std::string format_tokens(std::uint64_t n);
std::string format_cost(double usd);
std::string format_meter_line(const SessionMeterSnapshot& meter);
std::string format_bus_line(const HealthSnapshot& snap);
// The sub-agent readout of a harness that reports no slot count to nexus; limit < 0: the harness has no setting for it.
std::string running_readout(const std::string& harness, const std::vector<std::string>& labels, std::size_t programs,
                            std::int64_t limit);
std::string format_health_report(const HealthSnapshot& snap);
std::string format_version_report(const VersionSnapshot& v);

BrokerInfraResult handle_version(const CallerContext& caller, const JsonValue& args);
BrokerInfraResult handle_health(const CallerContext& caller);

}  // namespace nexus::app::broker
