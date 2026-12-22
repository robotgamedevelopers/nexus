// nexus_tools: v1's catalog, help, plays, show, schema, plan, check and probe
// (tools/toolkit). Answers come from the bundled assets and, for plan, check and
// probe, from the packaged controller or sandbox. Never a fixed success line.
#pragma once

#include "app/broker/ssh_github.h"

namespace nexus::app::broker {

BrokerInfraResult handle_toolkit(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner);

}  // namespace nexus::app::broker
