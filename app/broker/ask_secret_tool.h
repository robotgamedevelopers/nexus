// nexus_ask_secret (v1.0.80 drivers/rpc/nexus_rpc/secret_tool.py, drivers/claude/src/driver.ts askSecret): the AI asks the
// person, in the window's secret dialog, for a secret of an account it is linked to, and hears "stored" or "refused:
// <reason>". The value never comes near this tool: the host's answer has no place for one.
#pragma once

#include "app/broker/json.h"

#include <functional>
#include <string>

namespace nexus::app::broker {

struct AskSecretRequest {
    std::string account, what, why;
};

extern const char* const kAskSecretDescription;

// The request, or false with the refusal the AI reads.
bool read_ask_secret(const JsonValue& args, AskSecretRequest& out, std::string& refusal);
// The same for nexus_secrets set (v1.0.80 drivers/claude/src/vault.ts): the vault entry's name.
bool read_ask_vault_secret(const JsonValue& args, std::string& name, std::string& refusal);

}  // namespace nexus::app::broker
