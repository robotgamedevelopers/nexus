// Row 1.16 (t-sp-instructions): an AI's startup definition as nova-config's registry holds it, read as v1.0.80's
// launcher reads it at each driver start (policy/ai_identity.py registry_items, resolve): the profile's identities.json
// names the registry command, and `<nova-config> friend show <AI> --json <its arguments>` answers the AI's row.
// Pure: nothing here runs a program or reads a file.
#pragma once

#include "memory_loader.h"
#include "status.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// identities.json: {"nova_config": ["/usr/local/bin/nova-config", ...]}, the program and its arguments; with no
// nova_config, ["nova-config"].
Status parse_identities_config(std::string_view text, std::vector<std::string>& command);

// v1 registry_items' argument order: the program, `friend show <AI> --json`, then the command's own arguments.
std::vector<std::string> registry_show_argv(const std::vector<std::string>& command, const std::string& ai);

// The registry's answer for `ai`, whose configured driver is `harness`, as the committed definition to read, or v1's
// refusal in v1's words.
Status parse_registry_definition(std::string_view answer, const std::string& ai, const std::string& harness,
                                 CommittedInstructionsRequest& out);

}  // namespace nexus::app::drivers
