// nexus application, layer A7: pure-C++ nexus_bsky, nexus_mail, and nexus_discord engines over PqTlsTransport.
#pragma once

#include <string>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

BrokerInfraResult handle_bsky(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                              const BrokerDirectory& dir, PqTlsTransport& transport, SecretRedactor& redactor,
                              ClockMsFn clock_ms = {});

BrokerInfraResult handle_mail(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                              const BrokerDirectory& dir, PqTlsTransport& transport, SecretRedactor& redactor);

BrokerInfraResult handle_discord(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, PqTlsTransport& transport, SecretRedactor& redactor);

}  // namespace nexus::app::broker
