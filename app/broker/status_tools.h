// nexus application, layer A7: nexus_version and nexus_health status formatters (pure C++17).
#pragma once

#include <cstdint>
#include <string>

#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

std::string format_tokens(std::uint64_t n);
std::string format_cost(double usd);
std::string format_health_report(const HealthSnapshot& snap);

BrokerInfraResult handle_version(const CallerContext& caller);
BrokerInfraResult handle_health(const CallerContext& caller);

}  // namespace nexus::app::broker
