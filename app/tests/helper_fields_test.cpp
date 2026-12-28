// Typed arguments from v1.0.80 drivers/rpc/nexus_rpc/tools.json.
// Inspect the live registry without starting any helper processes.
#include "app/broker/mcp_server.h"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    const std::string tool = argv[1];
    const std::string field = argv[2];
    const std::string expected = argv[3];
    for (const auto& spec : nexus::app::broker::build_broker_tool_registry(true)) {
        if (spec.name != tool) continue;
        const auto* properties = spec.input_schema.find("properties");
        const auto* argument = properties ? properties->find(field) : nullptr;
        std::string type;
        if (argument && argument->get_string("type", type) && type == expected) return 0;
        std::fprintf(stderr, "%s.%s expected %s, got %s\n", tool.c_str(), field.c_str(),
                     expected.c_str(), type.empty() ? "no advertised type" : type.c_str());
        return 1;
    }
    std::fprintf(stderr, "No tool named %s in bridge registry\n", tool.c_str());
    return 1;
}
