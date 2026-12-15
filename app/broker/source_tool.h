// nexus application, layer A7: nexus_source, the house tool that reads the source of the nexus build running the AI
// (docs/house.md, "Reading the source"). Ported from v1's drivers (drivers/rpc/nexus_rpc/house_tool.py and
// drivers/claude/src/house.ts), which answer the shared cases of tests/driver/tool_cases.json ("source") word for
// word; this answers them the same. v2 serves it from the broker, offered only when the server names a source folder.
#pragma once

#include <string>

#include "app/broker/json.h"
#include "app/broker/ssh_github.h"

namespace nexus::app::broker {

// The running build's source folder (the tracked files it was built from and NEXUS-SOURCE), and the build and
// version the server names beside it. An empty source: the build holds none, and nexus_source is not offered.
struct SourceBinding {
    std::string source;   // absolute
    std::string build;    // empty: "unknown"
    std::string version;  // empty: NEXUS-SOURCE's version, else "unknown"
};

inline constexpr const char* kSourceToolName = "nexus_source";
extern const char* const kSourceToolDescription;
extern const char* const kSourceToolSchema;

// One nexus_source call: about, list, read or grep. Refusals are `refused`; a read that failed is neither ok nor
// refused. The text is the answer either way.
BrokerInfraResult handle_source(const CallerContext& caller, const SourceBinding& binding, const JsonValue& args);

}  // namespace nexus::app::broker
