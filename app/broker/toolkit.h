// nexus_tools: catalog, help, plays, show and schema. Assets are compiled into this
// binary (app/broker/embed_toolkit.cmake). plan, check and probe do not run a program.
// BrokerDirectory::toolkit_assets, when set, is an explicit directory (tests). The server
// leaves it empty and does not honor an environment variable for the path.
#pragma once

#include "app/broker/ssh_github.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker {

struct ToolkitEmb {
    const char* path;
    const char* const* chunks;
    int nchunks;
    std::size_t raw_size;
};

const ToolkitEmb* toolkit_embedded_rows(int& count);

// v1 sentences that are false on this server, replaced when the answer is served.
// The asset files stay v1's.
std::string v2_toolkit_text(std::string text);

bool copy_embedded_toolkit_asset(std::string_view rel, std::string& out);
const std::vector<std::string_view>& embedded_toolkit_asset_paths();

BrokerInfraResult handle_toolkit(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir);

}  // namespace nexus::app::broker
