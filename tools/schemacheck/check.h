// schemacheck: every tool schema Nexus advertises, against what the harnesses shown it accept.
// The rules are the Go helper's (tools/schemacheck before this fold): JSON Schema 2020-12,
// the Go MCP SDK's read and resolve checks, RE2, names, and the portable keyword subset.
// No clock, socket, or network.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::schemacheck {

struct Tool {
    std::string source;
    std::string listing;
    std::string name;
    std::string input_schema;
};

struct Dump {
    std::vector<Tool> tools;
    std::string error;
};

Dump readDump(std::string_view data);
std::vector<std::string> checkTools(const std::vector<Tool>& tools);
std::vector<std::string> checkSchema(std::string_view source, std::string_view raw);

// Exit 0 when every schema is accepted, 1 when there is a problem, 2 on usage or a dump that does not read.
int run(const std::vector<std::string>& args, std::string& stdout_text, std::string& stderr_text);

}  // namespace nexus::schemacheck
